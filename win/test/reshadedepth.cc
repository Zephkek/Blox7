#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "blox7/graphics/reshade_addon.h"
#include "blox7/graphics/vulkan_reshade_depth.h"

namespace {

using blox7::graphics::ReShadeDepthPick;
using blox7::graphics::ReShadeDepthView;
using blox7::graphics::VulkanReShadeDepth;

int g_failures = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

template <typename T>
std::uint64_t Id(T handle) {
  return reinterpret_cast<std::uint64_t>(handle);
}

constexpr VkImageLayout kUndefined = VK_IMAGE_LAYOUT_UNDEFINED;
constexpr VkImageLayout kDepthLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
constexpr VkImageLayout kShaderLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

struct Attachment {
  bool depth;
  VkAttachmentLoadOp load;
  VkImageLayout initial;
  VkImageLayout final;
};

struct Object {
  std::vector<std::uint64_t> holds;
  std::vector<Attachment> attachments;
  bool resolves = false;
  VkExtent2D size{};
  VkImageUsageFlags usage = 0;
  VkImageLayout layout = kUndefined;
  bool image = false;
  bool app = false;

  bool Big() const { return image && size.width > 16; }
  bool Depth() const { return (usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0; }
};

struct Count {
  std::uint64_t draws = 0;
  std::uint64_t vertices = 0;
};

struct Buffer {
  std::vector<std::function<void()>> steps;
  std::set<std::uint64_t> uses;
  std::map<std::uint64_t, Count> counts;
  std::uint64_t pass = 0;
  std::vector<std::uint64_t> attached;
};

struct Tracked {
  Count last;
  std::uint64_t used_in = 0;
  bool copied = false;
};

struct Submission {
  std::uint64_t number;
  std::set<std::uint64_t> uses;
};

struct World {
  bool old_list = false;
  bool addon = true;
  bool runtime = true;
  bool effects = true;
  bool waits_for_gpu = true;
  std::uint32_t largest_image = UINT32_MAX;
  bool refuse_memory = false;

  std::uint64_t next = 0x10000;
  std::map<std::uint64_t, Object> objects;
  std::map<std::uint64_t, std::string> contents;
  std::map<VkCommandBuffer, Buffer> buffers;
  std::vector<Submission> pending;
  std::uint64_t submissions = 0;
  bool app_creates = false;
  std::string drawing;

  ReShadeDepthView view;
  ReShadeDepthPick pick{};
  std::map<std::uint64_t, Tracked> tracked;
  std::map<std::uint64_t, Count> counts;
  std::uint64_t frame_index = 0;
  std::uint64_t views = 0;
  std::string backup;
  std::uint64_t bound = 0;
  bool bound_own = true;
  std::string seen;
  VkExtent2D seen_size{};
  int copies = 0;
  int waits = 0;

  int sign_ons = 0;
  int sign_offs = 0;
  int early_destroys = 0;
  int in_use_destroys = 0;
  int bad_destroys = 0;
  int bad_layouts = 0;
  int bad_usages = 0;
  int bad_resolves = 0;

