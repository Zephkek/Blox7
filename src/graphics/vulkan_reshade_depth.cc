#include "blox7/graphics/vulkan_reshade_depth.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "blox7/graphics/reshade_addon.h"

namespace blox7 {
namespace graphics {
namespace {

constexpr std::uint32_t kStandInSize = 16;
constexpr std::uint64_t kFullscreenVertices = 6;
constexpr std::uint64_t kIndirectVertices = 1000;
constexpr std::uint32_t kPresentsWithoutScene = 8;
constexpr std::uint32_t kPresentsBeforeSwitch = 3;
constexpr std::int64_t kRoundedPixels = 4;
constexpr std::size_t kShapes = 4;

#define BLOX7_DEPTH_FUNCTIONS(X)  \
  X(vkCreateImage)                \
  X(vkDestroyImage)               \
  X(vkGetImageMemoryRequirements) \
  X(vkAllocateMemory)             \
  X(vkFreeMemory)                 \
  X(vkBindImageMemory)            \
  X(vkCreateImageView)            \
  X(vkDestroyImageView)           \
  X(vkCreateRenderPass2)          \
  X(vkDestroyRenderPass)          \
  X(vkCreateFramebuffer)          \
  X(vkDestroyFramebuffer)         \
  X(vkCmdPipelineBarrier)         \
  X(vkCmdPipelineBarrier2)        \
  X(vkCmdPipelineBarrier2KHR)     \
  X(vkCmdCopyImage)               \
  X(vkCmdClearDepthStencilImage)  \
  X(vkCmdSetViewport)             \
  X(vkCmdSetViewportWithCount)    \
  X(vkCmdSetViewportWithCountEXT) \
  X(vkCmdBeginRenderPass)         \
  X(vkCmdBeginRenderPass2)        \
  X(vkCmdBeginRenderPass2KHR)     \
  X(vkCmdEndRenderPass)           \
  X(vkCmdEndRenderPass2)          \
  X(vkCmdEndRenderPass2KHR)       \
  X(vkCmdDraw)                    \
  X(vkCmdDrawIndexed)             \
  X(vkCmdDrawIndirect)            \
  X(vkCmdDrawIndexedIndirect)

struct Functions {
#define BLOX7_DEPTH_MEMBER(name) PFN_##name name = nullptr;
  BLOX7_DEPTH_FUNCTIONS(BLOX7_DEPTH_MEMBER)
#undef BLOX7_DEPTH_MEMBER
};

Functions g_vk;
std::atomic<std::uint64_t> g_generation{1};

template <typename T>
std::uint64_t Handle(T object) {
  return reinterpret_cast<std::uint64_t>(object);
}

VkImageAspectFlags Aspects(VkFormat format) {
  switch (format) {
    case VK_FORMAT_D16_UNORM:
    case VK_FORMAT_X8_D24_UNORM_PACK32:
    case VK_FORMAT_D32_SFLOAT:
      return VK_IMAGE_ASPECT_DEPTH_BIT;
    case VK_FORMAT_D16_UNORM_S8_UINT:
    case VK_FORMAT_D24_UNORM_S8_UINT:
    case VK_FORMAT_D32_SFLOAT_S8_UINT:
      return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    default:
      return 0;
  }
}

VkRect2D RectOf(const VkViewport& viewport) {
  const float top = std::min(viewport.y, viewport.y + viewport.height);
  return {
      {static_cast<std::int32_t>(std::lround(viewport.x)),
       static_cast<std::int32_t>(std::lround(top))},
      {static_cast<std::uint32_t>(std::lround(std::fabs(viewport.width))),
       static_cast<std::uint32_t>(std::lround(std::fabs(viewport.height)))}};
}

bool SameRect(const VkRect2D& a, const VkRect2D& b) {
  return a.offset.x == b.offset.x && a.offset.y == b.offset.y &&
         a.extent.width == b.extent.width && a.extent.height == b.extent.height;
}

struct Scene {
  VkFormat format = VK_FORMAT_D32_SFLOAT;
  std::uint32_t width = 0;
  std::uint32_t height = 0;

  bool operator==(const Scene& other) const {
    return format == other.format && width == other.width &&
           height == other.height;
  }
};

struct DepthImage {
  VkFormat format = VK_FORMAT_UNDEFINED;
  VkExtent3D extent{};
  VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
  bool readable = false;
};

struct PassInfo {
  std::uint32_t depth = VK_ATTACHMENT_UNUSED;
  bool has_color = false;
  VkAttachmentLoadOp load = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  VkImageLayout final_layout = VK_IMAGE_LAYOUT_UNDEFINED;
};

template <typename Info>
PassInfo ReadPass(const Info& info) {
  PassInfo pass;
  for (std::uint32_t index = 0; index < info.subpassCount; ++index) {
    const auto& subpass = info.pSubpasses[index];
    for (std::uint32_t color = 0; color < subpass.colorAttachmentCount;
         ++color) {
      pass.has_color |=
          subpass.pColorAttachments[color].attachment != VK_ATTACHMENT_UNUSED;
    }
    if (pass.depth == VK_ATTACHMENT_UNUSED &&
        subpass.pDepthStencilAttachment != nullptr) {
      pass.depth = subpass.pDepthStencilAttachment->attachment;
    }
  }
  if (pass.depth < info.attachmentCount) {
    pass.load = info.pAttachments[pass.depth].loadOp;
    pass.final_layout = info.pAttachments[pass.depth].finalLayout;
  } else {
    pass.depth = VK_ATTACHMENT_UNUSED;
  }
  return pass;
}

struct OwnImage {
  Scene scene;
  VkImage image = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  VkImageView view = VK_NULL_HANDLE;
};

struct Resolve {
  VkImage from = VK_NULL_HANDLE;
  VkImageView view = VK_NULL_HANDLE;
  VkFramebuffer framebuffer = VK_NULL_HANDLE;
  OwnImage whole;
};

struct Target : OwnImage {
  bool resolved_into = false;
  std::vector<Resolve> resolves;
  std::uint32_t recorded = 0;
  std::uint64_t used_at = 0;
};

struct ResolvePass {
  VkFormat format = VK_FORMAT_UNDEFINED;
  VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
  VkImageLayout from = VK_IMAGE_LAYOUT_UNDEFINED;
  VkImageLayout to = VK_IMAGE_LAYOUT_UNDEFINED;
  VkRenderPass pass = VK_NULL_HANDLE;
};

struct Shape {
  VkRect2D rect{};
  std::uint64_t vertices = 0;
};

struct Recording {
  bool primary = false;
  std::uint32_t watch = 0;
  bool had_pass = false;
  bool in_pass = false;
  bool has_viewport = false;
  VkRect2D viewport{};
  VkRect2D area{};
  PassInfo pass;
  VkImage depth = VK_NULL_HANDLE;
  Shape shapes[kShapes];
  std::size_t shape_count = 0;
  std::uint64_t* drawn = nullptr;
  Scene best;
  std::uint64_t best_vertices = 0;
  Scene scene;
  VkImage from = VK_NULL_HANDLE;
  VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
  std::uint64_t vertices = 0;
  bool pending = false;
  bool missed = false;
  bool stand_in = false;
  Target* target = nullptr;
  std::vector<Target*> uses;
  std::uint64_t submitted_at = 0;