  int Own(bool big_images) const {
    int count = 0;
    for (const auto& [id, object] : objects) count += !object.app && (!big_images || object.Big());
    return count;
  }
};

World* w = nullptr;
const VkDevice kDevice = reinterpret_cast<VkDevice>(0x1000);
const VkSwapchainKHR kSwapchain = reinterpret_cast<VkSwapchainKHR>(0x2000);

void Use(Buffer* buffer, std::uint64_t id) {
  if (id == 0 || !buffer->uses.insert(id).second) return;
  for (std::uint64_t held : w->objects[id].holds) Use(buffer, held);
}

template <typename T>
VkResult Make(Object object, T* out) {
  const std::uint64_t id = w->next += 16;
  object.app = w->app_creates;
  w->objects[id] = object;
  *out = reinterpret_cast<T>(id);
  return VK_SUCCESS;
}

template <typename T>
void DestroyObject(VkDevice, T handle, const VkAllocationCallbacks*) {
  const std::uint64_t id = Id(handle);
  if (id == 0) return;
  w->bad_destroys += w->objects.erase(id) == 0;
  for (const Submission& submission : w->pending) w->early_destroys += submission.uses.count(id) != 0;
  w->in_use_destroys += w->pick.used == id || (!w->bound_own && w->bound == id);
  w->tracked.erase(id);
  w->contents.erase(id);
}

VkResult CreateImage(VkDevice, const VkImageCreateInfo* info, const VkAllocationCallbacks*, VkImage* image) {
  if (!w->app_creates && info->extent.width > w->largest_image) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
  Object object;
  object.size = {info->extent.width, info->extent.height};
  object.image = true;
  object.usage = info->usage;
  const VkResult result = Make(object, image);
  if (object.Depth() && !w->old_list) w->tracked[Id(*image)];
  return result;
}

void ImageMemory(VkDevice, VkImage image, VkMemoryRequirements* requirements) {
  *requirements = {w->objects[Id(image)].Big() ? 4096u : 256u, 256, 2};
}

VkResult AllocateMemory(VkDevice, const VkMemoryAllocateInfo* info, const VkAllocationCallbacks*,
                        VkDeviceMemory* memory) {
  if (w->refuse_memory && info->allocationSize > 256) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
  return Make({}, memory);
}

VkResult BindImageMemory(VkDevice, VkImage image, VkDeviceMemory memory, VkDeviceSize) {
  w->objects[Id(image)].holds.push_back(Id(memory));
  return VK_SUCCESS;
}

VkResult CreateImageView(VkDevice, const VkImageViewCreateInfo* info, const VkAllocationCallbacks*, VkImageView* view) {
  Object object;
  object.holds = {Id(info->image)};
  return Make(object, view);
}

template <typename Info>
Object PassObject(const Info& info) {
  Object object;
  for (std::uint32_t i = 0; i < info.attachmentCount; ++i) {
    const auto& attachment = info.pAttachments[i];
    object.attachments.push_back({attachment.format == VK_FORMAT_D32_SFLOAT, attachment.loadOp,
                                  attachment.initialLayout, attachment.finalLayout});
  }
  return object;
}

VkResult CreateRenderPass(VkDevice, const VkRenderPassCreateInfo* info, const VkAllocationCallbacks*,
                          VkRenderPass* pass) {
  return Make(PassObject(*info), pass);
}

VkResult CreateRenderPass2(VkDevice, const VkRenderPassCreateInfo2* info, const VkAllocationCallbacks*,
                           VkRenderPass* pass) {
  Object object = PassObject(*info);
  object.resolves = info->pSubpasses[0].pNext != nullptr;
  return Make(object, pass);
}

VkResult CreateFramebuffer(VkDevice, const VkFramebufferCreateInfo* info, const VkAllocationCallbacks*,
                           VkFramebuffer* framebuffer) {
  Object object;
  for (std::uint32_t i = 0; i < info->attachmentCount; ++i) object.holds.push_back(Id(info->pAttachments[i]));
  return Make(object, framebuffer);
}

void Move(std::uint64_t image, VkImageLayout from, VkImageLayout to) {
  Object& object = w->objects[image];
  w->bad_layouts += from != kUndefined && from != object.layout;
  if (from == kUndefined) w->contents[image] = "garbage";
  object.layout = to;
}

void Copied(std::uint64_t to, std::uint64_t from) {
  w->contents[to] = std::string(w->contents[from]);
  w->copies += w->objects[to].Big();
}

template <typename Barrier>
void Barriers(VkCommandBuffer command_buffer, std::uint32_t count, const Barrier* barriers) {
  Buffer& buffer = w->buffers[command_buffer];
  for (std::uint32_t i = 0; i < count; ++i) {
    const std::uint64_t image = Id(barriers[i].image);
    const VkImageLayout from = barriers[i].oldLayout;
    const VkImageLayout to = barriers[i].newLayout;
    const VkImageUsageFlags usage = w->objects[image].usage;
    w->bad_usages += (to == kDepthLayout && (usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) == 0) ||
                     (to == kShaderLayout && (usage & VK_IMAGE_USAGE_SAMPLED_BIT) == 0) || buffer.pass != 0;
    Use(&buffer, image);
    buffer.steps.push_back([=] { Move(image, from, to); });
  }
}

void CmdPipelineBarrier(VkCommandBuffer command_buffer, VkPipelineStageFlags, VkPipelineStageFlags, VkDependencyFlags,
                        std::uint32_t, const VkMemoryBarrier*, std::uint32_t, const VkBufferMemoryBarrier*,
                        std::uint32_t count, const VkImageMemoryBarrier* barriers) {
  Barriers(command_buffer, count, barriers);
}

void CmdPipelineBarrier2(VkCommandBuffer command_buffer, const VkDependencyInfo* info) {
  Barriers(command_buffer, info->imageMemoryBarrierCount, info->pImageMemoryBarriers);
}

void CmdCopyImage(VkCommandBuffer command_buffer, VkImage from, VkImageLayout from_layout, VkImage to,
                  VkImageLayout to_layout, std::uint32_t, const VkImageCopy* copy) {
  Buffer& buffer = w->buffers[command_buffer];
  const Object& source = w->objects[Id(from)];
  const Object& target = w->objects[Id(to)];
  w->bad_usages += (source.usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) == 0 ||
                   (target.usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) == 0 || buffer.pass != 0 ||
                   copy->extent.width > source.size.width || copy->extent.width != target.size.width;
  Use(&buffer, Id(from));
  Use(&buffer, Id(to));
  buffer.steps.push_back([=] {
    w->bad_layouts += w->objects[Id(from)].layout != from_layout || w->objects[Id(to)].layout != to_layout;
    Copied(Id(to), Id(from));
  });
}

void CmdClearDepthStencilImage(VkCommandBuffer command_buffer, VkImage image, VkImageLayout layout,
                               const VkClearDepthStencilValue* value, std::uint32_t, const VkImageSubresourceRange*) {
  Buffer& buffer = w->buffers[command_buffer];
  w->bad_usages += (w->objects[Id(image)].usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) == 0 || buffer.pass != 0;
  Use(&buffer, Id(image));
  if (value->depth != 1.0f) buffer.counts[Id(image)];
  buffer.steps.push_back([=] {
    w->bad_layouts += w->objects[Id(image)].layout != layout;
    w->contents[Id(image)] = "cleared";
  });
}

void CmdSetViewport(VkCommandBuffer, std::uint32_t, std::uint32_t, const VkViewport*) {}

void CmdBeginRenderPass(VkCommandBuffer command_buffer, const VkRenderPassBeginInfo* info, VkSubpassContents) {
  Buffer& buffer = w->buffers[command_buffer];
  Use(&buffer, Id(info->renderPass));
  Use(&buffer, Id(info->framebuffer));
  buffer.pass = Id(info->renderPass);
  buffer.attached.clear();
  const Object& pass = w->objects[buffer.pass];
  const std::vector<std::uint64_t>& views = w->objects[Id(info->framebuffer)].holds;
  for (std::size_t i = 0; i < pass.attachments.size() && i < views.size(); ++i) {
    if (!pass.attachments[i].depth) continue;
    const std::uint64_t image = w->objects[views[i]].holds[0];
    const Attachment attachment = pass.attachments[i];
    buffer.attached.push_back(image);
    w->bad_usages += !w->objects[image].Depth();
    buffer.steps.push_back([=] {
      Move(image, attachment.initial, kDepthLayout);
      if (attachment.load == VK_ATTACHMENT_LOAD_OP_CLEAR) w->contents[image] = "cleared";
    });
  }
}

void CmdEndRenderPass(VkCommandBuffer command_buffer) {
  Buffer& buffer = w->buffers[command_buffer];
  const Object& pass = w->objects[buffer.pass];
  if (pass.resolves) {
    const std::uint64_t from = buffer.attached[0];
    const std::uint64_t to = buffer.attached[1];
    const VkExtent2D from_size = w->objects[from].size;
    const VkExtent2D to_size = w->objects[to].size;
    w->bad_resolves += from_size.width != to_size.width || from_size.height != to_size.height;
    buffer.steps.push_back([=] { Copied(to, from); });
  }
  std::size_t index = 0;
  for (const Attachment& attachment : pass.attachments) {
    if (!attachment.depth || index == buffer.attached.size()) continue;
    const std::uint64_t image = buffer.attached[index++];
    const VkImageLayout layout = attachment.final;
    buffer.steps.push_back([=] { w->objects[image].layout = layout; });
  }
  buffer.pass = 0;
  buffer.attached.clear();
}

void CmdDraw(VkCommandBuffer, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t) {}

void CmdDrawIndexed(VkCommandBuffer command_buffer, std::uint32_t indices, std::uint32_t instances, std::uint32_t,
                    std::int32_t, std::uint32_t) {
  Buffer& buffer = w->buffers[command_buffer];
  if (buffer.attached.empty()) return;
  const std::uint64_t image = buffer.attached[0];
  Count& count = buffer.counts[image];
  ++count.draws;
  count.vertices += std::uint64_t{indices} * instances;
  const std::string what = w->drawing;
  buffer.steps.push_back([=] { w->contents[image] = what; });
}

PFN_vkVoidFunction DeviceProcAddr(VkDevice, const char* name) {
  static const std::map<std::string, PFN_vkVoidFunction> functions = {
#define FAKE(name, function) {#name, reinterpret_cast<PFN_vkVoidFunction>(static_cast<PFN_##name>(function))}
      FAKE(vkCreateImage, CreateImage),
      FAKE(vkDestroyImage, DestroyObject<VkImage>),
      FAKE(vkGetImageMemoryRequirements, ImageMemory),
      FAKE(vkAllocateMemory, AllocateMemory),
      FAKE(vkFreeMemory, DestroyObject<VkDeviceMemory>),
      FAKE(vkBindImageMemory, BindImageMemory),
      FAKE(vkCreateImageView, CreateImageView),
      FAKE(vkDestroyImageView, DestroyObject<VkImageView>),
      FAKE(vkCreateRenderPass2, CreateRenderPass2),
      FAKE(vkDestroyRenderPass, DestroyObject<VkRenderPass>),
      FAKE(vkCreateFramebuffer, CreateFramebuffer),
      FAKE(vkDestroyFramebuffer, DestroyObject<VkFramebuffer>),
      FAKE(vkCmdPipelineBarrier, CmdPipelineBarrier),
      FAKE(vkCmdPipelineBarrier2, CmdPipelineBarrier2),
      FAKE(vkCmdCopyImage, CmdCopyImage),
      FAKE(vkCmdClearDepthStencilImage, CmdClearDepthStencilImage),
      FAKE(vkCmdSetViewport, CmdSetViewport),
      FAKE(vkCmdBeginRenderPass, CmdBeginRenderPass),
      FAKE(vkCmdEndRenderPass, CmdEndRenderPass),
      FAKE(vkCmdDraw, CmdDraw),
      FAKE(vkCmdDrawIndexed, CmdDrawIndexed),
#undef FAKE
  };
  const auto found = functions.find(name);
  return found != functions.end() ? found->second : nullptr;
}

template <typename T>
T Hook(const char* name) {
  return reinterpret_cast<T>(VulkanReShadeDepth::DeviceProc(name));
}

void ReShadeCounts() {
  World& r = *w;
  const bool quiet = r.counts.empty() || (r.counts.size() == 1 && r.counts.begin()->second.draws <= 8);
  if (!quiet) {
    ++r.frame_index;
    for (const auto& [image, count] : r.counts) {
      if (r.objects.count(image) != 0) r.tracked[image] = {count, r.frame_index, false};
    }
    for (auto it = r.tracked.begin(); r.old_list && it != r.tracked.end();)
      it = it->second.used_in + 30 < r.frame_index ? r.tracked.erase(it) : std::next(it);
  }
  r.counts.clear();
}

void Rebound() {
  if (w->waits_for_gpu) w->pending.clear();
  ++w->waits;
}

void ReShadeSelects() {
  World& r = *w;
  std::uint64_t selected = 0;
  for (const auto& [image, info] : r.tracked)
    if (info.used_in == r.frame_index && info.last.vertices > 3 &&
        (selected == 0 || info.last.vertices > r.tracked[selected].last.vertices))
      selected = image;
  if (r.tracked.count(r.pick.picked) != 0) selected = r.pick.picked;
  if (selected != r.pick.used) {
    r.backup = "garbage";
    r.pick.view = selected != 0 ? 0x77000000 + ++r.views : 0;
    r.bound_own = true;
    Rebound();
  }
  r.pick.used = selected;
  if (selected == 0 || r.tracked[selected].copied) return;
  const Object& image = r.objects[selected];
  r.backup = r.contents[selected];
  r.tracked[selected].copied = true;
  r.copies += image.Big();
  r.bad_layouts += !image.app && image.layout != kDepthLayout;
  r.pending.push_back({++r.submissions, {selected}});
}

void ReShadePresent() {
  World& r = *w;
  ReShadeCounts();
  r.seen.clear();
  r.seen_size = {};
  if (!r.effects) return;
  ReShadeSelects();
  if (const std::optional<std::uint64_t> view = r.view(r.pick)) {
    if (r.bound_own || r.bound != *view) Rebound();
    r.bound = *view;
    r.bound_own = false;
  }
  if (r.bound_own) {
    r.seen = r.pick.used != 0 ? "own: " + r.backup : "";
    return;
  }
  if (r.bound == 0) return;
  const auto view = r.objects.find(r.bound);
  const std::uint64_t image = view != r.objects.end() ? view->second.holds[0] : 0;
  if (r.objects.count(image) == 0) {
    ++r.bad_destroys;
    return;
  }
  const Object& depth = r.objects[image];
  r.bad_layouts += depth.layout != kShaderLayout;
  r.bad_usages += (depth.usage & VK_IMAGE_USAGE_SAMPLED_BIT) == 0;
  r.seen = r.contents[image];
  r.seen_size = depth.size;
  r.pending.push_back({++r.submissions, {r.bound, image}});
}

struct Surface {
  VkImage image = VK_NULL_HANDLE;
  VkImageView view = VK_NULL_HANDLE;
  VkFramebuffer framebuffer = VK_NULL_HANDLE;
  VkExtent2D size{};
  bool color = true;
};

struct Pass {
  const Surface* surface;
  VkExtent2D region;
  std::uint32_t vertices;
  std::string what;
  enum Kind { kScene, kGoesOn, kReads, kHalfway, kSameViewport } kind = kScene;
  std::function<void(VkCommandBuffer)> act = nullptr;
};

Pass Between(std::function<void(VkCommandBuffer)> act) { return {nullptr, {}, 0, "", Pass::kScene, std::move(act)}; }

Pass Transition(const Surface& surface, VkImageLayout from, VkImageLayout to, bool second = false) {
  const VkImage image = surface.image;
  return Between([=](VkCommandBuffer command_buffer) {
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    if (second) {
      VkImageMemoryBarrier2 barrier{};
      barrier.oldLayout = from;
      barrier.newLayout = to;
      barrier.image = image;
      barrier.subresourceRange = range;
      VkDependencyInfo info{};
      info.imageMemoryBarrierCount = 1;
      info.pImageMemoryBarriers = &barrier;
      Hook<PFN_vkCmdPipelineBarrier2>("vkCmdPipelineBarrier2")(command_buffer, &info);
      return;
    }
    VkImageMemoryBarrier barrier{};
    barrier.oldLayout = from;
    barrier.newLayout = to;
    barrier.image = image;
    barrier.subresourceRange = range;
    Hook<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier")(command_buffer, 0, 0, 0, 0, nullptr, 0, nullptr, 1,
                                                           &barrier);
  });
}

class App {
 public:
  explicit App(VkExtent2D window, VkImageLayout after_scene = kDepthLayout, std::uint32_t api = VK_API_VERSION_1_3)
      : after(after_scene) {
    VkPhysicalDeviceMemoryProperties memory{};
    memory.memoryTypeCount = 2;
    memory.memoryTypes[1].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    depth.RegisterDevice(kDevice, api, memory, DeviceProcAddr);
    Start(window);
  }

  void Start(VkExtent2D window) {
    scene_pass = RenderPass(true, true, VK_ATTACHMENT_LOAD_OP_CLEAR, after);
    load_pass = RenderPass(true, true, VK_ATTACHMENT_LOAD_OP_LOAD, after);
    read_pass = RenderPass(true, true, VK_ATTACHMENT_LOAD_OP_LOAD, after, VK_IMAGE_LAYOUT_GENERAL);
    shadow_pass = RenderPass(false, true, VK_ATTACHMENT_LOAD_OP_CLEAR, kShaderLayout);
    ui_pass = RenderPass(true, false, VK_ATTACHMENT_LOAD_OP_LOAD, after);
    VkFramebufferCreateInfo info{};
    info.renderPass = ui_pass;
    w->app_creates = true;
    Hook<PFN_vkCreateFramebuffer>("vkCreateFramebuffer")(kDevice, &info, nullptr, &ui);
    w->app_creates = false;
    VkCommandBufferAllocateInfo allocate{};
    allocate.commandBufferCount = 4;
    for (std::size_t i = 0; i < 4; ++i) commands[i] = reinterpret_cast<VkCommandBuffer>(0x3000 + 16 * i);
    depth.CommandBuffersAllocated(kDevice, allocate, commands);
    depth.SwapchainCreated(kDevice, window);
  }