  void Draw(std::uint64_t count) {
    if (drawn == nullptr) {
      drawn = Vertices();
    }
    if (drawn != nullptr) {
      *drawn += count;
    }
  }

  std::uint64_t* Vertices() {
    if (!in_pass || depth == VK_NULL_HANDLE) {
      return nullptr;
    }
    const VkRect2D& rect = has_viewport ? viewport : area;
    for (std::size_t index = 0; index < shape_count; ++index) {
      if (SameRect(shapes[index].rect, rect)) {
        return &shapes[index].vertices;
      }
    }
    if (shape_count == kShapes) {
      return nullptr;
    }
    shapes[shape_count] = {rect, 0};
    return &shapes[shape_count++].vertices;
  }
};

struct Lookup {
  std::uint64_t generation = 0;
  VkCommandBuffer command_buffer = VK_NULL_HANDLE;
  Recording* recording = nullptr;
};

thread_local Lookup t_lookup;

VkImageMemoryBarrier Transition(VkImage image, VkImageAspectFlags aspects,
                                VkImageLayout from, VkImageLayout to,
                                VkAccessFlags before, VkAccessFlags after) {
  VkImageMemoryBarrier barrier{};
  barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  barrier.srcAccessMask = before;
  barrier.dstAccessMask = after;
  barrier.oldLayout = from;
  barrier.newLayout = to;
  barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image = image;
  barrier.subresourceRange = {aspects, 0, 1, 0, 1};
  return barrier;
}

constexpr VkPipelineStageFlags kDepthStages =
    VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
    VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
constexpr VkAccessFlags kDepthAccess =
    VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
    VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
constexpr VkAccessFlags kAnyAccess =
    VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;

}  // namespace

struct VulkanReShadeDepth::Impl {
  VkDevice device = VK_NULL_HANDLE;
  VkPhysicalDeviceMemoryProperties memory{};
  bool registered = false;
  bool resolves = false;
  bool failed = false;
  bool distrusted = false;
  bool announced = false;
  std::atomic<std::uint32_t> watch{0};
  std::uint32_t watches = 0;

  std::mutex mutex;
  VkExtent2D window{};
  std::unordered_set<std::uint64_t> known;
  std::unordered_map<VkImage, DepthImage> images;
  std::unordered_map<VkImageView, VkImage> views;
  std::unordered_map<VkFramebuffer, std::vector<VkImage>> framebuffers;
  std::unordered_map<VkRenderPass, PassInfo> passes;
  std::unordered_map<VkCommandBuffer, std::unique_ptr<Recording>> recordings;

  OwnImage stand_in;
  bool stand_in_ready = false;
  bool stand_in_listed = true;
  std::vector<ResolvePass> resolve_passes;
  std::vector<std::unique_ptr<Target>> targets;

  Scene wanted;
  Scene candidate;
  std::uint32_t candidate_presents = 0;
  std::uint32_t resized_presents = 0;
  Target* shown = nullptr;
  bool left_to_reshade = false;
  bool effects_ran = false;
  std::uint32_t idle_presents = 0;
  Scene frame_best;
  std::uint64_t frame_best_vertices = 0;
  std::uint64_t frame_vertices = 0;
  bool frame_missed = false;
  std::uint64_t presents = 1;
  std::uint64_t completed = 0;

  Recording* Find(VkCommandBuffer command_buffer) {
    const std::uint64_t now = g_generation.load(std::memory_order_acquire);
    if (t_lookup.generation == now &&
        t_lookup.command_buffer == command_buffer) {
      return t_lookup.recording;
    }
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = recordings.find(command_buffer);
    t_lookup = {now, command_buffer,
                found != recordings.end() ? found->second.get() : nullptr};
    return t_lookup.recording;
  }

  Recording* Watched(VkCommandBuffer command_buffer) {
    const std::uint32_t now = watch.load(std::memory_order_relaxed);
    if (now == 0) {
      return nullptr;
    }
    Recording* recording = Find(command_buffer);
    return recording != nullptr && recording->watch == now ? recording
                                                           : nullptr;
  }

  void Watch(bool on) {
    if (!on) {
      watch.store(0, std::memory_order_relaxed);
    } else if (watch.load(std::memory_order_relaxed) == 0) {
      watch.store(++watches, std::memory_order_relaxed);
    }
  }

  bool Usable() const { return !failed && !distrusted; }

  void Fail(const char* what) {
    if (!failed) {
      std::fprintf(stderr,
                   "  [reshade] %s, ReShade picks the depth buffer on its "
                   "own\n",
                   what);
    }
    failed = true;
  }

  void Forget(Recording* recording) {
    completed = std::max(completed, recording->submitted_at);
    for (Target* target : recording->uses) {
      --target->recorded;
    }
    const bool primary = recording->primary;
    *recording = {};
    recording->primary = primary;
    recording->watch = watch.load(std::memory_order_relaxed);
  }

  void Use(Recording* recording, Target* target) {
    if (std::find(recording->uses.begin(), recording->uses.end(), target) ==
        recording->uses.end()) {
      recording->uses.push_back(target);
      ++target->recorded;
    }
  }

  bool FillsWindow(const VkRect2D& rect, const VkExtent3D& image) const {
    const std::int64_t width = rect.extent.width;
    const std::int64_t height = rect.extent.height;
    const std::int64_t window_width = window.width;
    const std::int64_t window_height = window.height;
    return window_width != 0 && window_height != 0 && height != 0 &&
           rect.offset.x == 0 && rect.offset.y == 0 && width <= image.width &&
           height <= image.height && width * 4 >= window_width &&
           std::llabs(width * window_height - height * window_width) <=
               kRoundedPixels * (window_width + window_height);
  }