  std::unique_ptr<Surface> Depth(VkExtent2D size, bool color = true,
                                 VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT) {
    auto surface = std::make_unique<Surface>();
    surface->size = size;
    surface->color = color;
    VkImageCreateInfo info{};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VK_FORMAT_D32_SFLOAT;
    info.extent = {size.width, size.height, 1};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = samples;
    info.usage =
        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    w->app_creates = true;
    CreateImage(kDevice, &info, nullptr, &surface->image);
    depth.ImageCreated(kDevice, surface->image, info);
    VkImageViewCreateInfo view{};
    view.image = surface->image;
    CreateImageView(kDevice, &view, nullptr, &surface->view);
    depth.ImageViewCreated(kDevice, surface->view, surface->image);
    VkImageView views[2] = {surface->view, surface->view};
    if (color) {
      info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
      VkImage target;
      CreateImage(kDevice, &info, nullptr, &target);
      depth.ImageCreated(kDevice, target, info);
      view.image = target;
      CreateImageView(kDevice, &view, nullptr, &views[0]);
      depth.ImageViewCreated(kDevice, views[0], target);
    }
    VkFramebufferCreateInfo framebuffer{};
    framebuffer.attachmentCount = color ? 2 : 1;
    framebuffer.pAttachments = views;
    Hook<PFN_vkCreateFramebuffer>("vkCreateFramebuffer")(kDevice, &framebuffer, nullptr, &surface->framebuffer);
    w->app_creates = false;
    return surface;
  }

  void Destroy(std::unique_ptr<Surface> surface) {
    w->pending.clear();
    Hook<PFN_vkDestroyFramebuffer>("vkDestroyFramebuffer")(kDevice, surface->framebuffer, nullptr);
    DestroyObject(kDevice, surface->view, nullptr);
    depth.ImageDestroyed(kDevice, surface->image);
    DestroyObject(kDevice, surface->image, nullptr);
    for (const auto& [id, object] : w->objects)
      w->bad_destroys += std::count(object.holds.begin(), object.holds.end(), Id(surface->image)) != 0;
  }

  void Frame(const std::vector<Pass>& passes) {
    ++frame;
    RecordFrame(frame % 3, passes);
    const int ready = ahead ? frame - 1 : frame;
    if (ready > 0) Show(ready % 3);
  }

  void RecordHeld(const std::vector<Pass>& passes) { RecordFrame(3, passes); }
  void ShowHeld() { Show(3); }

  void Present() {
    VkPresentInfoKHR present{};
    present.swapchainCount = 1;
    present.pSwapchains = &kSwapchain;
    depth.Presenting(present);
  }

  void Close() {
    Release();
    w->bound_own = true;
    w->pick = {};
    depth.DestroyDevice(kDevice);
  }

  void Release() {
    w->pending.clear();
    for (VkCommandBuffer command_buffer : commands) depth.CommandBufferFreed(command_buffer);
    depth.ReleaseDevice(kDevice);
    frame = 0;
  }

  std::string Name(const std::string& what) const { return what + " " + std::to_string(frame + 1); }

  VulkanReShadeDepth depth;
  const VkImageLayout after;
  int frame = 0;
  bool ahead = false;
  std::string shown;

 private:
  void RecordFrame(int slot, std::vector<Pass> passes) {
    const VkCommandBuffer command_buffer = commands[slot];
    const std::uint64_t finished = submitted[slot];
    w->pending.erase(std::remove_if(w->pending.begin(), w->pending.end(),
                                    [finished](const Submission& s) { return s.number <= finished; }),
                     w->pending.end());
    w->buffers[command_buffer] = {};
    depth.CommandBufferReset(command_buffer);
    names[slot] = passes.empty() ? std::string() : passes.back().what;
    passes.push_back({nullptr, {}, 600, "ui"});
    for (const Pass& pass : passes) {
      if (pass.act)
        pass.act(command_buffer);
      else
        Record(command_buffer, pass);
    }
    depth.CommandBufferEnding(command_buffer);
  }

  void Show(int slot) {
    const VkCommandBuffer command_buffer = commands[slot];
    shown = names[slot];
    w->copies = 0;
    depth.Submitting(command_buffer);
    Buffer& buffer = w->buffers[command_buffer];
    for (std::uint64_t id : buffer.uses) w->bad_destroys += w->objects.count(id) == 0;
    for (const auto& step : buffer.steps) step();
    for (const auto& [image, count] : buffer.counts) {
      w->counts[image].draws += count.draws;
      w->counts[image].vertices += count.vertices;
    }
    submitted[slot] = ++w->submissions;
    w->pending.push_back({w->submissions, buffer.uses});
    Present();
    if (w->runtime) ReShadePresent();
  }