  void BeginPass(VkCommandBuffer command_buffer,
                 const VkRenderPassBeginInfo* info) {
    Recording* recording = Watched(command_buffer);
    if (recording == nullptr || info == nullptr) {
      return;
    }
    recording->had_pass = true;
    recording->in_pass = true;
    recording->shape_count = 0;
    recording->depth = VK_NULL_HANDLE;
    recording->area = info->renderArea;
    std::lock_guard<std::mutex> lock(mutex);
    const auto pass = passes.find(info->renderPass);
    const auto framebuffer = framebuffers.find(info->framebuffer);
    if (pass == passes.end() || framebuffer == framebuffers.end() ||
        pass->second.depth >= framebuffer->second.size()) {
      return;
    }
    recording->pass = pass->second;
    recording->depth = framebuffer->second[pass->second.depth];
    if (recording->depth == recording->from &&
        recording->pass.load != VK_ATTACHMENT_LOAD_OP_LOAD) {
      LeaveScene(command_buffer, recording);
    }
  }

  void EndPass(VkCommandBuffer command_buffer) {
    Recording* recording = Watched(command_buffer);
    if (recording == nullptr || !recording->in_pass) {
      return;
    }
    recording->in_pass = false;
    recording->drawn = nullptr;
    if (recording->depth == VK_NULL_HANDLE) {
      return;
    }
    const PassInfo& pass = recording->pass;
    const bool goes_on = recording->depth == recording->from;
    if (goes_on) {
      recording->layout = pass.final_layout;
    }
    if (!recording->primary || !pass.has_color || recording->shape_count == 0 ||
        pass.load == VK_ATTACHMENT_LOAD_OP_DONT_CARE) {
      return;
    }
    const Shape& shape = *std::max_element(
        recording->shapes, recording->shapes + recording->shape_count,
        [](const Shape& a, const Shape& b) { return a.vertices < b.vertices; });
    if (shape.vertices <= kFullscreenVertices) {
      return;
    }
    std::lock_guard<std::mutex> lock(mutex);
    const auto image = images.find(recording->depth);
    if (!Usable() || image == images.end() ||
        !FillsWindow(shape.rect, image->second.extent)) {
      return;
    }
    const Scene scene{image->second.format, shape.rect.extent.width,
                      shape.rect.extent.height};
    if (shape.vertices > recording->best_vertices) {
      recording->best = scene;
      recording->best_vertices = shape.vertices;
      if (resized_presents != 0) {
        wanted = scene;
      }
    }
    if (!(scene == wanted) ||
        (!goes_on && shape.vertices <= recording->vertices)) {
      return;
    }
    recording->scene = scene;
    recording->from = recording->depth;
    recording->layout = pass.final_layout;
    recording->vertices =
        goes_on ? recording->vertices + shape.vertices : shape.vertices;
    recording->pending = true;
  }

  template <typename Barrier>
  void Barriers(VkCommandBuffer command_buffer, std::uint32_t count,
                const Barrier* barriers) {
    Recording* recording = Watched(command_buffer);
    if (recording == nullptr || recording->in_pass ||
        recording->from == VK_NULL_HANDLE) {
      return;
    }
    for (std::uint32_t index = 0; index < count; ++index) {
      const Barrier& barrier = barriers[index];
      if (barrier.image != recording->from ||
          barrier.oldLayout == barrier.newLayout ||
          (barrier.subresourceRange.aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT) ==
              0) {
        continue;
      }
      if (barrier.oldLayout == VK_IMAGE_LAYOUT_UNDEFINED) {
        std::lock_guard<std::mutex> lock(mutex);
        LeaveScene(command_buffer, recording);
        return;
      }
      recording->layout = barrier.newLayout;
    }
  }

  void LeaveScene(VkCommandBuffer command_buffer, Recording* recording) {
    if (recording->pending) {
      Capture(command_buffer, recording);
    }
    recording->from = VK_NULL_HANDLE;
  }

  void Capture(VkCommandBuffer command_buffer, Recording* recording) {
    recording->pending = false;
    const auto image = images.find(recording->from);
    Target* target = Usable() && image != images.end() && image->second.readable
                         ? Copy(command_buffer, *recording, image->second)
                         : nullptr;
    if (target == nullptr) {
      recording->missed = true;
      return;
    }
    Use(recording, target);
    recording->target = target;
    if (!announced) {
      announced = true;
      std::fprintf(stderr,
                   "  [reshade] ReShade gets the depth of the 3D from Blox7 "
                   "(%ux%u, %u samples)\n",
                   target->scene.width, target->scene.height,
                   static_cast<unsigned>(image->second.samples));
    }
  }

  Target* Copy(VkCommandBuffer command_buffer, const Recording& recording,
               const DepthImage& image) {
    const Scene& scene = recording.scene;
    const bool multisampled = image.samples != VK_SAMPLE_COUNT_1_BIT;
    const bool cropped = image.extent.width != scene.width ||
                         image.extent.height != scene.height;
    Target* target = TargetFor(scene, multisampled && !cropped);
    if (target == nullptr) {
      return nullptr;
    }
    VkImage from = recording.from;
    VkImageLayout layout = recording.layout;
    if (multisampled) {
      const VkImageLayout resolved =
          cropped ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
                  : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      const VkRenderPass pass =
          ResolvePassFor(image.format, image.samples, layout, resolved);
      const Resolve* resolve = pass != VK_NULL_HANDLE
                                   ? ResolveFor(from, image, pass, target)
                                   : nullptr;
      if (resolve == nullptr) {
        return nullptr;
      }
      VkRenderPassBeginInfo info{};
      info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
      info.renderPass = pass;
      info.framebuffer = resolve->framebuffer;
      info.renderArea.extent = {scene.width, scene.height};
      g_vk.vkCmdBeginRenderPass(command_buffer, &info,
                                VK_SUBPASS_CONTENTS_INLINE);
      g_vk.vkCmdEndRenderPass(command_buffer);
      if (!cropped) {
        return target;
      }
      from = resolve->whole.image;
      layout = resolved;
    }
    const VkImageAspectFlags aspects = Aspects(image.format);
    VkImageMemoryBarrier barriers[2] = {
        Transition(from, aspects, layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT),
        Transition(target->image, aspects, VK_IMAGE_LAYOUT_UNDEFINED,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT)};
    g_vk.vkCmdPipelineBarrier(
        command_buffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 2, barriers);
    VkImageCopy copy{};
    copy.srcSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
    copy.dstSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
    copy.extent = {scene.width, scene.height, 1};
    g_vk.vkCmdCopyImage(command_buffer, from,
                        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target->image,
                        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    barriers[0] =
        Transition(from, aspects, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, layout,
                   0, kAnyAccess);
    barriers[1] =
        Transition(target->image, aspects, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
    g_vk.vkCmdPipelineBarrier(command_buffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                              VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr,
                              0, nullptr, 2, barriers);
    return target;
  }

  void PrepareStandIn(VkCommandBuffer command_buffer, Recording* recording) {
    if (!Usable() || (stand_in_ready && stand_in_listed)) {
      return;
    }
    if (stand_in.image == VK_NULL_HANDLE) {
      stand_in.scene.width = kStandInSize;
      stand_in.scene.height = kStandInSize;
      if (!CreateImage(&stand_in, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
                                      VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                      VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
        DestroyImage(stand_in);
        stand_in = {};
        Fail("the driver refused another depth buffer");
        return;
      }
    }
    VkImageMemoryBarrier barrier = Transition(
        stand_in.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
        VK_ACCESS_MEMORY_WRITE_BIT, kAnyAccess);
    if (!stand_in_listed) {
      const VkImageMemoryBarrier clearing = Transition(
          stand_in.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_MEMORY_WRITE_BIT,
          VK_ACCESS_TRANSFER_WRITE_BIT);
      g_vk.vkCmdPipelineBarrier(command_buffer,
                                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr,
                                0, nullptr, 1, &clearing);
      const VkClearDepthStencilValue value{};
      g_vk.vkCmdClearDepthStencilImage(command_buffer, stand_in.image,
                                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                       &value, 1, &clearing.subresourceRange);
      barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    }
    g_vk.vkCmdPipelineBarrier(command_buffer,
                              VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                              VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr,
                              0, nullptr, 1, &barrier);
    recording->stand_in = true;
  }

  VkRenderPass ResolvePassFor(VkFormat format, VkSampleCountFlagBits samples,
                              VkImageLayout from, VkImageLayout to) {
    for (const ResolvePass& pass : resolve_passes) {
      if (pass.format == format && pass.samples == samples &&
          pass.from == from && pass.to == to) {
        return pass.pass;
      }
    }
    VkAttachmentDescription2 attachments[2]{};
    attachments[0].sType = VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2;
    attachments[0].format = format;
    attachments[0].samples = samples;
    attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[0].initialLayout = from;
    attachments[0].finalLayout = from;
    attachments[1] = attachments[0];
    attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachments[1].finalLayout = to;
    VkAttachmentReference2 references[2]{};
    for (std::uint32_t index = 0; index < 2; ++index) {
      references[index].sType = VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2;
      references[index].attachment = index;
      references[index].layout =
          VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
      references[index].aspectMask = Aspects(format);
    }
    VkSubpassDescriptionDepthStencilResolve resolve{};
    resolve.sType = VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_DEPTH_STENCIL_RESOLVE;
    resolve.depthResolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
    resolve.stencilResolveMode =
        (Aspects(format) & VK_IMAGE_ASPECT_STENCIL_BIT) != 0
            ? VK_RESOLVE_MODE_SAMPLE_ZERO_BIT
            : VK_RESOLVE_MODE_NONE;
    resolve.pDepthStencilResolveAttachment = &references[1];
    VkSubpassDescription2 subpass{};
    subpass.sType = VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2;
    subpass.pNext = &resolve;
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.pDepthStencilAttachment = &references[0];
    constexpr VkPipelineStageFlags kStages =
        kDepthStages | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    constexpr VkAccessFlags kAccess = kDepthAccess |
                                      VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                                      VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    VkSubpassDependency2 dependencies[2]{};
    dependencies[0].sType = VK_STRUCTURE_TYPE_SUBPASS_DEPENDENCY_2;
    dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[0].srcStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    dependencies[0].dstStageMask = kStages;
    dependencies[0].srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    dependencies[0].dstAccessMask = kAccess;
    dependencies[1].sType = VK_STRUCTURE_TYPE_SUBPASS_DEPENDENCY_2;
    dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[1].srcStageMask = kStages;
    dependencies[1].dstStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    dependencies[1].srcAccessMask = kAccess;
    dependencies[1].dstAccessMask = kAnyAccess;
    VkRenderPassCreateInfo2 info{};
    info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2;
    info.attachmentCount = 2;
    info.pAttachments = attachments;
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    info.dependencyCount = 2;
    info.pDependencies = dependencies;
    VkRenderPass pass = VK_NULL_HANDLE;
    if (g_vk.vkCreateRenderPass2(device, &info, nullptr, &pass) != VK_SUCCESS) {
      Fail("the driver refused to resolve multisampled depth");
      return VK_NULL_HANDLE;
    }
    resolve_passes.push_back({format, samples, from, to, pass});
    return pass;
  }

  const Resolve* ResolveFor(VkImage from, const DepthImage& image,
                            VkRenderPass pass, Target* target) {
    for (const Resolve& resolve : target->resolves) {
      if (resolve.from == from) {
        return &resolve;
      }
    }
    Resolve resolve;
    resolve.from = from;
    resolve.whole.scene = {image.format, image.extent.width,
                           image.extent.height};
    if (target->resolved_into ||
        CreateImage(&resolve.whole,
                    VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) {
      resolve.view = View(from, image.format);
    }
    if (resolve.view != VK_NULL_HANDLE) {
      const VkImageView attachments[2] = {
          resolve.view,
          target->resolved_into ? target->view : resolve.whole.view};
      VkFramebufferCreateInfo info{};
      info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
      info.renderPass = pass;
      info.attachmentCount = 2;
      info.pAttachments = attachments;
      info.width = image.extent.width;
      info.height = image.extent.height;
      info.layers = 1;
      if (g_vk.vkCreateFramebuffer(device, &info, nullptr,
                                   &resolve.framebuffer) != VK_SUCCESS) {
        resolve.framebuffer = VK_NULL_HANDLE;
      }
    }
    if (resolve.framebuffer == VK_NULL_HANDLE) {
      DestroyResolve(resolve);
      Fail("the driver refused to resolve multisampled depth");
      return nullptr;
    }
    target->resolves.push_back(resolve);
    return &target->resolves.back();
  }

  Target* TargetFor(const Scene& scene, bool resolved_into) {
    for (const auto& target : targets) {
      if (target->scene == scene && target->resolved_into == resolved_into) {
        return target.get();
      }
    }
    auto target = std::make_unique<Target>();
    target->scene = scene;
    target->resolved_into = resolved_into;
    if (!CreateImage(
            target.get(),
            VK_IMAGE_USAGE_SAMPLED_BIT |
                (resolved_into ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                               : VK_IMAGE_USAGE_TRANSFER_DST_BIT))) {
      DestroyImage(*target);
      Fail("the driver refused another depth buffer");
      return nullptr;
    }
    targets.push_back(std::move(target));
    return targets.back().get();
  }

  bool CreateImage(OwnImage* own, VkImageUsageFlags usage) {
    const Scene& scene = own->scene;
    VkImageCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = scene.format;
    info.extent = {scene.width, scene.height, 1};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = usage;
    if (g_vk.vkCreateImage(device, &info, nullptr, &own->image) != VK_SUCCESS) {
      own->image = VK_NULL_HANDLE;
      return false;
    }
    known.insert(Handle(own->image));
    VkMemoryRequirements requirements{};
    g_vk.vkGetImageMemoryRequirements(device, own->image, &requirements);
    std::uint32_t type = 0;
    while (type < memory.memoryTypeCount &&
           ((requirements.memoryTypeBits & (1u << type)) == 0 ||
            (memory.memoryTypes[type].propertyFlags &
             VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) == 0)) {
      ++type;
    }
    VkMemoryAllocateInfo allocation{};
    allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = type;
    if (type == memory.memoryTypeCount ||
        g_vk.vkAllocateMemory(device, &allocation, nullptr, &own->memory) !=
            VK_SUCCESS ||
        g_vk.vkBindImageMemory(device, own->image, own->memory, 0) !=
            VK_SUCCESS) {
      return false;
    }
    own->view = View(own->image, scene.format);
    return own->view != VK_NULL_HANDLE;
  }

  VkImageView View(VkImage image, VkFormat format) {
    VkImageViewCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    info.image = image;
    info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    info.format = format;
    info.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    VkImageView view = VK_NULL_HANDLE;
    return g_vk.vkCreateImageView(device, &info, nullptr, &view) == VK_SUCCESS
               ? view
               : VK_NULL_HANDLE;
  }

  void DestroyTarget(const Target& target) {
    for (const Resolve& resolve : target.resolves) {
      DestroyResolve(resolve);
    }
    DestroyImage(target);
  }

  void DestroyResolve(const Resolve& resolve) {
    g_vk.vkDestroyFramebuffer(device, resolve.framebuffer, nullptr);
    g_vk.vkDestroyImageView(device, resolve.view, nullptr);
    DestroyImage(resolve.whole);
  }

  void DestroyImage(const OwnImage& own) {
    g_vk.vkDestroyImageView(device, own.view, nullptr);
    g_vk.vkDestroyImage(device, own.image, nullptr);
    g_vk.vkFreeMemory(device, own.memory, nullptr);
  }

  void DestroyObjects() {
    for (const auto& target : targets) {
      DestroyTarget(*target);
    }
    for (const ResolvePass& pass : resolve_passes) {
      g_vk.vkDestroyRenderPass(device, pass.pass, nullptr);
    }
    DestroyImage(stand_in);
  }

  void Offer(ReShadeDepthPick* pick) {
    if ((pick->used != 0 && known.count(pick->used) == 0) ||
        (pick->picked != 0 && known.count(pick->picked) == 0)) {
      if (!distrusted) {
        std::fprintf(stderr,
                     "  [reshade] this version stores its depth buffer "
                     "differently, it picks one on its own\n");
      }
      distrusted = true;
    }
    const bool offered =
        pick->picked != 0 && pick->picked == Handle(stand_in.image);
    if (pick->picked != 0 && !offered &&
        (distrusted ||
         images.count(reinterpret_cast<VkImage>(pick->picked)) != 0)) {
      return;
    }
    if (stand_in_ready && !left_to_reshade && Usable()) {
      pick->picked = Handle(stand_in.image);
    } else if (offered) {
      pick->picked = 0;
    }
  }

  std::optional<std::uint64_t> EffectsBegin(const ReShadeDepthPick& pick) {
    std::lock_guard<std::mutex> lock(mutex);
    const bool offered =
        pick.picked != 0 && pick.picked == Handle(stand_in.image);
    if (!Usable() || (pick.picked != 0 && !offered)) {
      return std::nullopt;
    }
    effects_ran = true;
    Watch(true);
    if (!offered) {
      return std::nullopt;
    }
    stand_in_listed = stand_in_listed && pick.used == pick.picked;
    return shown != nullptr ? Handle(shown->view) : 0;
  }

  void NextFrame() {
    if (!(frame_best == wanted) && frame_best_vertices > 2 * frame_vertices) {
      candidate_presents = frame_best == candidate ? candidate_presents + 1 : 1;
      candidate = frame_best;
      if (candidate_presents >= kPresentsBeforeSwitch) {
        wanted = candidate;
      }
    } else if (frame_best_vertices != 0) {
      candidate_presents = 0;
    }
    if (frame_missed && frame_vertices == 0) {
      left_to_reshade = true;
    }
    if (frame_best_vertices != 0) {
      idle_presents = 0;
      resized_presents -= resized_presents != 0 ? 1 : 0;
    } else {
      ++idle_presents;
    }
    if (!Usable() || left_to_reshade ||
        idle_presents >= kPresentsWithoutScene) {
      shown = nullptr;
    }
    frame_best_vertices = 0;
    frame_vertices = 0;
    frame_missed = false;
    for (auto target = targets.begin(); target != targets.end();) {
      Target& own = **target;
      if (&own == shown || own.recorded != 0 ||
          ReShadeReadsDepth(Handle(own.view))) {
        own.used_at = presents;
      }
      if (own.used_at < completed) {
        DestroyTarget(own);
        target = targets.erase(target);
      } else {
        ++target;
      }
    }
    ++presents;
  }
};

namespace {

VulkanReShadeDepth::Impl* g_depth = nullptr;

Recording* WatchedRecording(VkCommandBuffer command_buffer) {
  return g_depth != nullptr ? g_depth->Watched(command_buffer) : nullptr;
}

void NoteBegin(VkCommandBuffer command_buffer,
               const VkRenderPassBeginInfo* info) {
  if (g_depth != nullptr) {
    g_depth->BeginPass(command_buffer, info);
  }
}

void NoteEnd(VkCommandBuffer command_buffer) {
  if (g_depth != nullptr) {
    g_depth->EndPass(command_buffer);
  }
}

template <typename Barrier>
void NoteBarriers(VkCommandBuffer command_buffer, std::uint32_t count,
                  const Barrier* barriers) {
  if (g_depth != nullptr) {
    g_depth->Barriers(command_buffer, count, barriers);
  }
}

void NoteViewport(VkCommandBuffer command_buffer, std::uint32_t first,
                  std::uint32_t count, const VkViewport* viewports) {
  Recording* recording = WatchedRecording(command_buffer);
  if (recording != nullptr && first == 0 && count != 0) {
    recording->viewport = RectOf(viewports[0]);
    recording->has_viewport = true;
    recording->drawn = nullptr;
  }
}

void NoteDraw(VkCommandBuffer command_buffer, std::uint64_t vertices) {
  if (Recording* recording = WatchedRecording(command_buffer)) {
    recording->Draw(vertices);
  }
}

VKAPI_ATTR VkResult VKAPI_CALL CreateFramebuffer(
    VkDevice device, const VkFramebufferCreateInfo* info,
    const VkAllocationCallbacks* allocator, VkFramebuffer* framebuffer) {
  const VkResult result =
      g_vk.vkCreateFramebuffer(device, info, allocator, framebuffer);
  if (result != VK_SUCCESS || g_depth == nullptr) {
    return result;
  }
  std::vector<VkImage> attachments;
  std::lock_guard<std::mutex> lock(g_depth->mutex);
  if ((info->flags & VK_FRAMEBUFFER_CREATE_IMAGELESS_BIT) == 0) {
    for (std::uint32_t index = 0; index < info->attachmentCount; ++index) {
      const auto view = g_depth->views.find(info->pAttachments[index]);
      attachments.push_back(view != g_depth->views.end() ? view->second
                                                         : VK_NULL_HANDLE);
    }
  }
  g_depth->framebuffers[*framebuffer] = std::move(attachments);
  return result;
}

VKAPI_ATTR void VKAPI_CALL
DestroyFramebuffer(VkDevice device, VkFramebuffer framebuffer,
                   const VkAllocationCallbacks* allocator) {
  if (g_depth != nullptr) {
    std::lock_guard<std::mutex> lock(g_depth->mutex);
    g_depth->framebuffers.erase(framebuffer);
  }
  g_vk.vkDestroyFramebuffer(device, framebuffer, allocator);
}

VKAPI_ATTR void VKAPI_CALL CmdBeginRenderPass(VkCommandBuffer command_buffer,
                                              const VkRenderPassBeginInfo* info,
                                              VkSubpassContents contents) {
  NoteBegin(command_buffer, info);
  g_vk.vkCmdBeginRenderPass(command_buffer, info, contents);
}

VKAPI_ATTR void VKAPI_CALL CmdBeginRenderPass2(
    VkCommandBuffer command_buffer, const VkRenderPassBeginInfo* info,
    const VkSubpassBeginInfo* subpass) {
  NoteBegin(command_buffer, info);
  g_vk.vkCmdBeginRenderPass2(command_buffer, info, subpass);
}

VKAPI_ATTR void VKAPI_CALL CmdBeginRenderPass2KHR(
    VkCommandBuffer command_buffer, const VkRenderPassBeginInfo* info,
    const VkSubpassBeginInfo* subpass) {
  NoteBegin(command_buffer, info);
  g_vk.vkCmdBeginRenderPass2KHR(command_buffer, info, subpass);
}

VKAPI_ATTR void VKAPI_CALL CmdEndRenderPass(VkCommandBuffer command_buffer) {
  g_vk.vkCmdEndRenderPass(command_buffer);
  NoteEnd(command_buffer);
}

VKAPI_ATTR void VKAPI_CALL CmdEndRenderPass2(VkCommandBuffer command_buffer,
                                             const VkSubpassEndInfo* info) {
  g_vk.vkCmdEndRenderPass2(command_buffer, info);
  NoteEnd(command_buffer);
}

VKAPI_ATTR void VKAPI_CALL CmdEndRenderPass2KHR(VkCommandBuffer command_buffer,
                                                const VkSubpassEndInfo* info) {
  g_vk.vkCmdEndRenderPass2KHR(command_buffer, info);
  NoteEnd(command_buffer);
}

VKAPI_ATTR void VKAPI_CALL CmdPipelineBarrier(
    VkCommandBuffer command_buffer, VkPipelineStageFlags before,
    VkPipelineStageFlags after, VkDependencyFlags flags,
    std::uint32_t memory_count, const VkMemoryBarrier* memory,
    std::uint32_t buffer_count, const VkBufferMemoryBarrier* buffers,
    std::uint32_t image_count, const VkImageMemoryBarrier* images) {
  NoteBarriers(command_buffer, image_count, images);
  g_vk.vkCmdPipelineBarrier(command_buffer, before, after, flags, memory_count,
                            memory, buffer_count, buffers, image_count, images);
}

VKAPI_ATTR void VKAPI_CALL CmdPipelineBarrier2(VkCommandBuffer command_buffer,
                                               const VkDependencyInfo* info) {
  NoteBarriers(command_buffer, info->imageMemoryBarrierCount,
               info->pImageMemoryBarriers);
  g_vk.vkCmdPipelineBarrier2(command_buffer, info);
}

VKAPI_ATTR void VKAPI_CALL CmdPipelineBarrier2KHR(
    VkCommandBuffer command_buffer, const VkDependencyInfo* info) {
  NoteBarriers(command_buffer, info->imageMemoryBarrierCount,
               info->pImageMemoryBarriers);
  g_vk.vkCmdPipelineBarrier2KHR(command_buffer, info);
}

VKAPI_ATTR void VKAPI_CALL CmdSetViewport(VkCommandBuffer command_buffer,
                                          std::uint32_t first,
                                          std::uint32_t count,
                                          const VkViewport* viewports) {
  g_vk.vkCmdSetViewport(command_buffer, first, count, viewports);
  NoteViewport(command_buffer, first, count, viewports);
}

VKAPI_ATTR void VKAPI_CALL
CmdSetViewportWithCount(VkCommandBuffer command_buffer, std::uint32_t count,
                        const VkViewport* viewports) {
  g_vk.vkCmdSetViewportWithCount(command_buffer, count, viewports);
  NoteViewport(command_buffer, 0, count, viewports);
}

VKAPI_ATTR void VKAPI_CALL
CmdSetViewportWithCountEXT(VkCommandBuffer command_buffer, std::uint32_t count,
                           const VkViewport* viewports) {
  g_vk.vkCmdSetViewportWithCountEXT(command_buffer, count, viewports);
  NoteViewport(command_buffer, 0, count, viewports);
}

VKAPI_ATTR void VKAPI_CALL CmdDraw(VkCommandBuffer command_buffer,
                                   std::uint32_t vertices,
                                   std::uint32_t instances,
                                   std::uint32_t first_vertex,
                                   std::uint32_t first_instance) {
  g_vk.vkCmdDraw(command_buffer, vertices, instances, first_vertex,
                 first_instance);
  NoteDraw(command_buffer, std::uint64_t{vertices} * instances);
}

VKAPI_ATTR void VKAPI_CALL CmdDrawIndexed(VkCommandBuffer command_buffer,
                                          std::uint32_t indices,
                                          std::uint32_t instances,
                                          std::uint32_t first_index,
                                          std::int32_t vertex_offset,
                                          std::uint32_t first_instance) {
  g_vk.vkCmdDrawIndexed(command_buffer, indices, instances, first_index,
                        vertex_offset, first_instance);
  NoteDraw(command_buffer, std::uint64_t{indices} * instances);
}

VKAPI_ATTR void VKAPI_CALL CmdDrawIndirect(VkCommandBuffer command_buffer,
                                           VkBuffer buffer, VkDeviceSize offset,
                                           std::uint32_t count,
                                           std::uint32_t stride) {
  g_vk.vkCmdDrawIndirect(command_buffer, buffer, offset, count, stride);
  NoteDraw(command_buffer, kIndirectVertices * count);
}

VKAPI_ATTR void VKAPI_CALL CmdDrawIndexedIndirect(
    VkCommandBuffer command_buffer, VkBuffer buffer, VkDeviceSize offset,
    std::uint32_t count, std::uint32_t stride) {
  g_vk.vkCmdDrawIndexedIndirect(command_buffer, buffer, offset, count, stride);
  NoteDraw(command_buffer, kIndirectVertices * count);
}

}  // namespace

VulkanReShadeDepth::~VulkanReShadeDepth() {
  if (g_depth == impl_) {
    g_depth = nullptr;
  }
  delete impl_;
}

PFN_vkVoidFunction VulkanReShadeDepth::DeviceProc(const char* name) {
#define BLOX7_DEPTH_HOOK(function)                         \
  if (std::strcmp(name, "vk" #function) == 0) {            \
    return reinterpret_cast<PFN_vkVoidFunction>(function); \
  }
  BLOX7_DEPTH_HOOK(CreateFramebuffer)
  BLOX7_DEPTH_HOOK(DestroyFramebuffer)
  BLOX7_DEPTH_HOOK(CmdBeginRenderPass)
  BLOX7_DEPTH_HOOK(CmdBeginRenderPass2)
  BLOX7_DEPTH_HOOK(CmdBeginRenderPass2KHR)
  BLOX7_DEPTH_HOOK(CmdEndRenderPass)
  BLOX7_DEPTH_HOOK(CmdEndRenderPass2)
  BLOX7_DEPTH_HOOK(CmdEndRenderPass2KHR)
  BLOX7_DEPTH_HOOK(CmdPipelineBarrier)
  BLOX7_DEPTH_HOOK(CmdPipelineBarrier2)
  BLOX7_DEPTH_HOOK(CmdPipelineBarrier2KHR)
  BLOX7_DEPTH_HOOK(CmdSetViewport)
  BLOX7_DEPTH_HOOK(CmdSetViewportWithCount)
  BLOX7_DEPTH_HOOK(CmdSetViewportWithCountEXT)
  BLOX7_DEPTH_HOOK(CmdDraw)
  BLOX7_DEPTH_HOOK(CmdDrawIndexed)
  BLOX7_DEPTH_HOOK(CmdDrawIndirect)
  BLOX7_DEPTH_HOOK(CmdDrawIndexedIndirect)
#undef BLOX7_DEPTH_HOOK
  return nullptr;
}

void VulkanReShadeDepth::RegisterDevice(
    VkDevice device, std::uint32_t api_version,
    const VkPhysicalDeviceMemoryProperties& memory,
    PFN_vkGetDeviceProcAddr get_device_proc_addr) {
#define BLOX7_DEPTH_LOAD(name)                                     \
  if (const auto function = get_device_proc_addr(device, #name)) { \
    g_vk.name = reinterpret_cast<PFN_##name>(function);            \
  }
  BLOX7_DEPTH_FUNCTIONS(BLOX7_DEPTH_LOAD)
#undef BLOX7_DEPTH_LOAD
  if (impl_ != nullptr) {
    return;
  }
  impl_ = new Impl;
  impl_->device = device;
  impl_->memory = memory;
  impl_->resolves =
      api_version >= VK_API_VERSION_1_2 &&
      get_device_proc_addr(device, "vkCreateRenderPass2") != nullptr;
  impl_->registered =
      RegisterReShadeAddon([depth = impl_](const ReShadeDepthPick& pick) {
        return depth->EffectsBegin(pick);
      });
  g_depth = impl_;
}

void VulkanReShadeDepth::ReleaseDevice(VkDevice device) {
  if (impl_ == nullptr || impl_->device != device) {
    return;
  }
  std::lock_guard<std::mutex> lock(impl_->mutex);
  for (auto& [command_buffer, recording] : impl_->recordings) {
    impl_->Forget(recording.get());
  }
  impl_->recordings.clear();
  impl_->images.clear();
  impl_->views.clear();
  impl_->framebuffers.clear();
  impl_->passes.clear();
  g_generation.fetch_add(1, std::memory_order_release);
}

void VulkanReShadeDepth::DestroyDevice(VkDevice device) {
  if (impl_ == nullptr || impl_->device != device) {
    return;
  }
  if (impl_->registered) {
    UnregisterReShadeAddon();
  }
  impl_->DestroyObjects();
  g_depth = nullptr;
  delete impl_;
  impl_ = nullptr;
  g_generation.fetch_add(1, std::memory_order_release);
}

void VulkanReShadeDepth::SwapchainCreated(VkDevice device, VkExtent2D extent) {
  if (impl_ == nullptr || impl_->device != device) {
    return;
  }
  std::lock_guard<std::mutex> lock(impl_->mutex);
  if (impl_->window.width != extent.width ||
      impl_->window.height != extent.height) {
    impl_->resized_presents = kPresentsBeforeSwitch;
  }
  impl_->window = extent;
  if (impl_->targets.empty()) {
    impl_->wanted.width = extent.width;
    impl_->wanted.height = extent.height;
  }
}

void VulkanReShadeDepth::ImageCreated(VkDevice device, VkImage image,
                                      const VkImageCreateInfo& info) {
  if (impl_ == nullptr || impl_->device != device ||
      (info.usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) == 0) {
    return;
  }
  const bool single = info.samples == VK_SAMPLE_COUNT_1_BIT;
  DepthImage depth;
  depth.format = info.format;
  depth.extent = info.extent;
  depth.samples = info.samples;
  depth.readable = Aspects(info.format) != 0 &&
                   info.imageType == VK_IMAGE_TYPE_2D && info.mipLevels == 1 &&
                   info.arrayLayers == 1 &&
                   (single ? (info.usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0
                           : impl_->resolves);
  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->images[image] = depth;
  impl_->known.insert(Handle(image));
}

void VulkanReShadeDepth::ImageDestroyed(VkDevice device, VkImage image) {
  if (impl_ == nullptr || impl_->device != device) {
    return;
  }
  std::lock_guard<std::mutex> lock(impl_->mutex);
  if (impl_->images.erase(image) == 0) {
    return;
  }
  for (const auto& target : impl_->targets) {
    const auto gone = std::partition(
        target->resolves.begin(), target->resolves.end(),
        [image](const Resolve& resolve) { return resolve.from != image; });
    std::for_each(gone, target->resolves.end(), [this](const Resolve& resolve) {
      impl_->DestroyResolve(resolve);
    });
    target->resolves.erase(gone, target->resolves.end());
  }
}

void VulkanReShadeDepth::ImageViewCreated(VkDevice device, VkImageView view,
                                          VkImage image) {
  if (impl_ == nullptr || impl_->device != device) {
    return;
  }
  std::lock_guard<std::mutex> lock(impl_->mutex);
  if (impl_->images.count(image) != 0) {
    impl_->views[view] = image;
  }
}

void VulkanReShadeDepth::RenderPassCreated(VkDevice device,
                                           VkRenderPass render_pass,
                                           const VkRenderPassCreateInfo& info) {
  if (impl_ != nullptr && impl_->device == device) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->passes[render_pass] = ReadPass(info);
  }
}

void VulkanReShadeDepth::RenderPassCreated(
    VkDevice device, VkRenderPass render_pass,
    const VkRenderPassCreateInfo2& info) {
  if (impl_ != nullptr && impl_->device == device) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->passes[render_pass] = ReadPass(info);
  }
}

void VulkanReShadeDepth::CommandBuffersAllocated(
    VkDevice device, const VkCommandBufferAllocateInfo& info,
    const VkCommandBuffer* command_buffers) {
  if (impl_ == nullptr || impl_->device != device) {
    return;
  }
  std::lock_guard<std::mutex> lock(impl_->mutex);
  for (std::uint32_t index = 0; index < info.commandBufferCount; ++index) {
    auto& recording = impl_->recordings[command_buffers[index]];
    if (recording == nullptr) {
      recording = std::make_unique<Recording>();
    }
    recording->primary = info.level == VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  }
  g_generation.fetch_add(1, std::memory_order_release);
}

void VulkanReShadeDepth::CommandBufferReset(VkCommandBuffer command_buffer) {
  Recording* recording =
      impl_ != nullptr ? impl_->Find(command_buffer) : nullptr;
  if (recording != nullptr) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->Forget(recording);
  }
}

void VulkanReShadeDepth::CommandBufferFreed(VkCommandBuffer command_buffer) {
  if (impl_ == nullptr) {
    return;
  }
  std::lock_guard<std::mutex> lock(impl_->mutex);
  const auto found = impl_->recordings.find(command_buffer);
  if (found != impl_->recordings.end()) {
    impl_->Forget(found->second.get());
    impl_->recordings.erase(found);
    g_generation.fetch_add(1, std::memory_order_release);
  }
}

void VulkanReShadeDepth::CommandBufferEnding(VkCommandBuffer command_buffer) {
  Recording* recording =
      impl_ != nullptr ? impl_->Watched(command_buffer) : nullptr;
  if (recording == nullptr || !recording->primary || !recording->had_pass) {
    return;
  }
  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->LeaveScene(command_buffer, recording);
  impl_->PrepareStandIn(command_buffer, recording);
}

void VulkanReShadeDepth::Submitting(VkCommandBuffer command_buffer) {
  Recording* recording =
      impl_ != nullptr ? impl_->Find(command_buffer) : nullptr;
  if (recording == nullptr) {
    return;
  }
  Impl& depth = *impl_;
  std::lock_guard<std::mutex> lock(depth.mutex);
  recording->submitted_at = depth.presents;
  depth.stand_in_ready |= recording->stand_in;
  depth.frame_missed |= recording->missed;
  if (recording->best_vertices > depth.frame_best_vertices) {
    depth.frame_best = recording->best;
    depth.frame_best_vertices = recording->best_vertices;
  }
  if (recording->target != nullptr) {
    depth.frame_vertices += recording->vertices;
    depth.shown = recording->target;
    depth.left_to_reshade = false;
  }
}

void VulkanReShadeDepth::Presenting(const VkPresentInfoKHR& info) {
  if (impl_ == nullptr || !impl_->registered) {
    return;
  }
  Impl& depth = *impl_;
  std::lock_guard<std::mutex> lock(depth.mutex);
  bool offered = false;
  for (std::uint32_t index = 0; index < info.swapchainCount; ++index) {
    offered |= VisitReShadeDepthPick(
        Handle(info.pSwapchains[index]),
        [&depth](ReShadeDepthPick* pick) { depth.Offer(pick); });
  }
  if (offered) {
    depth.NextFrame();
  }
  depth.Watch(offered && depth.Usable() &&
              (depth.effects_ran || !depth.stand_in_ready));
  depth.effects_ran = false;
}

}  // namespace graphics
}  // namespace blox7