  VkRenderPass RenderPass(bool color, bool has_depth, VkAttachmentLoadOp load, VkImageLayout layout,
                          VkImageLayout final = kUndefined) {
    VkAttachmentDescription attachments[2]{};
    attachments[0].format = VK_FORMAT_R8G8B8A8_UNORM;
    VkAttachmentDescription& last = attachments[color ? 1 : 0];
    if (has_depth) last.format = VK_FORMAT_D32_SFLOAT;
    last.loadOp = load;
    last.initialLayout = load == VK_ATTACHMENT_LOAD_OP_LOAD ? layout : kUndefined;
    last.finalLayout = final != kUndefined ? final : layout;
    const VkAttachmentReference color_reference{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkAttachmentReference depth_reference{color ? 1u : 0u, kDepthLayout};
    VkSubpassDescription subpass{};
    subpass.colorAttachmentCount = color;
    subpass.pColorAttachments = &color_reference;
    subpass.pDepthStencilAttachment = has_depth ? &depth_reference : nullptr;
    VkRenderPassCreateInfo info{};
    info.attachmentCount = color + has_depth;
    info.pAttachments = attachments;
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    VkRenderPass pass;
    w->app_creates = true;
    CreateRenderPass(kDevice, &info, nullptr, &pass);
    w->app_creates = false;
    depth.RenderPassCreated(kDevice, pass, info);
    return pass;
  }

  static void Viewport(VkCommandBuffer command_buffer, VkExtent2D size) {
    const VkViewport viewport{0, 0, static_cast<float>(size.width), static_cast<float>(size.height), 0, 1};
    Hook<PFN_vkCmdSetViewport>("vkCmdSetViewport")(command_buffer, 0, 1, &viewport);
  }

  void Record(VkCommandBuffer command_buffer, const Pass& pass) {
    const Surface* surface = pass.surface;
    VkRenderPassBeginInfo info{};
    info.renderPass = surface == nullptr            ? ui_pass
                      : !surface->color             ? shadow_pass
                      : pass.kind == Pass::kGoesOn  ? load_pass
                      : pass.kind == Pass::kReads   ? read_pass
                                                    : scene_pass;
    info.framebuffer = surface == nullptr ? ui : surface->framebuffer;
    info.renderArea.extent = surface == nullptr ? VkExtent2D{1, 1} : surface->size;
    w->drawing = pass.what;
    Hook<PFN_vkCmdBeginRenderPass>("vkCmdBeginRenderPass")(command_buffer, &info, VK_SUBPASS_CONTENTS_INLINE);
    if (pass.kind == Pass::kHalfway) {
      Viewport(command_buffer, surface->size);
      Hook<PFN_vkCmdDrawIndexed>("vkCmdDrawIndexed")(command_buffer, 3, 1, 0, 0, 0);
    }
    if (pass.kind != Pass::kSameViewport) Viewport(command_buffer, pass.region);
    for (int i = 0; i < 10; ++i)
      Hook<PFN_vkCmdDrawIndexed>("vkCmdDrawIndexed")(command_buffer, pass.vertices / 10, 1, 0, 0, 0);
    Hook<PFN_vkCmdEndRenderPass>("vkCmdEndRenderPass")(command_buffer);
  }

  VkRenderPass scene_pass;
  VkRenderPass load_pass;
  VkRenderPass read_pass;
  VkRenderPass shadow_pass;
  VkRenderPass ui_pass;
  VkFramebuffer ui;
  VkCommandBuffer commands[4];
  std::uint64_t submitted[4] = {};
  std::string names[4];
};

bool Sees(const std::string& what, VkExtent2D size) {
  return !w->bound_own && w->seen == what && w->seen_size.width == size.width && w->seen_size.height == size.height;
}

bool SeesNothing() { return !w->bound_own && w->bound == 0 && w->copies == 0; }

bool Safe() {
  return w->early_destroys == 0 && w->in_use_destroys == 0 && w->bad_destroys == 0 && w->bad_layouts == 0 &&
         w->bad_usages == 0 && w->bad_resolves == 0;
}

struct Seen {
  int right = 0;
  int cheap = 0;
};

Seen SceneFrames(App* app, int frames, const Surface& scene, VkExtent2D region, const Surface* shadow = nullptr) {
  Seen seen;
  for (int i = 0; i < frames; ++i) {
    std::vector<Pass> passes;
    if (shadow != nullptr) passes.push_back({shadow, shadow->size, 90000, "shadow"});
    passes.push_back({&scene, region, 40000, app->Name("scene")});
    const int waits = w->waits;
    app->Frame(passes);
    seen.right = Sees(app->shown, region) ? seen.right + 1 : 0;
    seen.cheap = w->copies == 1 && w->waits == waits ? seen.cheap + 1 : 0;
  }
  return seen;
}

constexpr VkExtent2D kFull{1920, 1080};
constexpr VkExtent2D kSmall{1358, 764};

void Everyday(bool old_list, bool ahead, VkImageLayout after) {
  World world;
  world.old_list = old_list;
  w = &world;
  const std::string kind = std::string(old_list ? "ReShade 6.3 to 6.6" : "ReShade 6.7 and newer") +
                           (after == kDepthLayout ? "" : ", depth read by the game") +
                           (ahead ? ", recorded ahead: " : ": ");
  App app(kFull, after);
  app.ahead = ahead;
  const int late = ahead ? 2 : 0;
  auto shadow = app.Depth({1042, 1042}, false);
  auto scene = app.Depth(kFull);
  Seen seen = SceneFrames(&app, 10, *scene, kFull, shadow.get());
  Expect(seen.right >= 9 - late, kind + "every frame shows its own depth");
  Expect(seen.cheap >= 6 - late, kind + "it costs one copy a frame, as without Blox7");
  seen = SceneFrames(&app, 10, *scene, kSmall, shadow.get());
  Expect(seen.right >= 7 - late && seen.cheap >= 6 - late,
         kind + "scaled 3D fills the whole depth buffer, still one copy");
  Expect(world.Own(true) == 1 && Safe(), kind + "the old size is gone and nothing was still using it");

  auto msaa = app.Depth(kFull, true, VK_SAMPLE_COUNT_4_BIT);
  Expect(SceneFrames(&app, 10, *msaa, kSmall, shadow.get()).right >= (ahead ? 9 : 10),
         kind + "4x MSAA goes on without a gap");
  seen = SceneFrames(&app, 10, *msaa, kFull, shadow.get());
  Expect(seen.right >= 7 - late && seen.cheap >= 6 - late, kind + "4x MSAA at full size costs one resolve a frame");

  auto preview = app.Depth({300, 300});
  bool stale = false;
  for (int i = 0; i < 60; ++i) {
    app.Frame({{preview.get(), preview->size, 5000, "preview"}});
    stale |= i >= 10 && !SeesNothing();
  }
  Expect(!stale, kind + "a menu with a 3D preview shows no depth and copies nothing");
  Expect(world.Own(true) == 0 && Safe(), kind + "a menu keeps no memory for it");
  Expect(SceneFrames(&app, 3, *msaa, kFull, shadow.get()).right >= (ahead ? 2 : 3),
         kind + "the game's depth is back after the menu");
  for (int i = 0; i < 60; ++i) app.Frame({});
  Expect(SeesNothing(), kind + "a menu without any 3D shows no depth");

  auto resized = app.Depth({1600, 900});
  app.depth.SwapchainCreated(kDevice, {1600, 900});
  app.Destroy(std::move(msaa));
  app.Destroy(std::move(scene));
  Expect(SceneFrames(&app, 12, *resized, {1600, 900}, shadow.get()).right >= (ahead ? 11 : 12),
         kind + "a resized window gets new depth at once");
  Expect(world.Own(true) == 1 && Safe(), kind + "resizing destroys nothing that ReShade still uses");

  app.Close();
  Expect(world.Own(false) == 0 && Safe(), kind + "nothing is left when the device goes");
  Expect(world.sign_ons == 1 && world.sign_offs == 1, kind + "Blox7 signs off from ReShade with the device");
}

void NoWaiting(bool ahead) {
  World world;
  w = &world;
  world.waits_for_gpu = false;
  App app(kFull);
  app.ahead = ahead;
  auto scene = app.Depth(kFull);
  bool right = true;
  for (int i = 0; i < 6; ++i) right &= SceneFrames(&app, 12, *scene, i % 2 == 0 ? kFull : kSmall).right >= 7;
  Expect(right && world.Own(true) == 1 && Safe(),
         std::string(ahead ? "recorded ahead: " : "") + "old ones go only when the graphics card is done with them");
}

void EffectsOff() {
  World world;
  w = &world;
  world.effects = false;
  App app(kFull);
  auto scene = app.Depth(kFull);
  SceneFrames(&app, 4, *scene, kFull);
  bool idle = true;
  for (int i = 0; i < 6; ++i) {
    SceneFrames(&app, 1, *scene, kFull);
    idle &= world.copies == 0;
  }
  Expect(idle, "effects that are still loading cost nothing");
  world.effects = true;
  Expect(SceneFrames(&app, 6, *scene, kFull).right >= 5, "their second frame has the depth");
  world.effects = false;
  SceneFrames(&app, 2, *scene, kFull);
  for (int i = 0; i < 40; ++i) {
    SceneFrames(&app, 1, *scene, kFull);
    idle &= world.copies == 0;
  }
  Expect(idle && Safe(), "effects that are switched off cost nothing");
  auto small = app.Depth({1280, 720});
  app.depth.SwapchainCreated(kDevice, {1280, 720});
  app.Destroy(std::move(scene));
  SceneFrames(&app, 20, *small, {1280, 720});
  world.effects = true;
  Expect(SceneFrames(&app, 6, *small, {1280, 720}).right >= 5 && Safe(),
         "switched on again after a resize they have the depth");
  SceneFrames(&app, 6, *small, {1280, 720});
  Expect(world.Own(true) == 1 && Safe(), "and the old one is gone");

  app.Frame({{small.get(), small->size, 40000, "scene"},
             Between([&](VkCommandBuffer) {
               app.Present();
               app.Present();
             }),
             Transition(*small, kDepthLayout, kShaderLayout),
             Between([&](VkCommandBuffer) { world.view(world.pick); })});
  Expect(Safe(), "effects switched off and on in the middle of a frame leave that frame alone");
  Expect(SceneFrames(&app, 3, *small, {1280, 720}).right >= 2, "the next one is right again");
}

void AfterTheScene(VkImageLayout after) {
  const std::string kind = after == kDepthLayout ? "" : "depth read by the game: ";
  World world;
  w = &world;
  App app(kFull, after);
  auto scene = app.Depth(kFull);
  SceneFrames(&app, 6, *scene, kFull);
  const auto shows = [&](const char* what, const std::function<std::vector<Pass>(const std::string&)>& passes,
                         const std::string& message) {
    int right = 0;
    for (int i = 0; i < 4; ++i) {
      const std::string name = app.Name(what);
      app.Frame(passes(name));
      right += Sees(name, kFull) && world.copies == 1;
    }
    Expect(right == 4 && Safe(), kind + message);
  };
  const Surface* const s = scene.get();
  shows("both halves",
        [&](const std::string& name) {
          return std::vector<Pass>{{s, kFull, 40000, "first half"}, {s, kFull, 300, name, Pass::kGoesOn}};
        },
        "a scene drawn in two passes shows both, for one copy");
  shows("scene",
        [&](const std::string& name) {
          return std::vector<Pass>{{s, kFull, 40000, name},
                                   Transition(*s, after, VK_IMAGE_LAYOUT_GENERAL),
                                   Transition(*s, VK_IMAGE_LAYOUT_GENERAL, kDepthLayout, true)};
        },
        "the game may change the layout after the scene");
  shows("scene",
        [&](const std::string& name) {
          return std::vector<Pass>{{s, kFull, 40000, name}, {s, kFull, 0, name, Pass::kReads}};
        },
        "a later pass may leave it in another layout");
  shows("scene",
        [&](const std::string& name) {
          return std::vector<Pass>{{s, kFull, 40000, name}, {s, kFull, 5000, "preview"}};
        },
        "a preview drawn over the scene's depth comes too late");
  shows("scene",
        [&](const std::string& name) {
          return std::vector<Pass>{
              {s, kFull, 40000, name}, {s, kFull, 5000, "preview"}, {s, kFull, 300, "more preview", Pass::kGoesOn}};
        },
        "also when it takes two passes");
  shows("scene",
        [&](const std::string& name) {
          return std::vector<Pass>{{s, kFull, 40000, name}, Transition(*s, kUndefined, kDepthLayout)};
        },
        "depth that is thrown away was copied before");
  shows("scene",
        [&](const std::string& name) {
          return std::vector<Pass>{{s, kFull, 40000, name}, Transition(*s, kUndefined, kDepthLayout, true)};
        },
        "the same with the newer barrier");
  app.Close();
  Expect(world.Own(false) == 0 && Safe(), kind + "nothing is left when the device goes");
}

void ScaledStart() {
  World world;
  w = &world;
  App app(kFull);
  auto scene = app.Depth(kFull);
  for (int i = 0; i < 4; ++i) app.Frame({});
  Expect(SceneFrames(&app, 6, *scene, kSmall).right == 6, "scaled 3D is right from its first frame");
  app.depth.SwapchainCreated(kDevice, {1920, 1080});
  auto preview = app.Depth({960, 540});
  const std::string last = app.shown;
  bool kept = true;
  for (int i = 0; i < 2; ++i) {
    app.Frame({{preview.get(), preview->size, 5000, "preview"}});
    kept &= Sees(last, kSmall);
  }
  Expect(kept && SceneFrames(&app, 1, *scene, kSmall).right == 1 && Safe(),
         "a short preview does not change the size");
  int right = 0;
  for (int i = 0; i < 6; ++i) {
    const std::string name = app.Name("scene");
    app.Frame({{scene.get(), {1200, 675}, 40000, name, Pass::kHalfway}});
    right += Sees(name, {1200, 675});
  }
  Expect(right >= 3 && Safe(), "a pass that starts at full size and goes on scaled counts as scaled");
}

void ScaledMsaa() {
  World world;
  w = &world;
  App app(kFull);
  auto msaa = app.Depth(kFull, true, VK_SAMPLE_COUNT_4_BIT);
  for (int i = 0; i < 4; ++i) app.Frame({});
  Expect(SceneFrames(&app, 6, *msaa, kSmall).right == 6, "scaled 3D with 4x MSAA is right from its first frame");
  Expect(world.Own(true) == 2 && Safe(), "it is resolved at full size and then cut out");
  auto plain = app.Depth(kFull);
  app.Destroy(std::move(msaa));
  Expect(SceneFrames(&app, 8, *plain, kSmall).right == 8, "scaled 3D goes on without MSAA");
  Expect(world.Own(true) == 1 && Safe(), "the full size image went with MSAA");
  auto again = app.Depth(kFull, true, VK_SAMPLE_COUNT_4_BIT);
  app.Destroy(std::move(plain));
  Expect(SceneFrames(&app, 6, *again, kSmall).right == 6 && SceneFrames(&app, 12, *again, kFull).right >= 8,
         "scaling switched off with MSAA on");
  Expect(world.Own(true) == 1 && Safe(), "at full size nothing is cut out");
  auto after = app.Depth(kFull);
  app.Destroy(std::move(again));
  const Seen seen = SceneFrames(&app, 12, *after, kFull);
  Expect(seen.right == 12 && seen.cheap >= 10, "MSAA switched off at full size goes on without a gap");
  Expect(world.Own(true) == 1 && Safe(), "and leaves nothing behind");
  app.Close();
  Expect(world.Own(false) == 0 && Safe(), "nothing of MSAA is left when the device goes");
}

void Picks() {
  World world;
  w = &world;
  App app({1056, 1056});
  auto shadow = app.Depth({1056, 1056}, false);
  auto scene = app.Depth({1056, 1056});
  Expect(SceneFrames(&app, 8, *scene, {1056, 1056}, shadow.get()).right >= 6,
         "a square window shows the scene, not the shadow map of the same size");

  auto cover = app.Depth({1056, 1056});
  int seen = 0;
  for (int i = 0; i < 8; ++i) {
    const std::string what = app.Name("scene");
    const Pass front{cover.get(), cover->size, 5000, "preview"};
    app.Frame({front, {scene.get(), scene->size, 40000, what}, front});
    seen += Sees(what, scene->size) && world.copies == 1;
  }
  Expect(seen == 8, "a 3D preview as big as the window does not replace the scene");
  seen = 0;
  for (int i = 0; i < 4; ++i) {
    const std::string what = app.Name("scene");
    app.Frame({{cover.get(), cover->size, 5000, "preview"},
               {scene.get(), scene->size, 40000, what, Pass::kSameViewport}});
    seen += Sees(what, scene->size);
  }
  Expect(seen == 4, "also when both use the same viewport");

  world.pick.picked = Id(shadow->image);
  SceneFrames(&app, 4, *scene, scene->size, shadow.get());
  Expect(world.bound_own && world.seen == "own: shadow", "another depth buffer picked by hand stays picked");
  Expect(world.copies == 1, "and costs only ReShade's own copy");
  world.pick.picked = 0;
  Expect(SceneFrames(&app, 4, *scene, scene->size, shadow.get()).right >= 2, "unpicking it brings the scene back");
  world.pick.picked = Id(shadow->image);
  world.pick.used = 0;
  app.Destroy(std::move(shadow));
  Expect(SceneFrames(&app, 4, *scene, scene->size).right >= 2, "a hand pick that is gone does not stay");
  Expect(Safe(), "nothing was destroyed too early");

  app.RecordHeld({{scene.get(), scene->size, 40000, "held back"}});
  SceneFrames(&app, 12, *scene, {528, 528});
  app.ShowHeld();
  Expect(Sees("held back", scene->size) && Safe(), "a frame that was held back still finds its depth buffer");

  app.Release();
  app.Start(kFull);
  auto again = app.Depth(kFull);
  Expect(SceneFrames(&app, 12, *again, kFull).right >= 8 && Safe(),
         "a device that is used again works like a new one");
}

bool OnItsOwn(const Surface& scene) {
  return w->bound_own && w->pick.picked == 0 && w->pick.used == Id(scene.image) && w->Own(true) == 0;
}

void LeftAlone() {
  {
    World world;
    w = &world;
    App app(kFull, kDepthLayout, VK_API_VERSION_1_1);
    auto msaa = app.Depth(kFull, true, VK_SAMPLE_COUNT_4_BIT);
    SceneFrames(&app, 20, *msaa, kFull);
    Expect(OnItsOwn(*msaa) && Safe(), "MSAA on a Vulkan 1.1 driver: ReShade picks on its own");
    auto plain = app.Depth(kFull);
    Expect(SceneFrames(&app, 6, *plain, kFull).right >= 5, "and gets the depth again without MSAA");
  }
  for (const std::uint32_t largest : {0u, 16u}) {
    World world;
    w = &world;
    world.largest_image = largest;
    App app(kFull);
    auto scene = app.Depth(kFull);
    SceneFrames(&app, 12, *scene, kFull);
    Expect(OnItsOwn(*scene) && Safe(), std::string("no memory for ") + (largest == 0 ? "any" : "another") +
                                           " depth buffer: ReShade picks on its own");
  }
  {
    World world;
    w = &world;
    App app(kFull);
    auto scene = app.Depth(kFull);
    SceneFrames(&app, 6, *scene, kFull);
    world.largest_image = 16;
    app.depth.SwapchainCreated(kDevice, {1600, 900});
    auto resized = app.Depth({1600, 900});
    SceneFrames(&app, 20, *resized, {1600, 900});
    Expect(OnItsOwn(*resized) && Safe(), "memory running out later: ReShade picks on its own and ours is gone");
  }
  for (const bool memory : {false, true}) {
    World world;
    w = &world;
    App app(kFull);
    auto scene = app.Depth(kFull);
    SceneFrames(&app, 6, *scene, kSmall);
    if (memory)
      world.refuse_memory = true;
    else
      world.largest_image = 16;
    auto msaa = app.Depth(kFull, true, VK_SAMPLE_COUNT_4_BIT);
    SceneFrames(&app, 20, *msaa, kSmall);
    Expect(OnItsOwn(*msaa) && Safe(),
           std::string("no ") + (memory ? "memory" : "image") + " to resolve scaled MSAA: ReShade picks on its own");
  }
  {
    World world;
    w = &world;
    App app(kFull);
    auto scene = app.Depth(kFull);
    world.pick = {0x1234, 0x5678, 0};
    app.Present();
    app.Present();
    Expect(world.pick.used == 0x1234 && world.pick.picked == 0x5678 && !world.view(world.pick),
           "an unknown layout is never written to");
    world.pick = {};
    SceneFrames(&app, 10, *scene, kFull);
    Expect(world.Own(false) == 0 && world.bound_own, "and nothing is recorded for it");
  }
  for (const bool addon : {true, false}) {
    World world;
    w = &world;
    world.addon = addon;
    world.runtime = !addon;
    world.effects = addon;
    App app(kFull);
    auto scene = app.Depth(kFull);
    SceneFrames(&app, 10, *scene, kFull);
    Expect(world.Own(false) == 0 && world.pick.picked == 0,
           addon ? "no depth add-on in ReShade: nothing is recorded" : "switched off in ReShade: nothing is recorded");
    app.depth.DestroyDevice(kDevice);
    Expect(world.sign_offs == world.sign_ons, "only what signed on signs off");
  }
}

}  // namespace

namespace blox7 {
namespace graphics {

bool RegisterReShadeAddon(ReShadeDepthView view) {
  if (!w->addon) return false;
  ++w->sign_ons;
  w->view = std::move(view);
  return true;
}
void UnregisterReShadeAddon() { ++w->sign_offs; }

bool VisitReShadeDepthPick(std::uint64_t swapchain, const std::function<void(ReShadeDepthPick*)>& visit) {
  if (!w->runtime || swapchain != Id(kSwapchain)) return false;
  visit(&w->pick);
  return true;
}

bool ReShadeReadsDepth(std::uint64_t view) { return !w->bound_own && w->bound == view; }

}  // namespace graphics
}  // namespace blox7

int main() {
  for (const bool old_list : {false, true})
    for (const bool ahead : {false, true})
      for (const VkImageLayout after : {kDepthLayout, kShaderLayout}) Everyday(old_list, ahead, after);
  NoWaiting(false);
  NoWaiting(true);
  EffectsOff();
  AfterTheScene(kDepthLayout);
  AfterTheScene(kShaderLayout);
  ScaledStart();
  ScaledMsaa();
  Picks();
  LeftAlone();
  std::printf("%s\n", g_failures == 0 ? "reshade depth: all good" : "reshade depth: FAILED");
  return g_failures == 0 ? 0 : 1;
}
