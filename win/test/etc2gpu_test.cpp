#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#include <io.h>
#include <process.h>
#include <windows.h>
#else
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "blox7/graphics/etc2_bc_encoder.h"
#include "blox7/graphics/etc2_decoder.h"
#include "blox7/graphics/vulkan_etc2_emulation.h"
#include "blox7/graphics/vulkan_etc2_gpu_decoder.h"
#include "gen/etc2_bc_encode_shader.h"

namespace {

using blox7::graphics::AddEtc2Time;
using blox7::graphics::BcBlockBytes;
using blox7::graphics::CompressedBlock;
using blox7::graphics::CompressedBlockExtent;
using blox7::graphics::DecodeEtcImage;
using blox7::graphics::EncodeEtcImageToBc;
using blox7::graphics::DecodeEtcJobs;
using blox7::graphics::Etc2AutomaticStoresBc;
using blox7::graphics::Etc2EmulatedFormat;
using blox7::graphics::Etc2GpuCopy;
using blox7::graphics::Etc2GpuDecodable;
using blox7::graphics::Etc2GpuDecoder;
using blox7::graphics::Etc2GpuEncoder;
using blox7::graphics::Etc2GpuUpload;
using blox7::graphics::Etc2Storage;
using blox7::graphics::Etc2StorageMode;
using blox7::graphics::EtcBlockBytes;
using blox7::graphics::EtcDecodedTexelBytes;
using blox7::graphics::EtcDecodeJob;
using blox7::graphics::EtcFormat;
using blox7::graphics::EtcToBcEncoder;
using blox7::graphics::kEtc2StagingBlockBytes;
using blox7::graphics::LargestDeviceLocalHeap;
using blox7::graphics::LookupEmulatedEtc2Format;
using blox7::graphics::PadCompressedCopyRows;
using blox7::graphics::RefusedMemoryLine;
using blox7::graphics::VulkanEtc2Emulation;
using blox7::graphics::WindowsIsFull;

#define INSTANCE_FUNCTIONS(X)               \
  X(EnumeratePhysicalDevices)               \
  X(GetPhysicalDeviceProperties)            \
  X(GetPhysicalDeviceFeatures)              \
  X(GetPhysicalDeviceFormatProperties)      \
  X(GetPhysicalDeviceQueueFamilyProperties) \
  X(GetPhysicalDeviceMemoryProperties)      \
  X(CreateDevice)                           \
  X(GetDeviceProcAddr)                      \
  X(DestroyInstance)

#define DEVICE_FUNCTIONS(X)      \
  X(DestroyDevice)               \
  X(GetDeviceQueue)              \
  X(DeviceWaitIdle)              \
  X(QueueWaitIdle)               \
  X(QueueSubmit)                 \
  X(CreateBuffer)                \
  X(DestroyBuffer)               \
  X(GetBufferMemoryRequirements) \
  X(GetImageMemoryRequirements)  \
  X(AllocateMemory)              \
  X(FreeMemory)                  \
  X(BindBufferMemory)            \
  X(BindImageMemory)             \
  X(MapMemory)                   \
  X(CreateCommandPool)           \
  X(DestroyCommandPool)          \
  X(ResetCommandPool)            \
  X(AllocateCommandBuffers)      \
  X(BeginCommandBuffer)          \
  X(EndCommandBuffer)            \
  X(CmdPipelineBarrier)          \
  X(CmdFillBuffer)               \
  X(CmdCopyBuffer)               \
  X(CreateImage)                 \
  X(DestroyImage)                \
  X(CmdCopyBufferToImage)        \
  X(CmdBlitImage)                \
  X(CmdCopyImageToBuffer)

struct Vk {
#define MEMBER(name) PFN_vk##name name = nullptr;
  INSTANCE_FUNCTIONS(MEMBER)
  DEVICE_FUNCTIONS(MEMBER)
#undef MEMBER
} vk;

PFN_vkGetInstanceProcAddr gipa = nullptr;
VkInstance instance = VK_NULL_HANDLE;
VkPhysicalDevice physical = VK_NULL_HANDLE;
VkDevice device = VK_NULL_HANDLE;
VkPhysicalDeviceProperties properties{};
VkPhysicalDeviceMemoryProperties memory_properties{};
std::vector<VkQueueFamilyProperties> families;

struct Queue {
  const char* name = "";
  std::uint32_t family = 0;
  bool compute = false;
  VkQueue queue = VK_NULL_HANDLE;
  VkCommandPool pool = VK_NULL_HANDLE;
  VkCommandBuffer command = VK_NULL_HANDLE;
};

std::vector<Queue> queues;
int failures = 0;
bool has_copy2 = false;
bool has_bc = false;

const EtcFormat kFormats[] = {
    EtcFormat::kEtc2Rgb8,  EtcFormat::kEtc2Rgb8A1,   EtcFormat::kEtc2Rgba8,
    EtcFormat::kEacR11,    EtcFormat::kEacR11Signed, EtcFormat::kEacRg11,
    EtcFormat::kEacRg11Signed};

const char* Name(EtcFormat format) {
  switch (format) {
    case EtcFormat::kEtc2Rgb8:
      return "ETC2_RGB8";
    case EtcFormat::kEtc2Rgb8A1:
      return "ETC2_RGB8A1";
    case EtcFormat::kEtc2Rgba8:
      return "ETC2_RGBA8";
    case EtcFormat::kEacR11:
      return "EAC_R11";
    case EtcFormat::kEacR11Signed:
      return "EAC_R11_SNORM";
    case EtcFormat::kEacRg11:
      return "EAC_RG11";
    case EtcFormat::kEacRg11Signed:
      return "EAC_RG11_SNORM";
    case EtcFormat::kEtc2Rgb8Bgra:
    case EtcFormat::kEtc2Rgb8A1Bgra:
    case EtcFormat::kEtc2Rgba8Bgra:
      break;
  }
  return "?";
}

bool IsColor(EtcFormat format) {
  return format == EtcFormat::kEtc2Rgb8 || format == EtcFormat::kEtc2Rgb8A1 ||
         format == EtcFormat::kEtc2Rgba8;
}

std::uint64_t g_state = 0x9e3779b97f4a7c15ull;

std::uint64_t Next() {
  g_state ^= g_state >> 12;
  g_state ^= g_state << 25;
  g_state ^= g_state >> 27;
  return g_state * 2685821657736338717ull;
}

std::uint32_t Below(std::uint32_t limit) {
  return static_cast<std::uint32_t>(Next() % limit);
}

void FillRandom(std::uint8_t* data, std::size_t size) {
  for (std::size_t offset = 0; offset < size; offset += 8) {
    const std::uint64_t value = Next();
    std::memcpy(data + offset, &value, std::min<std::size_t>(8, size - offset));
  }
}

double Seconds(std::chrono::steady_clock::time_point start) {
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - start)
      .count();
}

void Result(bool ok, const std::string& what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  std::fflush(stdout);
  if (!ok) {
    ++failures;
  }
}

std::uint32_t MemoryType(std::uint32_t bits, VkMemoryPropertyFlags wanted,
                         VkMemoryPropertyFlags unwanted = 0) {
  for (std::uint32_t index = 0; index < memory_properties.memoryTypeCount;
       ++index) {
    const VkMemoryPropertyFlags flags =
        memory_properties.memoryTypes[index].propertyFlags;
    if ((bits & (1U << index)) != 0 && (flags & wanted) == wanted &&
        (flags & unwanted) == 0) {
      return index;
    }
  }
  return UINT32_MAX;
}

struct Buffer {
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  std::uint8_t* data = nullptr;
  VkDeviceSize size = 0;
};

Buffer MakeBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
                  VulkanEtc2Emulation* tracker = nullptr,
                  bool device_local = false) {
  Buffer result;
  result.size = size;
  VkBufferCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
  info.size = size;
  info.usage = usage;
  info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  if (vk.CreateBuffer(device, &info, nullptr, &result.buffer) != VK_SUCCESS) {
    std::printf("vkCreateBuffer failed\n");
    std::exit(1);
  }
  VkMemoryRequirements requirements{};
  vk.GetBufferMemoryRequirements(device, result.buffer, &requirements);
  std::uint32_t type = UINT32_MAX;
  if (device_local) {
    type = MemoryType(requirements.memoryTypeBits,
                      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    if (type == UINT32_MAX) {
      type = MemoryType(requirements.memoryTypeBits,
                        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    }
  } else {
    type = MemoryType(requirements.memoryTypeBits,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                          VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                          VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if (type == UINT32_MAX) {
      type = MemoryType(requirements.memoryTypeBits,
                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    }
  }
  VkMemoryAllocateInfo allocate{};
  allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  allocate.allocationSize = requirements.size;
  allocate.memoryTypeIndex = type;
  void* mapped = nullptr;
  bool bound = vk.AllocateMemory(device, &allocate, nullptr, &result.memory) ==
                   VK_SUCCESS &&
               (tracker != nullptr
                    ? tracker->BindBufferMemory(device, result.buffer,
                                                result.memory, 0)
                    : vk.BindBufferMemory(device, result.buffer, result.memory,
                                          0)) == VK_SUCCESS;
  if (bound && !device_local) {
    bound = (tracker != nullptr
                 ? tracker->MapMemory(device, result.memory, 0, VK_WHOLE_SIZE,
                                      0, &mapped)
                 : vk.MapMemory(device, result.memory, 0, VK_WHOLE_SIZE, 0,
                                &mapped)) == VK_SUCCESS;
  }
  if (!bound) {
    std::printf("buffer of %llu bytes failed\n",
                static_cast<unsigned long long>(size));
    std::exit(1);
  }
  result.data = static_cast<std::uint8_t*>(mapped);
  return result;
}

void FreeBuffer(Buffer* buffer, VulkanEtc2Emulation* tracker = nullptr) {
  if (tracker != nullptr) {
    tracker->DestroyBuffer(device, buffer->buffer, nullptr);
    tracker->FreeMemory(device, buffer->memory, nullptr);
  } else {
    vk.DestroyBuffer(device, buffer->buffer, nullptr);
    vk.FreeMemory(device, buffer->memory, nullptr);
  }
  *buffer = Buffer{};
}

void Begin(Queue& queue, VkCommandBufferUsageFlags flags =
                             VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT) {
  vk.ResetCommandPool(device, queue.pool, 0);
  VkCommandBufferBeginInfo info{};
  info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  info.flags = flags;
  vk.BeginCommandBuffer(queue.command, &info);
}

void MemoryBarrier(VkCommandBuffer command, VkPipelineStageFlags source_stage,
                   VkAccessFlags source_access,
                   VkPipelineStageFlags target_stage,
                   VkAccessFlags target_access) {
  VkMemoryBarrier barrier{};
  barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
  barrier.srcAccessMask = source_access;
  barrier.dstAccessMask = target_access;
  vk.CmdPipelineBarrier(command, source_stage, target_stage, 0, 1, &barrier, 0,
                        nullptr, 0, nullptr);
}

void HostBarrier(VkCommandBuffer command) {
  MemoryBarrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                VK_ACCESS_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                VK_ACCESS_HOST_READ_BIT);
}

bool SubmitAndWait(Queue& queue) {
  VkSubmitInfo submit{};
  submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  submit.commandBufferCount = 1;
  submit.pCommandBuffers = &queue.command;
  return vk.QueueSubmit(queue.queue, 1, &submit, VK_NULL_HANDLE) ==
             VK_SUCCESS &&
         vk.QueueWaitIdle(queue.queue) == VK_SUCCESS;
}

void FillDevice(Queue& queue, const std::vector<Buffer>& buffers) {
  Begin(queue);
  for (const Buffer& buffer : buffers) {
    vk.CmdFillBuffer(queue.command, buffer.buffer, 0, VK_WHOLE_SIZE,
                     0xcdcdcdcdu);
  }
  vk.EndCommandBuffer(queue.command);
  SubmitAndWait(queue);
}

void ReadBack(Queue& queue, const std::vector<Buffer>& from,
              const std::vector<Buffer>& to) {
  Begin(queue);
  MemoryBarrier(queue.command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                VK_ACCESS_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_ACCESS_TRANSFER_READ_BIT);
  for (std::size_t index = 0; index < from.size(); ++index) {
    const VkBufferCopy region{0, 0, from[index].size};
    vk.CmdCopyBuffer(queue.command, from[index].buffer, to[index].buffer, 1,
                     &region);
  }
  HostBarrier(queue.command);
  vk.EndCommandBuffer(queue.command);
  SubmitAndWait(queue);
}

const char* RgbMode(const std::uint8_t* b, bool punchthrough) {
  static const int kDelta[8] = {0, 1, 2, 3, -4, -3, -2, -1};
  if (!punchthrough && (b[3] & 2) == 0) {
    return "individual";
  }
  if ((b[0] >> 3) + kDelta[b[0] & 7] < 0 ||
      (b[0] >> 3) + kDelta[b[0] & 7] > 31) {
    return "T";
  }
  if ((b[1] >> 3) + kDelta[b[1] & 7] < 0 ||
      (b[1] >> 3) + kDelta[b[1] & 7] > 31) {
    return "H";
  }
  if ((b[2] >> 3) + kDelta[b[2] & 7] < 0 ||
      (b[2] >> 3) + kDelta[b[2] & 7] > 31) {
    return "planar";
  }
  return "differential";
}

struct Spec {
  EtcFormat format = EtcFormat::kEtc2Rgb8;
  std::uint32_t width = 4;
  std::uint32_t height = 4;
  std::uint32_t layers = 1;
  std::uint32_t row_pad = 0;
  std::uint32_t layer_pad = 0;
  VkDeviceSize source_gap = 0;
  VkDeviceSize target_gap = 0;
  std::size_t source_buffer = 0;
  std::size_t target_buffer = 0;
  bool bc = false;
};

std::size_t StoredLayerBytes(const Spec& spec) {
  return spec.bc ? static_cast<std::size_t>((spec.width + 3) / 4) *
                       ((spec.height + 3) / 4) * BcBlockBytes(spec.format)
                 : static_cast<std::size_t>(spec.width) * spec.height *
                       EtcDecodedTexelBytes(spec.format);
}

using Filler = void (*)(EtcFormat format, std::uint8_t* blocks,
                        std::size_t count);

struct Outcome {
  std::uint64_t blocks = 0;
  std::uint64_t mismatches = 0;
  std::uint64_t stray = 0;
  double seconds = 0;
  std::uint64_t modes[5] = {0, 0, 0, 0, 0};
};

struct Options {
  bool expect = true;
  Filler fill = nullptr;
  Outcome* out = nullptr;
  bool quiet = false;
  bool host_targets = false;
};

void ShowMismatch(const Spec& spec, std::uint32_t layer, std::size_t byte,
                  const std::uint8_t* packed, const std::uint8_t* gpu,
                  const std::uint8_t* cpu) {
  const std::size_t texel_bytes =
      spec.bc ? BcBlockBytes(spec.format) : EtcDecodedTexelBytes(spec.format);
  const std::size_t texel = byte / texel_bytes;
  const std::uint32_t row = spec.bc ? (spec.width + 3) / 4 : spec.width;
  const std::uint32_t x =
      static_cast<std::uint32_t>(texel % row) * (spec.bc ? 4 : 1);
  const std::uint32_t y =
      static_cast<std::uint32_t>(texel / row) * (spec.bc ? 4 : 1);
  const std::size_t block_bytes = EtcBlockBytes(spec.format);
  const std::size_t block = (y / 4) * ((spec.width + 3) / 4) + (x / 4);
  std::printf("    %s %ux%u layer %u texel (%u,%u) block", Name(spec.format),
              spec.width, spec.height, layer, x, y);
  for (std::size_t k = 0; k < block_bytes; ++k) {
    std::printf(" %02x", packed[block * block_bytes + k]);
  }
  std::printf("\n      gpu");
  for (std::size_t k = 0; k < texel_bytes; ++k) {
    std::printf(" %02x", gpu[texel * texel_bytes + k]);
  }
  std::printf(" cpu");
  for (std::size_t k = 0; k < texel_bytes; ++k) {
    std::printf(" %02x", cpu[texel * texel_bytes + k]);
  }
  std::printf("\n");
}

bool Run(const std::string& name, Etc2GpuDecoder& decoder, Queue& queue,
         const std::vector<Spec>& specs, const Options& options = Options()) {
  std::size_t source_count = 0;
  std::size_t target_count = 0;
  for (const Spec& spec : specs) {
    source_count = std::max(source_count, spec.source_buffer + 1);
    target_count = std::max(target_count, spec.target_buffer + 1);
  }
  std::vector<VkDeviceSize> source_end(source_count, 0);
  std::vector<VkDeviceSize> target_end(target_count, 0);
  std::vector<Etc2GpuUpload> uploads(specs.size());
  Outcome outcome;
  for (std::size_t index = 0; index < specs.size(); ++index) {
    const Spec& spec = specs[index];
    Etc2GpuUpload& upload = uploads[index];
    const VkDeviceSize block_bytes = EtcBlockBytes(spec.format);
    const VkDeviceSize blocks_wide = (spec.width + 3) / 4;
    const VkDeviceSize block_rows = (spec.height + 3) / 4;
    upload.format = spec.format;
    upload.width = spec.width;
    upload.height = spec.height;
    upload.layers = spec.layers;
    upload.source_row_stride = (blocks_wide + spec.row_pad) * block_bytes;
    upload.source_layer_stride =
        (block_rows + spec.layer_pad) * upload.source_row_stride;
    upload.source_offset = source_end[spec.source_buffer] + spec.source_gap;
    source_end[spec.source_buffer] =
        upload.source_offset + (spec.layers - 1) * upload.source_layer_stride +
        (block_rows - 1) * upload.source_row_stride + blocks_wide * block_bytes;
    upload.bc = spec.bc;
    upload.target_offset = target_end[spec.target_buffer] + spec.target_gap;
    target_end[spec.target_buffer] =
        upload.target_offset + StoredLayerBytes(spec) * spec.layers;
    outcome.blocks += blocks_wide * block_rows * spec.layers;
  }
  std::vector<Buffer> sources(source_count);
  std::vector<Buffer> targets(target_count);
  std::vector<Buffer> readbacks;
  for (std::size_t index = 0; index < source_count; ++index) {
    sources[index] = MakeBuffer((source_end[index] + 259) / 4 * 4,
                                VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    FillRandom(sources[index].data, sources[index].size);
  }
  const VkBufferUsageFlags target_usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                          VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                          VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  for (std::size_t index = 0; index < target_count; ++index) {
    const VkDeviceSize size = (target_end[index] + 259) / 4 * 4;
    targets[index] =
        MakeBuffer(size, target_usage, nullptr, !options.host_targets);
    if (options.host_targets) {
      std::memset(targets[index].data, 0xcd, targets[index].size);
    } else {
      readbacks.push_back(MakeBuffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT));
    }
  }
  if (!options.host_targets) {
    FillDevice(queue, targets);
  }
  for (std::size_t index = 0; index < specs.size(); ++index) {
    const Spec& spec = specs[index];
    uploads[index].source = sources[spec.source_buffer].buffer;
    uploads[index].target = targets[spec.target_buffer].buffer;
    if (options.fill != nullptr) {
      options.fill(spec.format,
                   sources[spec.source_buffer].data +
                       uploads[index].source_offset,
                   ((spec.width + 3) / 4) * ((spec.height + 3) / 4));
    }
  }
  const auto start = std::chrono::steady_clock::now();
  const bool decoded =
      decoder.Decode(queue.queue, queue.family, uploads.data(), uploads.size());
  vk.QueueWaitIdle(queue.queue);
  outcome.seconds = Seconds(start);
  if (options.host_targets) {
    Begin(queue);
    HostBarrier(queue.command);
    vk.EndCommandBuffer(queue.command);
    SubmitAndWait(queue);
  } else {
    ReadBack(queue, targets, readbacks);
  }
  const std::vector<Buffer>& results =
      options.host_targets ? targets : readbacks;

  bool ok = decoded == options.expect;
  std::vector<std::vector<bool>> covered(target_count);
  for (std::size_t index = 0; index < target_count; ++index) {
    covered[index].assign(results[index].size, false);
  }
  unsigned shown = 0;
  for (std::size_t index = 0; decoded && index < specs.size(); ++index) {
    const Spec& spec = specs[index];
    const Etc2GpuUpload& upload = uploads[index];
    const std::size_t block_bytes = EtcBlockBytes(spec.format);
    const std::size_t blocks_wide = (spec.width + 3) / 4;
    const std::size_t block_rows = (spec.height + 3) / 4;
    const std::size_t layer_bytes = StoredLayerBytes(spec);
    std::vector<std::uint8_t> packed(blocks_wide * block_rows * block_bytes);
    std::vector<std::uint8_t> expected(layer_bytes);
    for (std::uint32_t layer = 0; layer < spec.layers; ++layer) {
      for (std::size_t row = 0; row < block_rows; ++row) {
        std::memcpy(packed.data() + row * blocks_wide * block_bytes,
                    sources[spec.source_buffer].data + upload.source_offset +
                        layer * upload.source_layer_stride +
                        row * upload.source_row_stride,
                    blocks_wide * block_bytes);
      }
      if (IsColor(spec.format)) {
        static const char* const kModes[5] = {"individual", "differential",
                                              "T", "H", "planar"};
        for (std::size_t block = 0; block < blocks_wide * block_rows;
             ++block) {
          const std::uint8_t* rgb =
              packed.data() + block * block_bytes +
              (spec.format == EtcFormat::kEtc2Rgba8 ? 8 : 0);
          const char* mode =
              RgbMode(rgb, spec.format == EtcFormat::kEtc2Rgb8A1);
          for (int m = 0; m < 5; ++m) {
            if (std::strcmp(mode, kModes[m]) == 0) {
              ++outcome.modes[m];
            }
          }
        }
      }
      if (!(spec.bc ? EncodeEtcImageToBc(spec.format, packed.data(),
                                         packed.size(), spec.width,
                                         spec.height, expected.data(),
                                         expected.size())
                    : DecodeEtcImage(spec.format, packed.data(), packed.size(),
                                     spec.width, spec.height, expected.data(),
                                     expected.size()))) {
        std::printf("    CPU decoder refused %s %ux%u\n", Name(spec.format),
                    spec.width, spec.height);
        ok = false;
        continue;
      }
      const std::size_t offset = upload.target_offset + layer * layer_bytes;
      const std::uint8_t* gpu = results[spec.target_buffer].data + offset;
      std::vector<bool>& mask = covered[spec.target_buffer];
      std::fill(mask.begin() + offset, mask.begin() + offset + layer_bytes,
                true);
      if (std::memcmp(gpu, expected.data(), layer_bytes) != 0) {
        const std::size_t texel_bytes = spec.bc
                                            ? BcBlockBytes(spec.format)
                                            : EtcDecodedTexelBytes(spec.format);
        for (std::size_t byte = 0; byte < layer_bytes; byte += texel_bytes) {
          if (std::memcmp(gpu + byte, expected.data() + byte, texel_bytes) !=
              0) {
            if (shown < 4) {
              ShowMismatch(spec, layer, byte, packed.data(), gpu,
                           expected.data());
              ++shown;
            }
            ++outcome.mismatches;
          }
        }
      }
    }
  }
  for (std::size_t index = 0; index < target_count; ++index) {
    for (VkDeviceSize byte = 0; byte < results[index].size; ++byte) {
      if (!covered[index][byte] && results[index].data[byte] != 0xcd) {
        if (outcome.stray < 4) {
          std::printf("    stray write in target %zu at byte %llu\n", index,
                      static_cast<unsigned long long>(byte));
        }
        ++outcome.stray;
      }
    }
  }
  ok = ok && outcome.mismatches == 0 && outcome.stray == 0;
  for (Buffer& buffer : sources) {
    FreeBuffer(&buffer);
  }
  for (Buffer& buffer : targets) {
    FreeBuffer(&buffer);
  }
  for (Buffer& buffer : readbacks) {
    FreeBuffer(&buffer);
  }
  char line[512];
  std::snprintf(line, sizeof(line),
                "%s: %zu uploads, %llu blocks, decode %s, %llu mismatching "
                "texels, %llu stray bytes (%.1f ms)",
                name.c_str(), specs.size(),
                static_cast<unsigned long long>(outcome.blocks),
                decoded ? "ran" : "refused",
                static_cast<unsigned long long>(outcome.mismatches),
                static_cast<unsigned long long>(outcome.stray),
                outcome.seconds * 1000);
  if (!options.quiet) {
    Result(ok, line);
  } else if (!ok) {
    std::printf("     failed: %s\n", line);
  }
  if (options.out != nullptr) {
    *options.out = outcome;
  }
  return ok;
}

std::uint32_t EvenFor(EtcFormat format, std::uint32_t width) {
  return Etc2GpuDecodable(format, width) ? width : width + 1;
}

void SweepEac(EtcFormat format, std::uint8_t* blocks, std::size_t count) {
  const std::size_t block_bytes = EtcBlockBytes(format);
  for (std::size_t index = 0; index < count; ++index) {
    std::uint8_t* block = blocks + index * block_bytes;
    const std::size_t combo = index & 0xffff;
    block[0] = static_cast<std::uint8_t>(combo & 255);
    block[1] = static_cast<std::uint8_t>(((combo >> 8) & 15) << 4 |
                                         ((combo >> 12) & 15));
    if (format == EtcFormat::kEacRg11 || format == EtcFormat::kEacRg11Signed) {
      const std::size_t other = (combo * 40503u + 12345u) & 0xffff;
      block[8] = static_cast<std::uint8_t>(other & 255);
      block[9] = static_cast<std::uint8_t>(((other >> 8) & 15) << 4 |
                                           ((other >> 12) & 15));
    }
  }
}

void DecoderTests(Etc2GpuDecoder& decoder, Etc2GpuDecoder& stress,
                  Queue& main, std::uint64_t random_blocks) {
  for (EtcFormat format : kFormats) {
    if (IsColor(format) && format != EtcFormat::kEtc2Rgba8) {
      continue;
    }
    Spec spec;
    spec.format = format;
    spec.width = 1024;
    spec.height = 1024;
    Options options;
    options.fill = SweepEac;
    Run(std::string("every EAC base, multiplier and table, ") + Name(format),
        decoder, main, {spec}, options);
  }

  for (EtcFormat format : kFormats) {
    std::vector<Spec> specs;
    std::uint64_t blocks = 0;
    while (blocks < random_blocks) {
      Spec spec;
      spec.format = format;
      spec.width = 2048;
      spec.height = 2048;
      spec.target_buffer = specs.size();
      specs.push_back(spec);
      blocks += 512 * 512;
    }
    Outcome outcome;
    Options options;
    options.out = &outcome;
    const bool ok = Run(std::string("random blocks, ") + Name(format), decoder,
                        main, specs, options);
    if (ok && IsColor(format)) {
      std::printf("     modes: individual %llu, differential %llu, T %llu, "
                  "H %llu, planar %llu\n",
                  static_cast<unsigned long long>(outcome.modes[0]),
                  static_cast<unsigned long long>(outcome.modes[1]),
                  static_cast<unsigned long long>(outcome.modes[2]),
                  static_cast<unsigned long long>(outcome.modes[3]),
                  static_cast<unsigned long long>(outcome.modes[4]));
    }
  }

  const std::uint32_t sizes[][2] = {
      {1, 1},     {2, 1},   {1, 2},    {2, 2},   {3, 3},    {4, 4},
      {5, 5},     {6, 2},   {7, 9},    {8, 8},   {12, 4},   {13, 11},
      {16, 16},   {31, 33}, {64, 64},  {100, 37}, {257, 129}, {4, 1024},
      {1024, 4}};
  Options quiet;
  quiet.quiet = true;
  for (EtcFormat format : kFormats) {
    std::vector<Spec> batch;
    bool single_ok = true;
    for (const auto& size : sizes) {
      Spec spec;
      spec.format = format;
      spec.width = EvenFor(format, size[0]);
      spec.height = size[1];
      batch.push_back(spec);
      single_ok = Run("single", decoder, main, {spec}, quiet) && single_ok;
    }
    Result(single_ok, std::string("every size alone, ") + Name(format));
    Run(std::string("every size in one batch, ") + Name(format), decoder,
        main, batch);
  }

  for (EtcFormat format : kFormats) {
    std::vector<Spec> specs;
    const std::uint32_t shapes[][7] = {{37, 21, 3, 2, 3, 0, 0},
                                       {64, 8, 6, 0, 0, 0, 0},
                                       {2, 2, 5, 1, 1, 0, 0},
                                       {18, 30, 2, 0, 0, 4, 16},
                                       {33, 7, 4, 7, 0, 8, 48},
                                       {90, 90, 1, 3, 0, 4100, 4112}};
    for (const auto& shape : shapes) {
      Spec spec;
      spec.format = format;
      spec.width = EvenFor(format, shape[0]);
      spec.height = shape[1];
      spec.layers = shape[2];
      spec.row_pad = shape[3];
      spec.layer_pad = shape[4];
      spec.source_gap = shape[5];
      spec.target_gap = shape[6];
      specs.push_back(spec);
    }
    Run(std::string("layers, padded rows and layers, odd offsets, ") +
            Name(format),
        decoder, main, specs);
  }

  {
    std::vector<Spec> specs;
    for (EtcFormat format : kFormats) {
      Spec spec;
      spec.format = format;
      spec.width = EvenFor(format, 61);
      spec.height = 47;
      spec.layers = 2;
      spec.row_pad = 1;
      spec.target_gap = 12;
      specs.push_back(spec);
    }
    Options options;
    options.host_targets = true;
    Run("every format into a host-visible target", decoder, main, specs,
        options);
  }

  for (int round = 0; round < 2; ++round) {
    Etc2GpuDecoder& subject = round == 0 ? decoder : stress;
    const std::uint32_t max_width = round == 0 ? 300 : 200;
    bool all = true;
    std::uint64_t blocks = 0;
    std::uint64_t uploads = 0;
    for (int iteration = 0; iteration < 40; ++iteration) {
      std::vector<Spec> specs(1 + Below(60));
      for (Spec& spec : specs) {
        spec.format = kFormats[Below(7)];
        spec.width =
            std::min(EvenFor(spec.format, 1 + Below(max_width)), max_width);
        spec.height = 1 + Below(300);
        spec.layers = 1 + Below(4);
        spec.row_pad = Below(4);
        spec.layer_pad = Below(3);
        spec.source_gap = Below(17) * 4;
        spec.target_gap = Below(17) * 4;
        spec.source_buffer = Below(3);
        spec.target_buffer = Below(3);
        blocks += VkDeviceSize{(spec.width + 3) / 4} *
                  ((spec.height + 3) / 4) * spec.layers;
      }
      uploads += specs.size();
      all = Run("random batch", subject, main, specs, quiet) && all;
    }
    Result(all, std::string(round == 0 ? "40 random batches"
                                       : "40 random batches, split into "
                                         "bands and passes by tiny limits") +
                    ", " + std::to_string(uploads) + " uploads, " +
                    std::to_string(blocks) + " blocks");
  }

  {
    Spec wide;
    wide.format = EtcFormat::kEtc2Rgba8;
    wide.width = 1024;
    wide.height = 8;
    Options refused;
    refused.expect = false;
    Run("an upload wider than the tiny limits allow is refused untouched",
        stress, main, {wide}, refused);
    Spec odd;
    odd.format = EtcFormat::kEacR11;
    odd.width = 5;
    odd.height = 4;
    Spec fine;
    fine.format = EtcFormat::kEtc2Rgb8;
    Run("an odd-width R11 upload is refused untouched", decoder, main,
        {fine, odd}, refused);
    Etc2GpuUpload probe;
    probe.format = EtcFormat::kEacR11;
    probe.source = reinterpret_cast<VkBuffer>(1);
    probe.target = reinterpret_cast<VkBuffer>(1);
    probe.width = 6;
    probe.height = 4;
    probe.source_row_stride = 16;
    const bool even = decoder.Accepts(probe);
    probe.width = 5;
    const bool odd_accepted = decoder.Accepts(probe);
    probe.width = 6;
    probe.target_offset = 2;
    const bool unaligned = decoder.Accepts(probe);
    Result(even && !odd_accepted && !unaligned,
           "Accepts: even R11 yes, odd R11 no, unaligned target no");
  }

  for (Queue& queue : queues) {
    if (&queue == &main) {
      continue;
    }
    std::vector<Spec> specs;
    for (EtcFormat format : kFormats) {
      Spec spec;
      spec.format = format;
      spec.width = EvenFor(format, 77);
      spec.height = 45;
      spec.layers = 2;
      spec.row_pad = 1;
      specs.push_back(spec);
    }
    Options options;
    options.expect = queue.compute;
    Run(std::string("every format on the ") + queue.name + " queue", decoder,
        queue, specs, options);
  }
}

void EncoderTests(Etc2GpuDecoder& encoder, Etc2GpuDecoder& stress,
                  Etc2GpuDecoder& plain, Queue& main,
                  std::uint64_t random_blocks) {
  for (EtcFormat format : kFormats) {
    if (IsColor(format) && format != EtcFormat::kEtc2Rgba8) {
      continue;
    }
    Spec spec;
    spec.format = format;
    spec.width = 1024;
    spec.height = 1024;
    spec.bc = true;
    Options options;
    options.fill = SweepEac;
    Run(std::string("encoded: every EAC base, multiplier and table, ") +
            Name(format),
        encoder, main, {spec}, options);
  }

  for (EtcFormat format : kFormats) {
    std::vector<Spec> specs;
    std::uint64_t blocks = 0;
    while (blocks < random_blocks) {
      Spec spec;
      spec.format = format;
      spec.width = 2048;
      spec.height = 2048;
      spec.bc = true;
      spec.target_buffer = specs.size();
      specs.push_back(spec);
      blocks += 512 * 512;
    }
    Run(std::string("encoded: random blocks, ") + Name(format), encoder, main,
        specs);
  }

  const std::uint32_t sizes[][2] = {
      {1, 1},     {2, 1},   {1, 2},    {2, 2},   {3, 3},    {4, 4},
      {5, 5},     {6, 2},   {7, 9},    {8, 8},   {12, 4},   {13, 11},
      {16, 16},   {31, 33}, {64, 64},  {100, 37}, {257, 129}, {4, 1024},
      {1024, 4}};
  Options quiet;
  quiet.quiet = true;
  for (EtcFormat format : kFormats) {
    std::vector<Spec> batch;
    bool single_ok = true;
    for (const auto& size : sizes) {
      Spec spec;
      spec.format = format;
      spec.width = size[0];
      spec.height = size[1];
      spec.bc = true;
      batch.push_back(spec);
      single_ok = Run("single", encoder, main, {spec}, quiet) && single_ok;
    }
    Result(single_ok,
           std::string("encoded: every size alone, ") + Name(format));
    Run(std::string("encoded: every size in one batch, ") + Name(format),
        encoder, main, batch);
  }

  for (EtcFormat format : kFormats) {
    std::vector<Spec> specs;
    const std::uint32_t shapes[][7] = {{37, 21, 3, 2, 3, 0, 0},
                                       {64, 8, 6, 0, 0, 0, 0},
                                       {2, 2, 5, 1, 1, 0, 0},
                                       {18, 30, 2, 0, 0, 4, 16},
                                       {33, 7, 4, 7, 0, 8, 48},
                                       {90, 90, 1, 3, 0, 4100, 4112}};
    for (const auto& shape : shapes) {
      Spec spec;
      spec.format = format;
      spec.width = shape[0];
      spec.height = shape[1];
      spec.layers = shape[2];
      spec.row_pad = shape[3];
      spec.layer_pad = shape[4];
      spec.source_gap = shape[5];
      spec.target_gap = shape[6];
      spec.bc = true;
      specs.push_back(spec);
    }
    Run(std::string("encoded: layers, padded rows and layers, odd offsets, ") +
            Name(format),
        encoder, main, specs);
  }

  for (int round = 0; round < 2; ++round) {
    Etc2GpuDecoder& subject = round == 0 ? encoder : stress;
    const std::uint32_t max_width = round == 0 ? 300 : 200;
    bool all = true;
    std::uint64_t blocks = 0;
    std::uint64_t uploads = 0;
    for (int iteration = 0; iteration < 40; ++iteration) {
      std::vector<Spec> specs(1 + Below(60));
      for (Spec& spec : specs) {
        spec.format = kFormats[Below(7)];
        spec.bc = Below(4) != 0;
        spec.width = 1 + Below(max_width);
        if (!spec.bc) {
          spec.width = std::min(EvenFor(spec.format, spec.width), max_width);
        }
        spec.height = 1 + Below(300);
        spec.layers = 1 + Below(4);
        spec.row_pad = Below(4);
        spec.layer_pad = Below(3);
        spec.source_gap = Below(17) * 4;
        spec.target_gap = Below(17) * 4;
        spec.source_buffer = Below(3);
        spec.target_buffer = Below(3);
        blocks += VkDeviceSize{(spec.width + 3) / 4} *
                  ((spec.height + 3) / 4) * spec.layers;
      }
      uploads += specs.size();
      all = Run("random batch", subject, main, specs, quiet) && all;
    }
    Result(all, std::string(round == 0
                                ? "40 random batches of encodes and decodes"
                                : "40 random batches of encodes and decodes, "
                                  "split into bands and passes by tiny "
                                  "limits") +
                    ", " + std::to_string(uploads) + " uploads, " +
                    std::to_string(blocks) + " blocks");
  }

  {
    Spec spec;
    spec.format = EtcFormat::kEtc2Rgb8;
    spec.width = 64;
    spec.height = 64;
    spec.bc = true;
    Options refused;
    refused.expect = false;
    Run("a decoder built without the encoder refuses an encode untouched",
        plain, main, {spec}, refused);
  }

  for (Queue& queue : queues) {
    if (&queue == &main) {
      continue;
    }
    std::vector<Spec> specs;
    for (EtcFormat format : kFormats) {
      Spec spec;
      spec.format = format;
      spec.width = 77;
      spec.height = 45;
      spec.layers = 2;
      spec.row_pad = 1;
      spec.bc = true;
      specs.push_back(spec);
    }
    Options options;
    options.expect = queue.compute;
    Run(std::string("encoded: every format on the ") + queue.name + " queue",
        encoder, queue, specs, options);
  }
}

void PlainBlocks(EtcFormat format, std::uint8_t* blocks, std::size_t count) {
  const std::size_t block_bytes = EtcBlockBytes(format);
  for (std::size_t index = 0; index < count; ++index) {
    std::uint8_t* block = blocks + index * block_bytes;
    if (IsColor(format)) {
      std::uint8_t* color = format == EtcFormat::kEtc2Rgba8 ? block + 8 : block;
      const std::uint32_t pick = Below(4);
      color[0] = static_cast<std::uint8_t>(Below(32) << 3);
      color[1] = static_cast<std::uint8_t>(Below(32) << 3);
      color[2] = static_cast<std::uint8_t>(Below(32) << 3);
      const std::uint32_t table = Below(8);
      color[3] = static_cast<std::uint8_t>((table << 5) | (table << 2) | 2 |
                                           Below(2));
      color[4] = color[5] = (pick & 2) != 0 ? 0xff : 0;
      color[6] = color[7] = (pick & 1) != 0 ? 0xff : 0;
      if (format == EtcFormat::kEtc2Rgba8) {
        block[0] = static_cast<std::uint8_t>(Below(256));
        block[1] = static_cast<std::uint8_t>(Below(16));
      }
      continue;
    }
    for (std::size_t channel = 0; channel < block_bytes / 8; ++channel) {
      std::uint8_t* eac = block + channel * 8;
      std::uint64_t bits = 0;
      const std::uint64_t pick = Below(8);
      for (int texel = 0; texel < 16; ++texel) {
        bits |= pick << (texel * 3);
      }
      eac[0] = static_cast<std::uint8_t>(Below(256));
      eac[1] = static_cast<std::uint8_t>(Below(256));
      for (int byte = 0; byte < 6; ++byte) {
        eac[2 + byte] = static_cast<std::uint8_t>(bits >> (40 - byte * 8));
      }
    }
  }
}

void GentleBlocks(EtcFormat format, std::uint8_t* blocks, std::size_t count) {
  static const std::uint8_t kSteps[5] = {0, 1, 2, 7, 6};
  const std::size_t block_bytes = EtcBlockBytes(format);
  for (std::size_t index = 0; index < count; ++index) {
    std::uint8_t* block = blocks + index * block_bytes;
    if (IsColor(format)) {
      std::uint8_t* color = format == EtcFormat::kEtc2Rgba8 ? block + 8 : block;
      for (int channel = 0; channel < 3; ++channel) {
        color[channel] = static_cast<std::uint8_t>(((4 + Below(24)) << 3) |
                                                   kSteps[Below(5)]);
      }
      color[3] = static_cast<std::uint8_t>((Below(3) << 5) | (Below(3) << 2) |
                                           2 | Below(2));
      if (format == EtcFormat::kEtc2Rgba8) {
        block[0] = static_cast<std::uint8_t>(Below(256));
        block[1] = static_cast<std::uint8_t>(((1 + Below(4)) << 4) | Below(16));
      }
      continue;
    }
    for (std::size_t channel = 0; channel < block_bytes / 8; ++channel) {
      block[channel * 8] = static_cast<std::uint8_t>(Below(256));
      block[channel * 8 + 1] =
          static_cast<std::uint8_t>(((1 + Below(4)) << 4) | Below(16));
    }
  }
}

const char* g_wanted_kind = "";

void KindBlocks(EtcFormat, std::uint8_t* blocks, std::size_t count) {
  for (std::size_t index = 0; index < count; ++index) {
    std::uint8_t* block = blocks + index * 8;
    do {
      FillRandom(block, 8);
    } while (std::strcmp(RgbMode(block, false), g_wanted_kind) != 0);
  }
}

VkImage MakeImage(VkFormat format, std::uint32_t width, std::uint32_t height,
                  VkDeviceMemory* memory) {
  VkImageCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
  info.imageType = VK_IMAGE_TYPE_2D;
  info.format = format;
  info.extent = {width, height, 1};
  info.mipLevels = 1;
  info.arrayLayers = 1;
  info.samples = VK_SAMPLE_COUNT_1_BIT;
  info.tiling = VK_IMAGE_TILING_OPTIMAL;
  info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT |
               VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
  info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  VkImage image = VK_NULL_HANDLE;
  if (vk.CreateImage(device, &info, nullptr, &image) != VK_SUCCESS) {
    return VK_NULL_HANDLE;
  }
  VkMemoryRequirements requirements{};
  vk.GetImageMemoryRequirements(device, image, &requirements);
  VkMemoryAllocateInfo allocate{};
  allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  allocate.allocationSize = requirements.size;
  allocate.memoryTypeIndex = MemoryType(requirements.memoryTypeBits,
                                        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  vk.AllocateMemory(device, &allocate, nullptr, memory);
  vk.BindImageMemory(device, image, *memory, 0);
  return image;
}

void MoveImage(VkCommandBuffer command, VkImage image, VkImageLayout from,
               VkImageLayout to, std::uint32_t mips = 1,
               std::uint32_t layers = 1) {
  VkImageMemoryBarrier barrier{};
  barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image = image;
  barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, layers};
  barrier.oldLayout = from;
  barrier.newLayout = to;
  barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  barrier.dstAccessMask =
      VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
  vk.CmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                        nullptr, 1, &barrier);
}

struct StoredFormats {
  VkFormat stored;
  VkFormat plain;
};

StoredFormats FormatsFor(EtcFormat format) {
  switch (format) {
    case EtcFormat::kEacR11:
      return {VK_FORMAT_BC4_UNORM_BLOCK, VK_FORMAT_R16_UNORM};
    case EtcFormat::kEacR11Signed:
      return {VK_FORMAT_BC4_SNORM_BLOCK, VK_FORMAT_R16_SNORM};
    case EtcFormat::kEacRg11:
      return {VK_FORMAT_BC5_UNORM_BLOCK, VK_FORMAT_R16G16_UNORM};
    case EtcFormat::kEacRg11Signed:
      return {VK_FORMAT_BC5_SNORM_BLOCK, VK_FORMAT_R16G16_SNORM};
    default:
      return {VK_FORMAT_BC7_UNORM_BLOCK, VK_FORMAT_R8G8B8A8_UNORM};
  }
}

bool ThroughDriver(Queue& queue, EtcFormat format, std::uint32_t width,
                   std::uint32_t height, const Buffer& blocks,
                   std::vector<std::uint8_t>* texels) {
  const StoredFormats formats = FormatsFor(format);
  VkFormatProperties plain_properties{};
  vk.GetPhysicalDeviceFormatProperties(physical, formats.plain,
                                       &plain_properties);
  VkFormatProperties stored_properties{};
  vk.GetPhysicalDeviceFormatProperties(physical, formats.stored,
                                       &stored_properties);
  if ((plain_properties.optimalTilingFeatures &
       VK_FORMAT_FEATURE_BLIT_DST_BIT) == 0 ||
      (stored_properties.optimalTilingFeatures &
       VK_FORMAT_FEATURE_BLIT_SRC_BIT) == 0) {
    return false;
  }
  VkDeviceMemory stored_memory = VK_NULL_HANDLE;
  VkDeviceMemory plain_memory = VK_NULL_HANDLE;
  const VkImage stored = MakeImage(formats.stored, width, height, &stored_memory);
  const VkImage plain = MakeImage(formats.plain, width, height, &plain_memory);
  const std::size_t bytes =
      static_cast<std::size_t>(width) * height * EtcDecodedTexelBytes(format);
  Buffer readback = MakeBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
  Begin(queue);
  MoveImage(queue.command, stored, VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  VkBufferImageCopy region{};
  region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.imageExtent = {width, height, 1};
  vk.CmdCopyBufferToImage(queue.command, blocks.buffer, stored,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
  MoveImage(queue.command, stored, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  MoveImage(queue.command, plain, VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  VkImageBlit blit{};
  blit.srcSubresource = region.imageSubresource;
  blit.dstSubresource = region.imageSubresource;
  blit.srcOffsets[1] = {static_cast<std::int32_t>(width),
                        static_cast<std::int32_t>(height), 1};
  blit.dstOffsets[1] = blit.srcOffsets[1];
  vk.CmdBlitImage(queue.command, stored, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                  plain, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                  VK_FILTER_NEAREST);
  MoveImage(queue.command, plain, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  vk.CmdCopyImageToBuffer(queue.command, plain,
                          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer,
                          1, &region);
  HostBarrier(queue.command);
  vk.EndCommandBuffer(queue.command);
  const bool ok = SubmitAndWait(queue);
  texels->assign(readback.data, readback.data + bytes);
  FreeBuffer(&readback);
  vk.DestroyImage(device, stored, nullptr);
  vk.DestroyImage(device, plain, nullptr);
  vk.FreeMemory(device, stored_memory, nullptr);
  vk.FreeMemory(device, plain_memory, nullptr);
  return ok;
}

struct Fidelity {
  double color = 0;
  double alpha = 0;
  int worst = 0;
  bool ran = false;
};

Fidelity StoredAgainstExact(Etc2GpuDecoder& encoder, Queue& queue,
                            EtcFormat format, Filler fill) {
  const std::uint32_t kSize = 256;
  const std::size_t blocks = (kSize / 4) * (kSize / 4);
  const std::size_t etc_bytes = blocks * EtcBlockBytes(format);
  const std::size_t bc_bytes = blocks * BcBlockBytes(format);
  Buffer source = MakeBuffer(etc_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
  Buffer stored = MakeBuffer(bc_bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                           VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                           VK_BUFFER_USAGE_TRANSFER_DST_BIT);
  FillRandom(source.data, source.size);
  if (fill != nullptr) {
    fill(format, source.data, blocks);
  }
  Etc2GpuUpload upload;
  upload.format = format;
  upload.source = source.buffer;
  upload.source_row_stride = (kSize / 4) * EtcBlockBytes(format);
  upload.target = stored.buffer;
  upload.width = kSize;
  upload.height = kSize;
  upload.bc = true;
  Fidelity result;
  std::vector<std::uint8_t> got;
  if (encoder.Decode(queue.queue, queue.family, &upload, 1) &&
      vk.QueueWaitIdle(queue.queue) == VK_SUCCESS &&
      ThroughDriver(queue, format, kSize, kSize, stored, &got)) {
    std::vector<std::uint8_t> exact(got.size());
    DecodeEtcImage(format, source.data, etc_bytes, kSize, kSize, exact.data(),
                   exact.size());
    result.ran = true;
    double color = 0;
    double alpha = 0;
    const bool wide = EtcDecodedTexelBytes(format) == 4 && !IsColor(format);
    const std::size_t texels = static_cast<std::size_t>(kSize) * kSize;
    const bool is_signed = format == EtcFormat::kEacR11Signed ||
                           format == EtcFormat::kEacRg11Signed;
    for (std::size_t texel = 0; texel < texels; ++texel) {
      if (IsColor(format)) {
        for (int channel = 0; channel < 4; ++channel) {
          const int gap = static_cast<int>(got[texel * 4 + channel]) -
                          exact[texel * 4 + channel];
          (channel < 3 ? color : alpha) += static_cast<double>(gap) * gap;
          result.worst = std::max(result.worst, std::abs(gap));
        }
        continue;
      }
      for (int channel = 0; channel < (wide ? 2 : 1); ++channel) {
        const std::size_t at = (texel * (wide ? 2 : 1) + channel) * 2;
        std::uint16_t a = 0;
        std::uint16_t b = 0;
        std::memcpy(&a, got.data() + at, 2);
        std::memcpy(&b, exact.data() + at, 2);
        const int gap = is_signed ? static_cast<std::int16_t>(a) -
                                        static_cast<std::int16_t>(b)
                                  : static_cast<int>(a) - b;
        color += static_cast<double>(gap) * gap;
        result.worst = std::max(result.worst, std::abs(gap));
      }
    }
    const double peak = IsColor(format) ? 255.0 : 65535.0;
    const double samples =
        static_cast<double>(texels) * (IsColor(format) ? 3 : (wide ? 2 : 1));
    result.color =
        color == 0 ? 99.0 : 10 * std::log10(peak * peak * samples / color);
    result.alpha =
        alpha == 0 ? 99.0 : 10 * std::log10(peak * peak * texels / alpha);
  }
  FreeBuffer(&source);
  FreeBuffer(&stored);
  return result;
}

void StoredFidelity(Etc2GpuDecoder& encoder, Queue& queue) {
  for (EtcFormat format : kFormats) {
    const Fidelity plain =
        StoredAgainstExact(encoder, queue, format, PlainBlocks);
    const Fidelity gentle =
        StoredAgainstExact(encoder, queue, format, GentleBlocks);
    const Fidelity random = StoredAgainstExact(encoder, queue, format, nullptr);
    if (!plain.ran || !gentle.ran || !random.ran) {
      std::printf("     %s: the driver cannot blit this pair of formats, "
                  "stored image not read back\n",
                  Name(format));
      continue;
    }
    const bool color = IsColor(format);
    const bool mixed = format == EtcFormat::kEtc2Rgba8;
    const bool ok = (color ? plain.worst == 0 : plain.color >= 70) &&
                    gentle.color >= (mixed ? 32 : (color ? 48 : 42)) &&
                    gentle.alpha >= 36 && random.color >= (color ? 20 : 34) &&
                    random.alpha >= 28;
    char line[320];
    std::snprintf(line, sizeof(line),
                  "%s stored as BC and read back through the driver: one "
                  "colour blocks %s (%.1f dB), gentle blocks %.1f dB (alpha "
                  "%.1f dB), random blocks %.1f dB (alpha %.1f dB)",
                  Name(format), plain.worst == 0 ? "exact" : "close",
                  plain.color, gentle.color, gentle.alpha, random.color,
                  random.alpha);
    Result(ok, line);
  }
}

void StoredKinds(Etc2GpuDecoder& encoder, Queue& queue) {
  const struct {
    const char* kind;
    double floor;
  } kinds[] = {{"individual", 25}, {"differential", 25.5}, {"T", 31}, {"H", 28}, {"planar", 28}};
  bool ok = true;
  char line[320] = "ETC2_RGB8 stored as BC, random blocks of one kind each:";
  for (const auto& kind : kinds) {
    g_wanted_kind = kind.kind;
    const Fidelity result =
        StoredAgainstExact(encoder, queue, EtcFormat::kEtc2Rgb8, KindBlocks);
    ok = ok && result.ran && result.color >= kind.floor;
    char part[64];
    std::snprintf(part, sizeof(part), " %s %.1f dB", kind.kind, result.color);
    std::strncat(line, part, sizeof(line) - std::strlen(line) - 1);
  }
  Result(ok, line);
}

void EncoderBenchmark(Etc2GpuDecoder& encoder, Queue& main) {
  const std::uint32_t kCount = 16;
  const std::uint32_t kSize = 1024;
  for (int kind = 0; kind < 3; ++kind) {
    std::vector<Spec> specs;
    for (std::uint32_t index = 0; index < kCount; ++index) {
      Spec spec;
      spec.format = EtcFormat::kEtc2Rgba8;
      spec.width = kSize;
      spec.height = kSize;
      spec.bc = true;
      spec.target_buffer = index % 4;
      specs.push_back(spec);
    }
    Outcome warm;
    Options options;
    options.quiet = true;
    options.fill = kind == 0 ? PlainBlocks : (kind == 1 ? GentleBlocks : nullptr);
    Run("benchmark warm-up", encoder, main, specs, options);
    options.out = &warm;
    Run("benchmark", encoder, main, specs, options);
    std::printf("     encode %u x %ux%u ETC2_RGBA8, %s blocks: GPU %.1f ms "
                "submit to done, %.1f million blocks a second\n",
                kCount, kSize, kSize,
                kind == 0 ? "one colour" : (kind == 1 ? "gentle" : "random"),
                warm.seconds * 1000, warm.blocks / warm.seconds / 1e6);
  }
}

struct CopySpec {
  VkDeviceSize size = 0;
  VkDeviceSize gap = 0;
  std::size_t target = 0;
};

bool RunCopies(const std::string& name, Etc2GpuDecoder& decoder, Queue& queue,
               const std::vector<CopySpec>& specs) {
  std::size_t target_count = 0;
  for (const CopySpec& spec : specs) {
    target_count = std::max(target_count, spec.target + 1);
  }
  std::vector<VkDeviceSize> target_end(target_count, 0);
  std::vector<Etc2GpuCopy> copies(specs.size());
  std::vector<std::vector<std::uint8_t>> data(specs.size());
  VkDeviceSize bytes = 0;
  for (std::size_t index = 0; index < specs.size(); ++index) {
    data[index].resize(specs[index].size);
    FillRandom(data[index].data(), data[index].size());
    copies[index].data = data[index].data();
    copies[index].size = specs[index].size;
    copies[index].target_offset = target_end[specs[index].target] +
                                  specs[index].gap;
    target_end[specs[index].target] =
        copies[index].target_offset + specs[index].size;
    bytes += specs[index].size;
  }
  std::vector<Buffer> targets;
  std::vector<Buffer> readbacks;
  for (std::size_t index = 0; index < target_count; ++index) {
    const VkDeviceSize size = (target_end[index] + 259) / 4 * 4;
    targets.push_back(MakeBuffer(
        size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        nullptr, true));
    readbacks.push_back(MakeBuffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT));
  }
  for (std::size_t index = 0; index < specs.size(); ++index) {
    copies[index].target = targets[specs[index].target].buffer;
  }
  FillDevice(queue, targets);
  const auto start = std::chrono::steady_clock::now();
  const bool copied =
      decoder.Copy(queue.queue, queue.family, copies.data(), copies.size());
  vk.QueueWaitIdle(queue.queue);
  const double seconds = Seconds(start);
  ReadBack(queue, targets, readbacks);
  std::uint64_t wrong = 0;
  std::uint64_t stray = 0;
  std::vector<std::vector<bool>> covered(target_count);
  for (std::size_t index = 0; index < target_count; ++index) {
    covered[index].assign(readbacks[index].size, false);
  }
  for (std::size_t index = 0; copied && index < specs.size(); ++index) {
    const std::uint8_t* result =
        readbacks[specs[index].target].data + copies[index].target_offset;
    for (VkDeviceSize byte = 0; byte < specs[index].size; ++byte) {
      if (result[byte] != data[index][byte]) {
        ++wrong;
      }
    }
    std::vector<bool>& mask = covered[specs[index].target];
    std::fill(mask.begin() + copies[index].target_offset,
              mask.begin() + copies[index].target_offset + specs[index].size,
              true);
  }
  for (std::size_t index = 0; index < target_count; ++index) {
    for (VkDeviceSize byte = 0; byte < readbacks[index].size; ++byte) {
      if (!covered[index][byte] && readbacks[index].data[byte] != 0xcd) {
        ++stray;
      }
    }
    FreeBuffer(&targets[index]);
    FreeBuffer(&readbacks[index]);
  }
  const bool ok = copied && wrong == 0 && stray == 0;
  char line[512];
  std::snprintf(line, sizeof(line),
                "%s: %zu copies, %llu bytes, copy %s, %llu wrong bytes, %llu "
                "stray bytes (%.1f ms)",
                name.c_str(), specs.size(),
                static_cast<unsigned long long>(bytes),
                copied ? "ran" : "refused",
                static_cast<unsigned long long>(wrong),
                static_cast<unsigned long long>(stray), seconds * 1000);
  Result(ok, line);
  return ok;
}

void CopyTests(Etc2GpuDecoder& decoder, Etc2GpuDecoder& stress) {
  for (Queue& queue : queues) {
    std::vector<CopySpec> odd;
    const VkDeviceSize odd_sizes[] = {1, 2, 3, 5, 7, 4093, 65537, 33};
    for (std::size_t index = 0; index < 8; ++index) {
      odd.push_back({odd_sizes[index], index * 3 % 7, index % 2});
    }
    RunCopies(std::string("odd sizes at odd offsets on the ") + queue.name +
                  " queue",
              decoder, queue, odd);
  }
  RunCopies("copies larger than a pass", decoder, queues[0],
            {{VkDeviceSize{40} << 20, 0, 0},
             {(VkDeviceSize{16} << 20) + 1, 5, 1},
             {33, 0, 0}});
  std::vector<CopySpec> many;
  for (int index = 0; index < 200; ++index) {
    many.push_back({1 + Below(300000), Below(65), Below(3)});
  }
  RunCopies("200 random copies", decoder, queues[0], many);
  std::vector<CopySpec> small;
  for (int index = 0; index < 100; ++index) {
    small.push_back({1 + Below(20000), Below(65), Below(2)});
  }
  RunCopies("100 copies split into 4 KiB passes", stress, queues[0], small);
}

struct ImageCase {
  std::uint32_t width;
  std::uint32_t height;
  std::uint32_t mips;
  std::uint32_t layers;
  std::uint32_t row_pad;
  std::uint32_t height_pad;
  VkDeviceSize gap;
};

bool EmulatedUpload(VulkanEtc2Emulation& emulation, Queue& queue,
                    VkFormat format, const ImageCase& shape, bool tracked,
                    bool copy2, bool resubmit, std::uint32_t* gpu_eligible,
                    std::uint32_t* uploads_total, bool bc = false) {
  Etc2EmulatedFormat mapped;
  LookupEmulatedEtc2Format(format, &mapped);
  const EtcFormat etc = mapped.etc_format;
  const VkDeviceSize block_bytes = EtcBlockBytes(etc);
  const auto stored_bytes = [etc, bc](std::uint32_t width,
                                      std::uint32_t height) {
    Spec spec;
    spec.format = etc;
    spec.width = width;
    spec.height = height;
    spec.bc = bc;
    return StoredLayerBytes(spec);
  };

  VkImageCreateInfo image_info{};
  image_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
  image_info.imageType = VK_IMAGE_TYPE_2D;
  image_info.format = format;
  image_info.extent = {shape.width, shape.height, 1};
  image_info.mipLevels = shape.mips;
  image_info.arrayLayers = shape.layers;
  image_info.samples = VK_SAMPLE_COUNT_1_BIT;
  image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
  image_info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                     VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                     VK_IMAGE_USAGE_SAMPLED_BIT;
  image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  VkImage image = VK_NULL_HANDLE;
  if (emulation.CreateImage(device, &image_info, nullptr, &image) !=
      VK_SUCCESS) {
    std::printf("    emulated vkCreateImage failed\n");
    return false;
  }
  VkMemoryRequirements requirements{};
  vk.GetImageMemoryRequirements(device, image, &requirements);
  VkMemoryAllocateInfo allocate{};
  allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  allocate.allocationSize = requirements.size;
  allocate.memoryTypeIndex = MemoryType(requirements.memoryTypeBits,
                                        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  VkDeviceMemory image_memory = VK_NULL_HANDLE;
  vk.AllocateMemory(device, &allocate, nullptr, &image_memory);
  vk.BindImageMemory(device, image, image_memory, 0);

  std::vector<VkBufferImageCopy> regions;
  std::vector<VkBufferImageCopy2> regions2;
  std::vector<VkBufferImageCopy> readbacks;
  VkDeviceSize source_end = 0;
  VkDeviceSize readback_end = 0;
  for (std::uint32_t mip = 0; mip < shape.mips; ++mip) {
    const std::uint32_t width = std::max(1U, shape.width >> mip);
    const std::uint32_t height = std::max(1U, shape.height >> mip);
    const std::uint32_t blocks_wide = (width + 3) / 4;
    const std::uint32_t block_rows = (height + 3) / 4;
    VkBufferImageCopy region{};
    region.bufferOffset =
        (source_end + shape.gap + block_bytes - 1) / block_bytes * block_bytes;
    region.bufferRowLength =
        shape.row_pad != 0 ? (blocks_wide + shape.row_pad) * 4 : 0;
    region.bufferImageHeight =
        shape.height_pad != 0 ? (block_rows + shape.height_pad) * 4 : 0;
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 0,
                               shape.layers};
    region.imageExtent = {width, height, 1};
    const VkDeviceSize row_stride =
        VkDeviceSize{blocks_wide + shape.row_pad} * block_bytes;
    const VkDeviceSize layer_stride =
        VkDeviceSize{block_rows + shape.height_pad} * row_stride;
    source_end = region.bufferOffset + (shape.layers - 1) * layer_stride +
                 (block_rows - 1) * row_stride + blocks_wide * block_bytes;
    regions.push_back(region);
    VkBufferImageCopy2 region2{};
    region2.sType = VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2;
    region2.bufferOffset = region.bufferOffset;
    region2.bufferRowLength = region.bufferRowLength;
    region2.bufferImageHeight = region.bufferImageHeight;
    region2.imageSubresource = region.imageSubresource;
    region2.imageOffset = region.imageOffset;
    region2.imageExtent = region.imageExtent;
    regions2.push_back(region2);
    VkBufferImageCopy readback{};
    readback.bufferOffset = readback_end;
    readback.imageSubresource = region.imageSubresource;
    readback.imageExtent = region.imageExtent;
    readbacks.push_back(readback);
    readback_end +=
        (stored_bytes(width, height) * shape.layers + 15) / 16 * 16;
    ++*uploads_total;
    if (bc || Etc2GpuDecodable(etc, width)) {
      ++*gpu_eligible;
    }
  }
  Buffer source = MakeBuffer(source_end + 64, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                             tracked ? &emulation : nullptr);
  Buffer readback =
      MakeBuffer(readback_end + 64, VK_BUFFER_USAGE_TRANSFER_DST_BIT);

  Begin(queue, resubmit ? 0 : VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT);
  VkImageMemoryBarrier barrier{};
  barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image = image;
  barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, shape.mips, 0,
                              shape.layers};
  barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  vk.CmdPipelineBarrier(queue.command, VK_PIPELINE_STAGE_TRANSFER_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                        nullptr, 1, &barrier);
  if (copy2) {
    VkCopyBufferToImageInfo2 info{};
    info.sType = VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2;
    info.srcBuffer = source.buffer;
    info.dstImage = image;
    info.dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    info.regionCount = static_cast<std::uint32_t>(regions2.size());
    info.pRegions = regions2.data();
    emulation.CmdCopyBufferToImage2(device, queue.command, &info);
  } else {
    emulation.CmdCopyBufferToImage(
        device, queue.command, source.buffer, image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        static_cast<std::uint32_t>(regions.size()), regions.data());
  }
  barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  vk.CmdPipelineBarrier(queue.command, VK_PIPELINE_STAGE_TRANSFER_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                        nullptr, 1, &barrier);
  vk.CmdCopyImageToBuffer(queue.command, image,
                          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          readback.buffer,
                          static_cast<std::uint32_t>(readbacks.size()),
                          readbacks.data());
  HostBarrier(queue.command);
  vk.EndCommandBuffer(queue.command);

  bool ok = true;
  for (int pass = 0; pass < (resubmit ? 2 : 1); ++pass) {
    FillRandom(source.data, source.size);
    std::memset(readback.data, 0xcd, readback.size);
    emulation.PrepareSubmit(queue.queue, &queue.command, 1);
    if (!SubmitAndWait(queue)) {
      std::printf("    submit failed\n");
      ok = false;
      break;
    }
    for (std::uint32_t mip = 0; mip < shape.mips; ++mip) {
      const VkBufferImageCopy& region = regions[mip];
      const std::uint32_t width = region.imageExtent.width;
      const std::uint32_t height = region.imageExtent.height;
      const std::uint32_t blocks_wide = (width + 3) / 4;
      const std::uint32_t block_rows = (height + 3) / 4;
      const VkDeviceSize row_stride =
          VkDeviceSize{blocks_wide + shape.row_pad} * block_bytes;
      const VkDeviceSize layer_stride =
          VkDeviceSize{block_rows + shape.height_pad} * row_stride;
      const std::size_t layer_bytes = stored_bytes(width, height);
      std::vector<std::uint8_t> packed(blocks_wide * block_rows * block_bytes);
      std::vector<std::uint8_t> expected(layer_bytes);
      for (std::uint32_t layer = 0; layer < shape.layers; ++layer) {
        for (std::uint32_t row = 0; row < block_rows; ++row) {
          std::memcpy(packed.data() + row * blocks_wide * block_bytes,
                      source.data + region.bufferOffset +
                          layer * layer_stride + row * row_stride,
                      blocks_wide * block_bytes);
        }
        if (bc) {
          EncodeEtcImageToBc(etc, packed.data(), packed.size(), width, height,
                             expected.data(), expected.size());
        } else {
          DecodeEtcImage(etc, packed.data(), packed.size(), width, height,
                         expected.data(), expected.size());
        }
        if (std::memcmp(readback.data + readbacks[mip].bufferOffset +
                            layer * layer_bytes,
                        expected.data(), layer_bytes) != 0) {
          std::printf("    format %d %ux%u mip %u layer %u differs (pass %d)\n",
                      static_cast<int>(format), width, height, mip, layer,
                      pass);
          ok = false;
        }
      }
    }
  }
  emulation.ReleaseCommandBuffer(queue.command);
  FreeBuffer(&readback);
  FreeBuffer(&source, tracked ? &emulation : nullptr);
  emulation.DestroyImage(device, image, nullptr);
  vk.FreeMemory(device, image_memory, nullptr);
  return ok;
}

const VkFormat kVkFormats[] = {
    VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK,   VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK,
    VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK, VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK,
    VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK, VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK,
    VK_FORMAT_EAC_R11_UNORM_BLOCK,       VK_FORMAT_EAC_R11_SNORM_BLOCK,
    VK_FORMAT_EAC_R11G11_UNORM_BLOCK,    VK_FORMAT_EAC_R11G11_SNORM_BLOCK};

const std::vector<ImageCase> kEvenShapes = {{64, 64, 6, 1, 0, 0, 0},
                                            {256, 128, 7, 1, 0, 0, 0},
                                            {40, 24, 3, 3, 2, 1, 0},
                                            {6, 10, 2, 2, 0, 0, 8},
                                            {512, 512, 9, 1, 0, 0, 0}};
const std::vector<ImageCase> kFullChains = {{64, 32, 7, 1, 0, 0, 0},
                                            {37, 21, 6, 3, 1, 2, 16},
                                            {1, 1, 1, 1, 0, 0, 0},
                                            {3, 5, 3, 2, 0, 0, 0}};

bool EmulatedSet(VulkanEtc2Emulation& emulation, Queue& queue, bool gpu_only,
                 std::uint32_t* eligible, std::uint32_t* total,
                 bool bc = false) {
  bool ok = true;
  for (VkFormat format : kVkFormats) {
    Etc2EmulatedFormat mapped;
    LookupEmulatedEtc2Format(format, &mapped);
    const bool narrow = EtcDecodedTexelBytes(mapped.etc_format) == 2;
    for (const ImageCase& shape : gpu_only ? kEvenShapes : kFullChains) {
      ImageCase used = shape;
      const auto all_even = [&used](std::uint32_t mips) {
        for (std::uint32_t mip = 0; mip < mips; ++mip) {
          if (std::max(1U, used.width >> mip) % 2 != 0) {
            return false;
          }
        }
        return true;
      };
      if (gpu_only && narrow && !bc) {
        while (used.mips > 1 && !all_even(used.mips)) {
          --used.mips;
        }
        if (!all_even(used.mips)) {
          continue;
        }
      }
      for (int variant = 0; variant < 2; ++variant) {
        ok = EmulatedUpload(emulation, queue, format, used, !gpu_only,
                            variant == 1 && has_copy2, variant == 1, eligible,
                            total, bc) &&
             ok;
      }
    }
  }
  return ok;
}

void EmulationTests(PFN_vkGetDeviceProcAddr gdpa) {
  {
    VulkanEtc2Emulation emulation;
    emulation.RegisterDevice(device, physical, true, memory_properties, gdpa,
                             &properties.limits, families.data(),
                             static_cast<std::uint32_t>(families.size()));
    for (const Queue& queue : queues) {
      emulation.RegisterQueue(device, queue.queue, queue.family);
    }
    for (Queue& queue : queues) {
      for (int mode = 0; mode < 2; ++mode) {
        const bool gpu_only = queue.compute && mode == 0;
        if (!queue.compute && mode == 0) {
          continue;
        }
        std::uint32_t eligible = 0;
        std::uint32_t total = 0;
        bool ok = EmulatedSet(emulation, queue, gpu_only, &eligible, &total);
        if (gpu_only && eligible != total) {
          std::printf("    %u uploads were not GPU eligible\n",
                      total - eligible);
          ok = false;
        }
        char line[256];
        std::snprintf(
            line, sizeof(line),
            "emulated uploads on the %s queue, %s: %u uploads (%u GPU "
            "eligible), images read back match the CPU decode",
            queue.name,
            gpu_only ? "source memory hidden from the CPU path"
                     : (queue.compute
                            ? "mixed GPU and CPU uploads"
                            : "CPU decode carried into GPU staging"),
            total, eligible);
        Result(ok, line);
      }
    }
    emulation.DestroyDevice(device);
  }
  {
    VulkanEtc2Emulation emulation;
    emulation.RegisterDevice(device, physical, true, memory_properties, gdpa);
    for (const Queue& queue : queues) {
      emulation.RegisterQueue(device, queue.queue, queue.family);
    }
    std::uint32_t eligible = 0;
    std::uint32_t total = 0;
    const bool ok =
        EmulatedSet(emulation, queues[0], false, &eligible, &total);
    Result(ok, "emulated uploads without a GPU decoder (host staging, CPU "
               "decode): " +
                   std::to_string(total) +
                   " uploads, images read back match the CPU decode");
    emulation.DestroyDevice(device);
  }
}

bool GrownTexture(VulkanEtc2Emulation& emulation, Queue& queue,
                  VkFormat format, bool bc) {
  Etc2EmulatedFormat mapped;
  LookupEmulatedEtc2Format(format, &mapped);
  const EtcFormat etc = mapped.etc_format;
  const std::uint32_t kSmall = 64;
  const std::uint32_t kSmallMips = 7;
  const VkDeviceSize block_bytes = EtcBlockBytes(etc);
  const auto stored_bytes = [etc, bc](std::uint32_t size) {
    Spec spec;
    spec.format = etc;
    spec.width = size;
    spec.height = size;
    spec.bc = bc;
    return StoredLayerBytes(spec);
  };
  VkImage images[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
  VkDeviceMemory memories[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
  for (int index = 0; index < 2; ++index) {
    VkImageCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = {kSmall << index, kSmall << index, 1};
    info.mipLevels = kSmallMips + index;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                 VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (emulation.CreateImage(device, &info, nullptr, &images[index]) !=
        VK_SUCCESS) {
      std::printf("    emulated vkCreateImage failed\n");
      return false;
    }
    VkMemoryRequirements requirements{};
    vk.GetImageMemoryRequirements(device, images[index], &requirements);
    VkMemoryAllocateInfo allocate{};
    allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocate.allocationSize = requirements.size;
    allocate.memoryTypeIndex = MemoryType(requirements.memoryTypeBits,
                                          VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    vk.AllocateMemory(device, &allocate, nullptr, &memories[index]);
    vk.BindImageMemory(device, images[index], memories[index], 0);
  }

  std::vector<VkBufferImageCopy> small_uploads;
  std::vector<VkImageCopy> copies;
  std::vector<VkBufferImageCopy> readbacks;
  VkDeviceSize source_end = 0;
  VkDeviceSize readback_end = 0;
  for (std::uint32_t mip = 0; mip < kSmallMips; ++mip) {
    const std::uint32_t size = std::max(1U, kSmall >> mip);
    VkBufferImageCopy upload{};
    upload.bufferOffset = source_end;
    upload.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 0, 1};
    upload.imageExtent = {size, size, 1};
    source_end += VkDeviceSize{(size + 3) / 4} * ((size + 3) / 4) * block_bytes;
    small_uploads.push_back(upload);
    VkImageCopy copy{};
    copy.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 0, 1};
    copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip + 1, 0, 1};
    copy.extent = {size, size, 1};
    copies.push_back(copy);
  }
  VkBufferImageCopy top{};
  top.bufferOffset = source_end;
  top.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  top.imageExtent = {kSmall * 2, kSmall * 2, 1};
  source_end += VkDeviceSize{kSmall / 2} * (kSmall / 2) * block_bytes;
  for (std::uint32_t mip = 0; mip <= kSmallMips; ++mip) {
    const std::uint32_t size = std::max(1U, (kSmall * 2) >> mip);
    VkBufferImageCopy readback{};
    readback.bufferOffset = readback_end;
    readback.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 0, 1};
    readback.imageExtent = {size, size, 1};
    readbacks.push_back(readback);
    readback_end += (stored_bytes(size) + 15) / 16 * 16;
  }
  Buffer source = MakeBuffer(source_end + 64, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                             &emulation);
  Buffer readback =
      MakeBuffer(readback_end + 64, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
  FillRandom(source.data, source.size);
  std::memset(readback.data, 0xcd, readback.size);

  Begin(queue);
  MoveImage(queue.command, images[0], VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, kSmallMips);
  MoveImage(queue.command, images[1], VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, kSmallMips + 1);
  emulation.CmdCopyBufferToImage(
      device, queue.command, source.buffer, images[0],
      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      static_cast<std::uint32_t>(small_uploads.size()), small_uploads.data());
  MoveImage(queue.command, images[0], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, kSmallMips);
  emulation.CmdCopyImage(device, queue.command, images[0],
                         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, images[1],
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         static_cast<std::uint32_t>(copies.size()),
                         copies.data());
  emulation.CmdCopyBufferToImage(device, queue.command, source.buffer,
                                 images[1],
                                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &top);
  MoveImage(queue.command, images[1], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, kSmallMips + 1);
  vk.CmdCopyImageToBuffer(queue.command, images[1],
                          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          readback.buffer,
                          static_cast<std::uint32_t>(readbacks.size()),
                          readbacks.data());
  HostBarrier(queue.command);
  vk.EndCommandBuffer(queue.command);
  emulation.PrepareSubmit(queue.queue, &queue.command, 1);
  bool ok = SubmitAndWait(queue);
  for (std::uint32_t mip = 0; ok && mip <= kSmallMips; ++mip) {
    const std::uint32_t size = std::max(1U, (kSmall * 2) >> mip);
    const VkDeviceSize from =
        mip == 0 ? top.bufferOffset : small_uploads[mip - 1].bufferOffset;
    const std::size_t packed =
        static_cast<std::size_t>((size + 3) / 4) * ((size + 3) / 4) *
        block_bytes;
    std::vector<std::uint8_t> expected(stored_bytes(size));
    if (bc) {
      EncodeEtcImageToBc(etc, source.data + from, packed, size, size,
                         expected.data(), expected.size());
    } else {
      DecodeEtcImage(etc, source.data + from, packed, size, size,
                     expected.data(), expected.size());
    }
    if (std::memcmp(readback.data + readbacks[mip].bufferOffset,
                    expected.data(), expected.size()) != 0) {
      std::printf("    format %d: level %u of the grown texture differs\n",
                  static_cast<int>(format), mip);
      ok = false;
    }
  }
  emulation.ReleaseCommandBuffer(queue.command);
  FreeBuffer(&readback);
  FreeBuffer(&source, &emulation);
  for (int index = 0; index < 2; ++index) {
    emulation.DestroyImage(device, images[index], nullptr);
    vk.FreeMemory(device, memories[index], nullptr);
  }
  return ok;
}

void StoredEmulationTests(PFN_vkGetDeviceProcAddr gdpa) {
  for (int stored = 0; stored < 2; ++stored) {
    VulkanEtc2Emulation emulation;
    emulation.RegisterDevice(device, physical, true, memory_properties, gdpa,
                             &properties.limits, families.data(),
                             static_cast<std::uint32_t>(families.size()),
                             stored == 1);
    for (const Queue& queue : queues) {
      emulation.RegisterQueue(device, queue.queue, queue.family);
    }
    bool grown = true;
    for (VkFormat format : kVkFormats) {
      grown = GrownTexture(emulation, queues[0], format, stored == 1) && grown;
    }
    Result(grown,
           std::string("a texture grown the way Roblox does it (every level "
                       "copied one level down into a larger image), ") +
               (stored == 1 ? "stored as BC" : "stored decoded") +
               ": every format, every level matches");
    if (stored == 0) {
      emulation.DestroyDevice(device);
      continue;
    }
    emulation.WaitForEncoder(device);
    for (Queue& queue : queues) {
      for (int mode = 0; mode < 2; ++mode) {
        const bool gpu_only = queue.compute && mode == 0;
        if (!queue.compute && mode == 0) {
          continue;
        }
        std::uint32_t eligible = 0;
        std::uint32_t total = 0;
        bool ok =
            EmulatedSet(emulation, queue, gpu_only, &eligible, &total, true);
        if (gpu_only && eligible != total) {
          ok = false;
        }
        char line[256];
        std::snprintf(
            line, sizeof(line),
            "emulated uploads stored as BC on the %s queue, %s: %u uploads, "
            "images read back match the CPU encoder",
            queue.name,
            gpu_only ? "source memory hidden from the CPU path"
                     : (queue.compute ? "mixed GPU and CPU uploads"
                                      : "CPU encode carried into GPU staging"),
            total);
        Result(ok, line);
      }
    }
    emulation.DestroyDevice(device);
    emulation.ForgetDevice(device);
  }
  {
    VulkanEtc2Emulation emulation;
    emulation.RegisterDevice(device, physical, true, memory_properties, gdpa,
                             nullptr, nullptr, 0, true);
    for (const Queue& queue : queues) {
      emulation.RegisterQueue(device, queue.queue, queue.family);
    }
    std::uint32_t eligible = 0;
    std::uint32_t total = 0;
    const bool ok =
        EmulatedSet(emulation, queues[0], false, &eligible, &total, true);
    Result(ok, "emulated uploads stored as BC without a GPU encoder (host "
               "staging, CPU encode): " +
                   std::to_string(total) +
                   " uploads, images read back match the CPU encoder");
    emulation.DestroyDevice(device);
  }
}

bool OneBitOff(EtcFormat format, const std::uint8_t* source,
               std::size_t source_bytes, std::uint32_t width,
               std::uint32_t height, std::uint8_t* destination,
               std::size_t destination_bytes) {
  const bool ok = EncodeEtcImageToBc(format, source, source_bytes, width,
                                     height, destination, destination_bytes);
  if (ok && format == EtcFormat::kEacRg11Signed) {
    destination[destination_bytes - 1] ^= 1;
  }
  return ok;
}

void DoubtedEncoderTests(PFN_vkGetDeviceProcAddr gdpa) {
  std::shared_ptr<Etc2GpuEncoder> doubted =
      Etc2GpuEncoder::Start(device, gdpa, OneBitOff);
  if (doubted != nullptr) {
    doubted->Wait();
  }
  std::unique_ptr<Etc2GpuDecoder> decoder = Etc2GpuDecoder::Create(
      device, properties.limits, memory_properties, families.data(),
      static_cast<std::uint32_t>(families.size()), gdpa, doubted);
  if (doubted == nullptr || decoder == nullptr) {
    Result(false, "an encoder with another reference could not be made");
    return;
  }
  const bool offered = decoder->Encodes();
  Spec spec;
  spec.format = EtcFormat::kEtc2Rgb8;
  spec.width = 64;
  spec.height = 64;
  spec.bc = true;
  Options refused;
  refused.expect = false;
  Run("an encoder one bit away from its reference is refused on its first "
      "upload, target untouched",
      *decoder, queues[0], {spec}, refused);
  Result(offered && doubted->Checked() && !decoder->Encodes(),
         "after the failed check the decoder takes no more encodes");
  spec.bc = false;
  Run("and it still decodes", *decoder, queues[0], {spec});
  decoder.reset();
  doubted.reset();

  VulkanEtc2Emulation emulation;
  emulation.RegisterDevice(device, physical, true, memory_properties, gdpa,
                           &properties.limits, families.data(),
                           static_cast<std::uint32_t>(families.size()), true,
                           OneBitOff);
  for (const Queue& queue : queues) {
    emulation.RegisterQueue(device, queue.queue, queue.family);
  }
  emulation.WaitForEncoder(device);
  std::uint32_t eligible = 0;
  std::uint32_t total = 0;
  const bool ok =
      EmulatedSet(emulation, queues[0], false, &eligible, &total, true);
  Result(ok, "emulated uploads stored as BC with a GPU encoder that fails "
             "its check: " +
                 std::to_string(total) +
                 " uploads, images read back match the CPU encoder");
  emulation.DestroyDevice(device);
  emulation.ForgetDevice(device);
}

PFN_vkGetDeviceProcAddr real_device_proc = nullptr;
PFN_vkQueueSubmit real_submit = nullptr;
PFN_vkAllocateMemory real_allocate = nullptr;
PFN_vkCmdWriteTimestamp real_timestamp = nullptr;
PFN_vkGetQueryPoolResults real_query_results = nullptr;
std::uint32_t counted_submits = 0;
std::uint32_t counted_timestamps = 0;
std::uint64_t faked_ticks = 0;
std::uint64_t faked_mask = 0;
std::vector<std::pair<VkQueryPool, std::uint64_t>> read_starts;
std::uint32_t stale_reads = 0;

VKAPI_ATTR VkResult VKAPI_CALL CountedSubmit(VkQueue queue,
                                             std::uint32_t count,
                                             const VkSubmitInfo* submits,
                                             VkFence fence) {
  ++counted_submits;
  return real_submit(queue, count, submits, fence);
}

VKAPI_ATTR void VKAPI_CALL CountedTimestamp(VkCommandBuffer command,
                                            VkPipelineStageFlagBits stage,
                                            VkQueryPool pool,
                                            std::uint32_t query) {
  ++counted_timestamps;
  real_timestamp(command, stage, pool, query);
}

VKAPI_ATTR VkResult VKAPI_CALL FakedQueryResults(
    VkDevice owner, VkQueryPool pool, std::uint32_t first, std::uint32_t count,
    std::size_t size, void* data, VkDeviceSize stride,
    VkQueryResultFlags flags) {
  const VkResult result =
      real_query_results(owner, pool, first, count, size, data, stride, flags);
  if (result != VK_SUCCESS || count != 2) {
    return result;
  }
  std::uint64_t* ticks = static_cast<std::uint64_t*>(data);
  const auto seen = std::find_if(
      read_starts.begin(), read_starts.end(),
      [pool](const std::pair<VkQueryPool, std::uint64_t>& start) {
        return start.first == pool;
      });
  if (seen == read_starts.end()) {
    read_starts.emplace_back(pool, ticks[0]);
  } else {
    stale_reads += seen->second == ticks[0];
    seen->second = ticks[0];
  }
  if (faked_ticks != 0) {
    ticks[0] = faked_mask - 9;
    ticks[1] = (ticks[0] + faked_ticks) & faked_mask;
  }
  return result;
}

std::FILE* CaptureStderr(const char* path, int* saved) {
  std::fflush(stderr);
  std::FILE* file = std::fopen(path, "w+");
  *saved = file != nullptr ? dup(2) : -1;
  if (*saved >= 0) {
    dup2(fileno(file), 2);
  }
  return file;
}

std::string Captured(std::FILE* file, int saved, const char* path) {
  std::string text;
  std::fflush(stderr);
  if (saved >= 0) {
    dup2(saved, 2);
    close(saved);
  }
  if (file == nullptr) {
    return text;
  }
  std::fseek(file, 0, SEEK_SET);
  char chunk[4096];
  for (std::size_t got; (got = std::fread(chunk, 1, sizeof(chunk), file)) != 0;) {
    text.append(chunk, got);
  }
  std::fclose(file);
  std::remove(path);
  std::fputs(text.c_str(), stderr);
  return text;
}

std::vector<unsigned long long> GpuTimeLines(const std::string& text) {
  const std::string kLine =
      "ETC2 uploads encoded to BC on the GPU so far: ";
  std::vector<unsigned long long> times;
  for (std::size_t at = text.find(kLine); at != std::string::npos;
       at = text.find(kLine, at + 1)) {
    unsigned long long blocks = 0;
    unsigned long long milliseconds = 0;
    if (std::sscanf(text.c_str() + at + kLine.size(), "%llu blocks, %llu ms",
                    &blocks, &milliseconds) == 2) {
      times.push_back(milliseconds);
    }
  }
  return times;
}

VKAPI_ATTR VkResult VKAPI_CALL NoVideoMemory(
    VkDevice owner, const VkMemoryAllocateInfo* info,
    const VkAllocationCallbacks* allocator, VkDeviceMemory* memory) {
  if ((memory_properties.memoryTypes[info->memoryTypeIndex].propertyFlags &
       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0) {
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
  }
  return real_allocate(owner, info, allocator, memory);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL CountingDeviceProc(VkDevice owner,
                                                            const char* name) {
  if (std::strcmp(name, "vkCmdWriteTimestamp") == 0) {
    return reinterpret_cast<PFN_vkVoidFunction>(CountedTimestamp);
  }
  if (std::strcmp(name, "vkGetQueryPoolResults") == 0) {
    return reinterpret_cast<PFN_vkVoidFunction>(FakedQueryResults);
  }
  return std::strcmp(name, "vkQueueSubmit") == 0
             ? reinterpret_cast<PFN_vkVoidFunction>(CountedSubmit)
             : real_device_proc(owner, name);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL NoVideoMemoryDeviceProc(
    VkDevice owner, const char* name) {
  return std::strcmp(name, "vkAllocateMemory") == 0
             ? reinterpret_cast<PFN_vkVoidFunction>(NoVideoMemory)
             : real_device_proc(owner, name);
}

void WatchedTests(PFN_vkGetDeviceProcAddr gdpa) {
  real_device_proc = gdpa;
  real_submit = vk.QueueSubmit;
  real_allocate = vk.AllocateMemory;
  real_timestamp = reinterpret_cast<PFN_vkCmdWriteTimestamp>(
      gdpa(device, "vkCmdWriteTimestamp"));
  real_query_results = reinterpret_cast<PFN_vkGetQueryPoolResults>(
      gdpa(device, "vkGetQueryPoolResults"));
  constexpr std::uint64_t kSteps[][2] = {{100, 0},   {100, 200}, {50, 0},
                                         {10, 260},  {250, 0},   {10, 520},
                                         {1000, 1520}, {1, 0}};
  std::atomic<std::uint64_t> logged{0};
  bool cadence = true;
  for (const auto& step : kSteps) {
    cadence = cadence && AddEtc2Time(&logged, step[0] * 1000000) == step[1];
  }
  Result(cadence,
         "time lines come once 128 ms are reached and then at each doubling");
  std::shared_ptr<Etc2GpuEncoder> built =
      Etc2GpuEncoder::Start(device, CountingDeviceProc);
  if (built != nullptr) {
    built->Wait();
  }
  std::unique_ptr<Etc2GpuDecoder> decoder = Etc2GpuDecoder::Create(
      device, properties.limits, memory_properties, families.data(),
      static_cast<std::uint32_t>(families.size()), CountingDeviceProc, built);
  if (decoder == nullptr || !decoder->Encodes()) {
    Result(false, "an encoder with watched submits could not be made");
    return;
  }
  Spec spec;
  spec.format = EtcFormat::kEtc2Rgba8;
  spec.width = 64;
  spec.height = 64;
  spec.bc = true;
  Options quiet;
  quiet.quiet = true;
  Run("", *decoder, queues[0], {spec}, quiet);
  spec.width = 2048;
  spec.height = 2048;
  counted_submits = 0;
  counted_timestamps = 0;
  const bool encoded = Run("", *decoder, queues[0], {spec}, quiet);
  Result(encoded && counted_submits == 4,
         "4 MiB of blocks encoded to BC in " +
             std::to_string(counted_submits) +
             " command buffers of 1 MiB each, so a slow GPU never spends long "
             "on one, and they match the CPU encoder");
  const std::uint32_t bits = families[queues[0].family].timestampValidBits;
  if (bits == 0) {
    std::printf("     this queue writes no timestamps: GPU time of encodes "
                "not tested\n");
  } else {
    Result(counted_timestamps == 2 * counted_submits,
           "each of them timed on the GPU's clock: " +
               std::to_string(counted_timestamps) + " timestamps");
    spec.width = 256;
    spec.height = 256;
    spec.bc = false;
    counted_timestamps = 0;
    Run("", *decoder, queues[0], {spec}, quiet);
    Result(counted_timestamps == 0, "decoded uploads are not timed");
    const double tick_ns = properties.limits.timestampPeriod;
    faked_mask =
        bits >= 64 ? ~std::uint64_t{0} : (std::uint64_t{1} << bits) - 1;
    faked_ticks = std::min(static_cast<std::uint64_t>(1e12 / tick_ns),
                           faked_mask / 2);
    const double pass_ms =
        static_cast<double>(static_cast<std::uint64_t>(faked_ticks * tick_ns)) /
        1e6;
    const char* kCapture = "etc2gpu_test_stderr.txt";
    int saved = -1;
    std::FILE* capture = CaptureStderr(kCapture, &saved);
    spec.width = 2048;
    spec.height = 2048;
    spec.bc = true;
    Run("", *decoder, queues[0], {spec}, quiet);
    spec.width = 64;
    spec.height = 64;
    Run("", *decoder, queues[0], {spec}, quiet);
    faked_ticks = 0;
    const std::vector<unsigned long long> times =
        GpuTimeLines(Captured(capture, saved, kCapture));
    bool apart = times.size() >= 2;
    for (std::size_t index = 1; index < times.size(); ++index) {
      const double gap = static_cast<double>(times[index]) -
                         static_cast<double>(times[index - 1]);
      const double passes = std::round(gap / pass_ms);
      apart = apart && passes >= 1 && std::fabs(gap - passes * pass_ms) <= 2;
    }
    Result(apart, "GPU time of the encodes read back from " +
                      std::to_string(bits) +
                      " bit timestamps that wrap: " +
                      std::to_string(times.size()) +
                      " log lines, each a whole number of passes of " +
                      std::to_string(std::llround(pass_ms)) +
                      " ms after the one before");
    Buffer source =
        MakeBuffer(VkDeviceSize{4} << 20, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    FillRandom(source.data, source.size);
    Buffer target = MakeBuffer(VkDeviceSize{4} << 20,
                               VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, nullptr,
                               true);
    Etc2GpuUpload upload;
    upload.format = EtcFormat::kEtc2Rgba8;
    upload.source = source.buffer;
    upload.source_row_stride = 512 * 16;
    upload.source_layer_stride = upload.source_row_stride * 512;
    upload.target = target.buffer;
    upload.width = 2048;
    upload.height = 2048;
    upload.bc = true;
    stale_reads = 0;
    const bool queued =
        decoder->Decode(queues[0].queue, queues[0].family, &upload, 1) &&
        decoder->Decode(queues[0].queue, queues[0].family, &upload, 1);
    vk.QueueWaitIdle(queues[0].queue);
    upload.width = 64;
    upload.height = 64;
    decoder->Decode(queues[0].queue, queues[0].family, &upload, 1);
    vk.QueueWaitIdle(queues[0].queue);
    Result(queued && stale_reads == 0,
           "encodes queued back to back are timed only once they are done: " +
               std::to_string(stale_reads) +
               " readings of a command buffer's old timestamps");
    FreeBuffer(&source);
    FreeBuffer(&target);
  }
  decoder.reset();
  built.reset();

  const bool system_memory = std::any_of(
      memory_properties.memoryTypes,
      memory_properties.memoryTypes + memory_properties.memoryTypeCount,
      [](const VkMemoryType& type) {
        return (type.propertyFlags & (VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |
                                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) ==
               VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
      });
  if (!system_memory) {
    std::printf("     every memory type of this GPU is its own memory: "
                "staging without video memory not tested\n");
    return;
  }
  VulkanEtc2Emulation emulation;
  emulation.RegisterDevice(device, physical, true, memory_properties,
                           NoVideoMemoryDeviceProc, &properties.limits,
                           families.data(),
                           static_cast<std::uint32_t>(families.size()), true);
  for (const Queue& queue : queues) {
    emulation.RegisterQueue(device, queue.queue, queue.family);
  }
  emulation.WaitForEncoder(device);
  std::uint32_t eligible = 0;
  std::uint32_t total = 0;
  const bool ok =
      EmulatedSet(emulation, queues[0], true, &eligible, &total, true);
  Result(ok && eligible == total,
         "emulated uploads stored as BC when no video memory is left, "
         "source memory hidden from the CPU path: " +
             std::to_string(total) +
             " uploads still encoded on the GPU, images read back match the "
             "CPU encoder");
  emulation.DestroyDevice(device);
  emulation.ForgetDevice(device);
}

VkPhysicalDeviceType fake_type = VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
std::uint32_t fake_vendor = 0x10de;
std::uint32_t fake_device = 0;
std::uint32_t fake_driver = 1;
std::uint64_t fake_heap_mib = 1024;
PFN_vkCreateShaderModule real_create_shader_module = nullptr;
PFN_vkQueueWaitIdle real_queue_wait_idle = nullptr;
PFN_vkWaitForFences real_wait_for_fences = nullptr;
VkResult encoder_shader_result = VK_SUCCESS;
constexpr int kDied = 86;

enum class Fault {
  kNone,
  kLoseBeforeCheck,
  kLoseCheck,
  kDieInBuild,
  kDieInCheck,
  kHostStaging,
  kHostBlocks,
  kNoVideoMemory
};
Fault fault = Fault::kNone;
bool lost = false;

void SetEnv(const char* name, const char* value) {
#if defined(_WIN32)
  _putenv_s(name, value);
#else
  setenv(name, value, 1);
#endif
}

VKAPI_ATTR void VKAPI_CALL FakeFeatures(VkPhysicalDevice,
                                        VkPhysicalDeviceFeatures* features) {
  *features = VkPhysicalDeviceFeatures{};
  features->textureCompressionBC = VK_TRUE;
}

VKAPI_ATTR void VKAPI_CALL FakeProperties(VkPhysicalDevice,
                                          VkPhysicalDeviceProperties* out) {
  *out = properties;
  out->deviceType = fake_type;
  out->vendorID = fake_vendor;
  out->deviceID = fake_device;
  out->driverVersion = fake_driver;
}

VKAPI_ATTR void VKAPI_CALL FakeMemory(VkPhysicalDevice,
                                      VkPhysicalDeviceMemoryProperties* out) {
  *out = VkPhysicalDeviceMemoryProperties{};
  out->memoryHeapCount = 2;
  out->memoryHeaps[0] = {VkDeviceSize{fake_heap_mib} << 20,
                         VK_MEMORY_HEAP_DEVICE_LOCAL_BIT};
  out->memoryHeaps[1] = {VkDeviceSize{16384} << 20, 0};
}

VKAPI_ATTR VkResult VKAPI_CALL FaultyShaderModule(
    VkDevice owner, const VkShaderModuleCreateInfo* info,
    const VkAllocationCallbacks* allocator, VkShaderModule* module) {
  if (info->codeSize == sizeof(kEtc2BcEncodeShader)) {
    if (fault == Fault::kDieInBuild) {
      std::_Exit(kDied);
    }
    if (encoder_shader_result != VK_SUCCESS) {
      return encoder_shader_result;
    }
  }
  return real_create_shader_module(owner, info, allocator, module);
}

VKAPI_ATTR VkResult VKAPI_CALL FaultyQueueWaitIdle(VkQueue queue) {
  const VkResult result = real_queue_wait_idle(queue);
  return fault == Fault::kLoseBeforeCheck ? VK_ERROR_DEVICE_LOST : result;
}

VKAPI_ATTR VkResult VKAPI_CALL FaultyWaitForFences(VkDevice owner,
                                                   std::uint32_t count,
                                                   const VkFence* fences,
                                                   VkBool32 all,
                                                   std::uint64_t timeout) {
  const VkResult result =
      real_wait_for_fences(owner, count, fences, all, timeout);
  if ((fault == Fault::kLoseBeforeCheck || fault == Fault::kLoseCheck) &&
      !lost) {
    lost = true;
    return VK_ERROR_DEVICE_LOST;
  }
  return result;
}

VKAPI_ATTR VkResult VKAPI_CALL FaultySubmit(VkQueue queue, std::uint32_t count,
                                            const VkSubmitInfo* submits,
                                            VkFence fence) {
  if (fault == Fault::kDieInCheck) {
    std::_Exit(kDied);
  }
  return real_submit(queue, count, submits, fence);
}

VKAPI_ATTR VkResult VKAPI_CALL FaultyAllocate(
    VkDevice owner, const VkMemoryAllocateInfo* info,
    const VkAllocationCallbacks* allocator, VkDeviceMemory* memory) {
  const bool local =
      (memory_properties.memoryTypes[info->memoryTypeIndex].propertyFlags &
       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0;
  const bool big = info->allocationSize > (VkDeviceSize{1} << 20);
  if (local && ((fault == Fault::kHostStaging && big) ||
                (fault == Fault::kHostBlocks && !big) ||
                fault == Fault::kNoVideoMemory)) {
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
  }
  return real_allocate(owner, info, allocator, memory);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL RecordDeviceProc(VkDevice owner,
                                                          const char* name) {
  const std::pair<const char*, PFN_vkVoidFunction> kHooks[] = {
      {"vkGetQueryPoolResults",
       reinterpret_cast<PFN_vkVoidFunction>(FakedQueryResults)},
      {"vkCreateShaderModule",
       reinterpret_cast<PFN_vkVoidFunction>(FaultyShaderModule)},
      {"vkQueueWaitIdle",
       reinterpret_cast<PFN_vkVoidFunction>(FaultyQueueWaitIdle)},
      {"vkWaitForFences",
       reinterpret_cast<PFN_vkVoidFunction>(FaultyWaitForFences)},
      {"vkQueueSubmit", reinterpret_cast<PFN_vkVoidFunction>(FaultySubmit)},
      {"vkAllocateMemory",
       reinterpret_cast<PFN_vkVoidFunction>(FaultyAllocate)},
  };
  for (const auto& [hooked, hook] : kHooks) {
    if (std::strcmp(name, hooked) == 0) {
      return hook;
    }
  }
  return real_device_proc(owner, name);
}

void HookRecord(PFN_vkGetDeviceProcAddr gdpa) {
  real_device_proc = gdpa;
  real_submit = vk.QueueSubmit;
  real_allocate = vk.AllocateMemory;
  real_query_results = reinterpret_cast<PFN_vkGetQueryPoolResults>(
      gdpa(device, "vkGetQueryPoolResults"));
  real_create_shader_module = reinterpret_cast<PFN_vkCreateShaderModule>(
      gdpa(device, "vkCreateShaderModule"));
  real_queue_wait_idle =
      reinterpret_cast<PFN_vkQueueWaitIdle>(gdpa(device, "vkQueueWaitIdle"));
  real_wait_for_fences =
      reinterpret_cast<PFN_vkWaitForFences>(gdpa(device, "vkWaitForFences"));
  const std::uint32_t bits = families[queues[0].family].timestampValidBits;
  faked_mask = bits >= 64 ? ~std::uint64_t{0} : (std::uint64_t{1} << bits) - 1;
}

void UploadBlank(VulkanEtc2Emulation& emulation, Queue& queue, int count) {
  VkImageCreateInfo image_info{};
  image_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
  image_info.imageType = VK_IMAGE_TYPE_2D;
  image_info.format = VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK;
  image_info.extent = {2048, 2048, 1};
  image_info.mipLevels = 1;
  image_info.arrayLayers = 1;
  image_info.samples = VK_SAMPLE_COUNT_1_BIT;
  image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
  image_info.usage =
      VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
  image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  VkImage image = VK_NULL_HANDLE;
  emulation.CreateImage(device, &image_info, nullptr, &image);
  VkMemoryRequirements requirements{};
  vk.GetImageMemoryRequirements(device, image, &requirements);
  VkMemoryAllocateInfo allocate{};
  allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  allocate.allocationSize = requirements.size;
  allocate.memoryTypeIndex = MemoryType(requirements.memoryTypeBits,
                                        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  VkDeviceMemory image_memory = VK_NULL_HANDLE;
  vk.AllocateMemory(device, &allocate, nullptr, &image_memory);
  vk.BindImageMemory(device, image, image_memory, 0);
  Buffer source = MakeBuffer(VkDeviceSize{2} << 20,
                             VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &emulation);
  std::memset(source.data, 0, source.size);
  VkBufferImageCopy region{};
  region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.imageExtent = {2048, 2048, 1};
  VkImageMemoryBarrier barrier{};
  barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image = image;
  barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  for (int upload = 0; upload < count; ++upload) {
    Begin(queue);
    vk.CmdPipelineBarrier(queue.command, VK_PIPELINE_STAGE_TRANSFER_BIT,
                          VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                          nullptr, 1, &barrier);
    emulation.CmdCopyBufferToImage(device, queue.command, source.buffer, image,
                                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                                   &region);
    vk.EndCommandBuffer(queue.command);
    emulation.PrepareSubmit(queue.queue, &queue.command, 1);
    SubmitAndWait(queue);
    emulation.ReleaseCommandBuffer(queue.command);
  }
  FreeBuffer(&source, &emulation);
  emulation.DestroyImage(device, image, nullptr);
  vk.FreeMemory(device, image_memory, nullptr);
}

bool AutomaticSession(int uploads, double pass_ms, std::string* log,
                      EtcToBcEncoder reference = EncodeEtcImageToBc) {
  const char* kCapture = "etc2gpu_test_record_stderr.txt";
  int saved = -1;
  std::FILE* capture = CaptureStderr(kCapture, &saved);
  bool bc = false;
  lost = false;
  {
    VulkanEtc2Emulation emulation;
    bc = emulation.PhysicalDeviceStoresBc(physical, FakeFeatures,
                                          FakeProperties, FakeMemory);
    if (bc && uploads >= 0) {
      faked_ticks = pass_ms > 0 ? static_cast<std::uint64_t>(
                                      pass_ms * 1e6 /
                                      properties.limits.timestampPeriod)
                                : 0;
      emulation.RegisterDevice(
          device, physical, true, memory_properties, RecordDeviceProc,
          &properties.limits, families.data(),
          static_cast<std::uint32_t>(families.size()), true, reference);
      for (const Queue& queue : queues) {
        emulation.RegisterQueue(device, queue.queue, queue.family);
      }
      emulation.WaitForEncoder(device);
      UploadBlank(emulation, queues[0], uploads);
      emulation.DestroyDevice(device);
      emulation.ForgetDevice(device);
      faked_ticks = 0;
    }
  }
  *log = Captured(capture, saved, kCapture);
  return bc;
}

bool Has(const std::string& text, const char* part) {
  return text.find(part) != std::string::npos;
}

int RunSession(const char* which) {
  char gpu[2][16];
  std::snprintf(gpu[0], sizeof(gpu[0]), "%x", fake_device);
  std::snprintf(gpu[1], sizeof(gpu[1]), "%x", fake_driver);
  std::fflush(stdout);
  std::fflush(stderr);
#if defined(_WIN32)
  char self[MAX_PATH] = {};
  GetModuleFileNameA(nullptr, self, MAX_PATH);
  const std::string quoted = std::string("\"") + self + "\"";
  return static_cast<int>(_spawnl(_P_WAIT, self, quoted.c_str(), "session",
                                  which, gpu[0], gpu[1], nullptr));
#else
  char self[4096] = {};
  char* arguments[] = {self, const_cast<char*>("session"),
                       const_cast<char*>(which), gpu[0], gpu[1], nullptr};
  pid_t child = -1;
  int status = 0;
  if (readlink("/proc/self/exe", self, sizeof(self) - 1) <= 0 ||
      posix_spawn(&child, self, nullptr, nullptr, arguments, environ) != 0 ||
      waitpid(child, &status, 0) != child) {
    return -1;
  }
  return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
}

std::vector<std::string> Facts(const std::string& path, std::uint32_t gpu) {
  char prefix[16];
  std::snprintf(prefix, sizeof(prefix), "%04x:%04x ", fake_vendor, gpu);
  std::vector<std::string> facts;
  if (std::FILE* file = std::fopen(path.c_str(), "r")) {
    char line[256];
    while (std::fgets(line, sizeof(line), file) != nullptr) {
      const std::string text(line, std::strcspn(line, "\r\n"));
      const std::size_t driver = text.find(' ');
      const std::size_t identity = text.find(' ', driver + 1);
      const std::size_t fact = text.find(' ', identity + 1);
      if (text.rfind(prefix, 0) == 0 && fact != std::string::npos) {
        facts.push_back(text.substr(fact + 1));
      }
    }
    std::fclose(file);
  }
  return facts;
}

unsigned long long Took(const std::string& text) {
  const std::string kTook = "its BC encoder took ";
  const std::size_t at = text.rfind(kTook);
  return at == std::string::npos
             ? 0
             : std::strtoull(text.c_str() + at + kTook.size(), nullptr, 10);
}

std::string Identity(const std::string& path, std::uint32_t gpu) {
  char prefix[16];
  std::snprintf(prefix, sizeof(prefix), "%04x:%04x ", fake_vendor, gpu);
  std::string identity;
  if (std::FILE* file = std::fopen(path.c_str(), "r")) {
    char line[256];
    while (identity.empty() && std::fgets(line, sizeof(line), file) != nullptr) {
      const std::string text(line);
      if (text.rfind(prefix, 0) == 0) {
        const std::size_t start = text.find(' ', text.find(' ') + 1) + 1;
        identity = text.substr(start, text.find(' ', start) - start);
      }
    }
    std::fclose(file);
  }
  return identity;
}

void RecordTests(PFN_vkGetDeviceProcAddr gdpa) {
  const char* kFolder = "etc2gpu_test_cache";
  const std::string path = std::string(kFolder) + "/bc-encoder.txt";
#if defined(_WIN32)
  CreateDirectoryA(kFolder, nullptr);
#else
  mkdir(kFolder, 0755);
#endif
  SetEnv("BLOX7_VULKAN_SHADER_CACHE_HOST_PATH",
         "etc2gpu_test_cache/shadercachevk.bin");
  std::remove(path.c_str());
  HookRecord(gdpa);
  std::string log;
  std::string next;
  using Lines = std::vector<std::string>;

  fake_device = 0xa001;
  const bool good = AutomaticSession(1, 0, &log);
  const bool good_next = AutomaticSession(-1, 0, &next);
  const bool good_again = AutomaticSession(1, 0, &log);
  Result(good && good_next && good_again &&
             Has(next, "ETC2 is stored as BC\n") &&
             Facts(path, 0xa001) == Lines{"build started", "build ended",
                                          "check started", "checked"},
         "an encoder that builds and passes its check is written down once "
         "per GPU, driver and encoder, then nothing more");

  const bool doubted = AutomaticSession(1, 0, &log, OneBitOff);
  const bool doubted_next = AutomaticSession(-1, 0, &next);
  Result(doubted && !doubted_next &&
             Has(log,
                 "Textures on automatic are decoded on this GPU from the "
                 "next start: its BC encoder gave other blocks than the CPU "
                 "encoder") &&
             Has(next,
                 "ETC2 is decoded: with this driver its BC encoder gave "
                 "other blocks than the CPU encoder") &&
             Facts(path, 0xa001).size() == 5,
         "an encoder that passed its check before and now gives other blocks "
         "than the CPU encoder decodes from the next start");

  fake_device = 0xb001;
  encoder_shader_result = VK_ERROR_UNKNOWN;
  const bool unbuilt = AutomaticSession(0, 0, &log);
  encoder_shader_result = VK_SUCCESS;
  const bool unbuilt_next = AutomaticSession(-1, 0, &next);
  Result(unbuilt && !unbuilt_next &&
             Has(next,
                 "ETC2 is decoded: with this driver its BC encoder could not "
                 "be built") &&
             Facts(path, 0xb001) ==
                 Lines{"build started",
                       "decoded its BC encoder could not be built"},
         "a driver that refuses to build the encoder decodes from the next "
         "start");

  fake_device = 0xb002;
  encoder_shader_result = VK_ERROR_OUT_OF_HOST_MEMORY;
  const bool starved = AutomaticSession(0, 0, &log);
  encoder_shader_result = VK_SUCCESS;
  const bool starved_next = AutomaticSession(-1, 0, &next);
  Result(starved && starved_next && Has(log, "BC encoder could not be built") &&
             Facts(path, 0xb002) == Lines{"build started", "build ended"},
         "an encoder build that runs out of memory is not held against the "
         "GPU: BC is tried again at the next start");

  fake_device = 0xc001;
  fault = Fault::kLoseCheck;
  const bool lost_once = AutomaticSession(1, 0, &log);
  fault = Fault::kNone;
  const bool lost_once_next = AutomaticSession(-1, 0, &next);
  const bool unchecked = Has(log, "BC encoder could not be checked");
  fault = Fault::kLoseCheck;
  AutomaticSession(1, 0, &log);
  fault = Fault::kNone;
  const bool lost_twice_next = AutomaticSession(-1, 0, &next);
  Result(lost_once && lost_once_next && unchecked && !lost_twice_next &&
             Has(next,
                 "ETC2 is decoded: with this driver its BC encoder did not "
                 "finish building or checking 2 times"),
         "a GPU lost during the encoder's check in two sessions decodes from "
         "the next start, after one it still stores BC");

  fake_device = 0xc002;
  fault = Fault::kLoseBeforeCheck;
  AutomaticSession(1, 0, &log);
  AutomaticSession(1, 0, &log);
  fault = Fault::kNone;
  const bool lost_before_next = AutomaticSession(-1, 0, &next);
  Result(lost_before_next &&
             Facts(path, 0xc002) == Lines{"build started", "build ended",
                                          "build started", "build ended"},
         "a GPU lost before the encoder's check starts is not held against "
         "the encoder");

  const struct {
    std::uint32_t gpu;
    const char* which;
    Lines facts;
  } kDeaths[] = {
      {0xd001, "die-in-build", {"build started", "build started"}},
      {0xd002, "die-in-check",
       {"build started", "build ended", "check started", "build started",
        "build ended", "check started"}},
  };
  for (const auto& death : kDeaths) {
    fake_device = death.gpu;
    const int first = RunSession(death.which);
    const bool first_next = AutomaticSession(-1, 0, &next);
    const int second = RunSession(death.which);
    const bool second_next = AutomaticSession(-1, 0, &next);
    Result(first == kDied && second == kDied && first_next && !second_next &&
               Has(next, "did not finish building or checking 2 times") &&
               Facts(path, death.gpu) == death.facts,
           std::string("a process that ends inside the encoder's ") +
               (death.gpu == 0xd001 ? "build" : "check") +
               " in two sessions decodes from the next start (exit codes " +
               std::to_string(first) + ", " + std::to_string(second) + ")");
  }

  fake_device = 0xd003;
  const int compressed = RunSession("compressed");
  Result(compressed == 0 && Facts(path, 0xd003).empty(),
         "textures on compressed write nothing down and say nothing about "
         "automatic (exit code " +
             std::to_string(compressed) + ")");

  const std::string identity = Identity(path, 0xa001);
  char other[16];
  std::snprintf(other, sizeof(other), "%08lx",
                std::strtoul(identity.c_str(), nullptr, 16) ^ 1);
  if (std::FILE* file = std::fopen(path.c_str(), "a")) {
    std::fprintf(file,
                 "10de:e001 00000001 %s decoded its BC encoder gave other "
                 "blocks than the CPU encoder\n"
                 "10de:e002 00000001 %s decoded its BC encoder gave other "
                 "blocks than the CPU encoder\n",
                 identity.c_str(), other);
    std::fclose(file);
  }
  fake_device = 0xe001;
  const bool same_encoder = AutomaticSession(-1, 0, &log);
  fake_device = 0xe002;
  const bool other_encoder = AutomaticSession(-1, 0, &next);
  Result(identity.size() == 8 && !same_encoder && other_encoder &&
             Has(next, "ETC2 is stored as BC\n"),
         "a line written for another encoder (" + std::string(other) +
             " instead of " + identity + ") is ignored, one for this encoder "
             "is not");

  if (std::FILE* file = std::fopen(path.c_str(), "a")) {
    std::fprintf(file,
                 "10de:f006 00000001 %s took 128 ns per block\n"
                 "10de:f007 00000001 %s took 127 ns per block\n",
                 identity.c_str(), identity.c_str());
    std::fclose(file);
  }
  fake_device = 0xf006;
  const bool over = AutomaticSession(-1, 0, &log);
  fake_device = 0xf007;
  const bool under = AutomaticSession(-1, 0, &next);
  Result(!over && under &&
             Has(log,
                 "ETC2 is decoded: with this driver its BC encoder took 128 "
                 "ns per block, the budget is 127") &&
             Has(next,
                 "ETC2 is stored as BC: with this driver its BC encoder took "
                 "127 ns per block, the budget is 127"),
         "a kept speed is weighed against the budget when it is read: 128 ns "
         "per block decodes, 127 stores BC");

  const std::uint32_t bits = families[queues[0].family].timestampValidBits;
  if (bits == 0) {
    std::printf("     this queue writes no timestamps: the speed of the BC "
                "encoder not tested\n");
  } else {
    fake_device = 0xf001;
    fake_driver = 1;
    const bool slow = AutomaticSession(32, 17, &log);
    const bool slow_next = AutomaticSession(-1, 0, &next);
    const unsigned long long slow_took = Took(log);
    Result(slow && !slow_next && slow_took > 127 &&
               Has(log,
                   "Textures on automatic are decoded on this GPU from the "
                   "next start: its BC encoder took") &&
               Has(next, ("ETC2 is decoded: with this driver its BC encoder "
                          "took " +
                          std::to_string(slow_took) + " ns per block")
                             .c_str()),
           "a GPU that needs 17 ms for a full 1 MiB encode pass (" +
               std::to_string(slow_took) +
               " ns per block, more than a 60 Hz frame) stores BC, then "
               "decodes from the next start");
    fake_driver = 2;
    const bool fast = AutomaticSession(34, 16, &log);
    const bool fast_next = AutomaticSession(-1, 0, &next);
    const unsigned long long fast_took = Took(log);
    Result(fast && fast_next && fast_took != 0 && fast_took <= 127 &&
               Has(log, "Textures on automatic stay BC on this GPU: its BC "
                        "encoder took") &&
               Has(next, "ETC2 is stored as BC: with this driver its BC "
                         "encoder took"),
           "after a driver update the GPU is timed again; at 16 ms a pass (" +
               std::to_string(fast_took) + " ns per block) it keeps BC");
    const bool judged = AutomaticSession(32, 17, &log);
    const bool judged_next = AutomaticSession(-1, 0, &next);
    const Lines timed = Facts(path, 0xf001);
    Result(judged && judged_next &&
               !Has(log, "Textures on automatic stay BC on this GPU") &&
               !Has(log, "are decoded on this GPU from the next start") &&
               Has(next, ("ETC2 is stored as BC: with this driver its BC "
                          "encoder took " +
                          std::to_string(fast_took) + " ns per block")
                             .c_str()) &&
               std::count_if(timed.begin(), timed.end(),
                             [](const std::string& fact) {
                               return fact.rfind("took ", 0) == 0;
                             }) == 2,
           "a GPU, driver and encoder are timed once: a later slow session "
           "writes nothing");
    AutomaticSession(1, 0, &log, OneBitOff);
    const bool doubted_next = AutomaticSession(-1, 0, &next);
    Result(!doubted_next &&
               Has(next, "ETC2 is decoded: with this driver its BC encoder "
                         "gave other blocks than the CPU encoder"),
           "a GPU timed within the budget whose encoder then gives other "
           "blocks than the CPU encoder decodes from the next start");

    const bool system_memory = std::any_of(
        memory_properties.memoryTypes,
        memory_properties.memoryTypes + memory_properties.memoryTypeCount,
        [](const VkMemoryType& type) {
          return (type.propertyFlags & (VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |
                                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) ==
                 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
        });
    const struct {
      std::uint32_t gpu;
      const char* which;
      const char* what;
    } kAway[] = {
        {0xf002, "host-staging",
         "into staging in system memory (video memory full)"},
        {0xf003, "host-blocks", "from blocks in system memory"},
        {0xf004, "no-video-memory", "with no video memory left"},
    };
    for (const auto& away : kAway) {
      if (!system_memory) {
        std::printf("     every memory type of this GPU is its own memory: "
                    "encodes %s not tested\n",
                    away.what);
        continue;
      }
      fake_device = away.gpu;
      fake_driver = 1;
      const int stored = RunSession(away.which);
      const bool stored_next = AutomaticSession(-1, 0, &next);
      const Lines facts = Facts(path, away.gpu);
      Result(stored == 0 && stored_next && Has(next, "ETC2 is stored as BC\n") &&
                 std::none_of(facts.begin(), facts.end(),
                              [](const std::string& fact) {
                                return fact.rfind("took ", 0) == 0;
                              }),
             std::string("slow encodes ") + away.what +
                 " are timed but not held against the encoder (exit code " +
                 std::to_string(stored) + ")");
    }
  }

  std::remove(path.c_str());
#if defined(_WIN32)
  RemoveDirectoryA(kFolder);
#else
  rmdir(kFolder);
#endif
}

PFN_vkFreeMemory real_free = nullptr;
PFN_vkGetFenceStatus real_fence_status = nullptr;
std::mutex budget_mutex;
std::map<VkDeviceMemory, VkDeviceSize> budget_live;
VkDeviceSize budget_used = 0;
VkDeviceSize budget = UINT64_MAX;
bool fence_watched = false;
VkFence budget_fence = VK_NULL_HANDLE;
std::uint32_t early_frees = 0;

VKAPI_ATTR VkResult VKAPI_CALL BudgetAllocate(
    VkDevice owner, const VkMemoryAllocateInfo* info,
    const VkAllocationCallbacks* allocator, VkDeviceMemory* memory) {
  std::lock_guard<std::mutex> lock(budget_mutex);
  if (info->allocationSize > budget ||
      budget_used > budget - info->allocationSize) {
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
  }
  const VkResult result = real_allocate(owner, info, allocator, memory);
  if (result == VK_SUCCESS) {
    budget_live[*memory] = info->allocationSize;
    budget_used += info->allocationSize;
  }
  return result;
}

VKAPI_ATTR void VKAPI_CALL BudgetFree(VkDevice owner, VkDeviceMemory memory,
                                      const VkAllocationCallbacks* allocator) {
  std::lock_guard<std::mutex> lock(budget_mutex);
  if (const auto live = budget_live.find(memory); live != budget_live.end()) {
    budget_used -= live->second;
    budget_live.erase(live);
    early_frees += budget_fence != VK_NULL_HANDLE &&
                   real_fence_status(owner, budget_fence) != VK_SUCCESS;
  }
  real_free(owner, memory, allocator);
}

VKAPI_ATTR VkResult VKAPI_CALL BudgetSubmit(VkQueue queue, std::uint32_t count,
                                            const VkSubmitInfo* submits,
                                            VkFence fence) {
  budget_fence = fence_watched ? fence : VK_NULL_HANDLE;
  return real_submit(queue, count, submits, fence);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL BudgetDeviceProc(VkDevice owner,
                                                          const char* name) {
  return std::strcmp(name, "vkAllocateMemory") == 0
             ? reinterpret_cast<PFN_vkVoidFunction>(BudgetAllocate)
         : std::strcmp(name, "vkFreeMemory") == 0
             ? reinterpret_cast<PFN_vkVoidFunction>(BudgetFree)
         : std::strcmp(name, "vkQueueSubmit") == 0
             ? reinterpret_cast<PFN_vkVoidFunction>(BudgetSubmit)
             : real_device_proc(owner, name);
}

void HookBudget(PFN_vkGetDeviceProcAddr gdpa) {
  HookRecord(gdpa);
  real_free = vk.FreeMemory;
  real_fence_status = reinterpret_cast<PFN_vkGetFenceStatus>(
      gdpa(device, "vkGetFenceStatus"));
}

void DecoderReleaseTests() {
  std::unique_ptr<Etc2GpuDecoder> decoder = Etc2GpuDecoder::Create(
      device, properties.limits, memory_properties, families.data(),
      static_cast<std::uint32_t>(families.size()), BudgetDeviceProc);
  if (decoder == nullptr) {
    Result(false, "no decoder to take memory back from");
    return;
  }
  Options quiet;
  quiet.quiet = true;
  Spec spec;
  spec.format = EtcFormat::kEtc2Rgba8;
  spec.width = 2048;
  spec.height = 2048;
  const bool before = Run("", *decoder, queues[0], {spec}, quiet);
  const VkDeviceSize held = budget_used;
  const VkDeviceSize released = decoder->ReleaseIdleMemory();
  const bool empty = budget_used == 0 && decoder->ReleaseIdleMemory() == 0;
  const bool after = Run("", *decoder, queues[0], {spec}, quiet);
  Result(before && after && empty && released != 0 && released <= held,
         "a decoder gives its " + std::to_string(released >> 10) +
             " KB of idle buffers back once and decodes again afterwards");

  Buffer source =
      MakeBuffer(VkDeviceSize{4} << 20, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
  FillRandom(source.data, source.size);
  Buffer target =
      MakeBuffer(VkDeviceSize{16} << 20, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                 nullptr, true);
  Etc2GpuUpload upload;
  upload.format = EtcFormat::kEtc2Rgba8;
  upload.source = source.buffer;
  upload.source_row_stride = 512 * 16;
  upload.source_layer_stride = upload.source_row_stride * 512;
  upload.target = target.buffer;
  upload.width = 2048;
  upload.height = 2048;
  bool queued = true;
  std::uint32_t busy = 0;
  std::uint32_t late = 0;
  fence_watched = true;
  for (int round = 0; round < 50; ++round) {
    queued = decoder->Decode(queues[0].queue, queues[0].family, &upload, 1) &&
             queued;
    busy += real_fence_status(device, budget_fence) != VK_SUCCESS;
    if (decoder->ReleaseIdleMemory() == 0) {
      ++late;
      vk.QueueWaitIdle(queues[0].queue);
      queued = decoder->ReleaseIdleMemory() != 0 && queued;
    }
    queued = budget_used == 0 && queued;
  }
  vk.QueueWaitIdle(queues[0].queue);
  Result(queued && early_frees == 0,
         "buffers of a decode still on the GPU are given back only once it is "
         "done: 50 decodes, " +
             std::to_string(busy) + " still running when asked, " +
             std::to_string(late) + " for longer than the wait");
  FreeBuffer(&source);
  FreeBuffer(&target);

  std::atomic<bool> stop{false};
  std::uint32_t taken = 0;
  std::thread other([&decoder, &stop, &taken] {
    while (!stop.load(std::memory_order_relaxed)) {
      taken += decoder->ReleaseIdleMemory() != 0;
    }
  });
  bool raced = true;
  for (int round = 0; round < 300; ++round) {
    spec.format = kFormats[Below(3)];
    spec.width = 4 * (1 + Below(128));
    spec.height = 4 * (1 + Below(128));
    raced = Run("", *decoder, queues[0], {spec}, quiet) && raced;
  }
  stop.store(true, std::memory_order_relaxed);
  other.join();
  Result(raced && early_frees == 0 && taken != 0,
         "300 decodes while another thread takes idle buffers away match the "
         "CPU decode: buffers taken " +
             std::to_string(taken) + " times");
  fence_watched = false;
  budget_fence = VK_NULL_HANDLE;
  decoder.reset();
  Result(budget_used == 0, "the decoder leaves no memory behind");
}

struct Refused {
  bool stored = false;
  VkDeviceSize idle = 0;
  VkResult fits = VK_ERROR_UNKNOWN;
  VkDeviceSize kept = 0;
  VkResult too_big = VK_ERROR_UNKNOWN;
  bool staged = false;
  VkDeviceSize leaked = 0;
  std::string log;
};

Refused RefusedSession(bool emulated) {
  constexpr VkDeviceSize kMebibyte = VkDeviceSize{1} << 20;
  Refused out;
  const char* kCapture = "etc2gpu_test_refused_stderr.txt";
  int saved = -1;
  std::FILE* capture = CaptureStderr(kCapture, &saved);
  budget = UINT64_MAX;
  {
    VulkanEtc2Emulation emulation;
    out.stored =
        emulated && emulation.PhysicalDeviceStoresBc(
                        physical, FakeFeatures, FakeProperties, FakeMemory);
    emulation.RegisterDevice(
        device, physical, emulated, memory_properties, BudgetDeviceProc,
        &properties.limits, families.data(),
        static_cast<std::uint32_t>(families.size()), out.stored);
    for (const Queue& queue : queues) {
      emulation.RegisterQueue(device, queue.queue, queue.family);
    }
    emulation.WaitForEncoder(device);
    if (emulated) {
      UploadBlank(emulation, queues[0], 1);
    }
    out.idle = budget_used;
    VkMemoryAllocateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    info.allocationSize = 2 * kMebibyte;
    info.memoryTypeIndex =
        MemoryType(UINT32_MAX, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkDeviceMemory memory = VK_NULL_HANDLE;
    budget = out.idle + kMebibyte;
    out.fits = emulation.AllocateMemory(device, &info, nullptr, &memory);
    out.kept = budget_used;
    if (out.fits == VK_SUCCESS) {
      emulation.FreeMemory(device, memory, nullptr);
    }
    info.allocationSize = 256 * kMebibyte;
    out.too_big = emulation.AllocateMemory(device, &info, nullptr, &memory);
    if (emulated) {
      constexpr VkFormat kRgba = VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK;
      std::uint32_t eligible = 0;
      std::uint32_t total = 0;
      budget = UINT64_MAX;
      out.staged = EmulatedUpload(emulation, queues[0], kRgba,
                                  {512, 512, 9, 1, 0, 0, 0}, true, false, true,
                                  &eligible, &total, out.stored);
      budget = 33 * kMebibyte;
      out.staged = EmulatedUpload(emulation, queues[0], kRgba,
                                  {4096, 2048, 1, 1, 0, 0, 0}, true, false,
                                  false, &eligible, &total, out.stored) &&
                   out.staged;
      budget = 0;
      UploadBlank(emulation, queues[0], 1);
    }
    emulation.DestroyDevice(device);
    emulation.ForgetDevice(device);
    out.leaked = budget_used;
  }
  budget = UINT64_MAX;
  out.log = Captured(capture, saved, kCapture);
  return out;
}

std::size_t Count(const std::string& text, const std::string& part) {
  std::size_t count = 0;
  for (std::size_t at = text.find(part); at != std::string::npos;
       at = text.find(part, at + part.size())) {
    ++count;
  }
  return count;
}

std::string RefusedLine(VkDeviceSize refused,
                        std::optional<std::uint64_t> windows_left) {
  char line[160] = {};
  const int length =
      RefusedMemoryLine(line, sizeof(line), refused, windows_left);
  return static_cast<std::size_t>(length) == std::strlen(line) ? line
                                                               : "cut off";
}

void OutOfMemoryTests(PFN_vkGetDeviceProcAddr gdpa) {
  constexpr VkDeviceSize kTwoMebibytes = VkDeviceSize{2} << 20;
  Result(RefusedLine(kTwoMebibytes, 66) ==
                 "the graphics driver ran out of memory: it refused 2048 KB, "
                 "Windows has 66 MB left" &&
             RefusedLine(kTwoMebibytes, 65) ==
                 "Windows ran out of memory: it refused the graphics driver "
                 "2048 KB with 65 MB left" &&
             RefusedLine(kTwoMebibytes, std::nullopt) ==
                 "the graphics driver ran out of memory: it refused 2048 KB" &&
             RefusedLine(VkDeviceSize{1} << 48, 1ULL << 50) != "cut off" &&
             WindowsIsFull(VkDeviceSize{256} << 20, 319) &&
             !WindowsIsFull(VkDeviceSize{256} << 20, 320),
         "a refused allocation is Windows running out when it would leave "
         "under 64 MB, the graphics driver otherwise");

  HookBudget(gdpa);
  DecoderReleaseTests();

  const char* kFolder = "etc2gpu_test_cache";
  const std::string path = std::string(kFolder) + "/bc-encoder.txt";
#if defined(_WIN32)
  CreateDirectoryA(kFolder, nullptr);
#else
  mkdir(kFolder, 0755);
#endif
  SetEnv("BLOX7_VULKAN_SHADER_CACHE_HOST_PATH",
         "etc2gpu_test_cache/shadercachevk.bin");
  std::remove(path.c_str());
  using Lines = std::vector<std::string>;
  const std::string kNextStart =
      "textures are stored as BC from the next start";
  const std::string kRanOut = "ran out of memory";
  fake_heap_mib = 8192;
  fake_driver = 1;

  fake_device = 0x2001;
  const Refused first = RefusedSession(true);
  Result(!first.stored && first.idle > kEtc2StagingBlockBytes &&
             first.fits == VK_SUCCESS && first.kept == kTwoMebibytes &&
             Count(first.log, "the graphics driver refused 2048 KB, it fit ") ==
                 1,
         "an allocation the driver refuses fits once the " +
             std::to_string(first.idle >> 10) +
             " KB of idle upload memory are given back");
  Result(first.too_big == VK_ERROR_OUT_OF_DEVICE_MEMORY &&
             Count(first.log, "ran out of memory: it refused") != 0,
         "one that still does not fit fails with the driver's own error");
  Result(first.staged &&
             Count(first.log, "the graphics driver refused 32768 KB, it fit ") ==
                 1 &&
             Count(first.log, "could not allocate a host-visible staging "
                              "buffer") == 1,
         "an upload whose staging is refused goes through once idle memory is "
         "given back and its image matches the CPU decode, with no memory at "
         "all it is skipped");
  Result(first.leaked == 0, "a session full of refusals leaves no memory "
                            "behind");
  Result(Facts(path, 0x2001) == Lines{kRanOut} &&
             Count(first.log, kNextStart) != 0,
         "a GPU that runs out of memory is written down once per session");

  std::string log;
  std::string next;
  const bool after = AutomaticSession(-1, 0, &next);
  fake_driver = 2;
  const bool updated = AutomaticSession(-1, 0, &log);
  fake_device = 0x2002;
  const bool other = AutomaticSession(-1, 0, &log);
  Result(after && updated && !other &&
             Has(next, "with 8192 MB, ETC2 is stored as BC since this GPU ran "
                       "out of memory\n") &&
             Has(log, "ETC2 is decoded\n"),
         "it stores BC from the next start on, after a driver update too, "
         "while another GPU still decodes");

  fake_device = 0x2001;
  fake_driver = 1;
  const Refused second = RefusedSession(true);
  Result(second.stored && second.fits == VK_SUCCESS &&
             second.too_big == VK_ERROR_OUT_OF_DEVICE_MEMORY &&
             second.staged && second.leaked == 0 &&
             Count(second.log, kNextStart) == 0 &&
             Facts(path, 0x2001) ==
                 Lines{kRanOut, "build started", "build ended",
                       "check started", "checked"},
         "with textures stored as BC a refused allocation is retried the same "
         "way and nothing more is written down");

  const std::string identity = Identity(path, 0x2001);
  if (std::FILE* file = std::fopen(path.c_str(), "a")) {
    std::fprintf(file,
                 "10de:2003 00000001 %s ran out of memory\n"
                 "10de:2003 00000001 %s decoded its BC encoder gave other "
                 "blocks than the CPU encoder\n",
                 identity.c_str(), identity.c_str());
    std::fclose(file);
  }
  fake_device = 0x2003;
  const Refused doubted = RefusedSession(true);
  Result(identity.size() == 8 && !doubted.stored &&
             doubted.fits == VK_SUCCESS &&
             Has(doubted.log, "ETC2 is decoded: with this driver its BC "
                              "encoder gave other blocks") &&
             Count(doubted.log, kNextStart) == 0,
         "a GPU whose BC encoder gives other blocks keeps decoding after it "
         "ran out of memory");

  fake_device = 0x2004;
  const int decoded = RunSession("uncompressed");
  Result(decoded == 0 && Facts(path, 0x2004).empty(),
         "textures on uncompressed are retried the same way and write nothing "
         "down (exit code " +
             std::to_string(decoded) + ")");

  fake_device = 0x2005;
  const Refused native = RefusedSession(false);
  Result(native.idle == 0 && native.fits == VK_ERROR_OUT_OF_DEVICE_MEMORY &&
             native.leaked == 0 && Facts(path, 0x2005).empty(),
         "a GPU with ETC2 of its own gets the driver's error back");

  SetEnv("BLOX7_VULKAN_SHADER_CACHE_HOST_PATH",
         "etc2gpu_test_missing/shadercachevk.bin");
  fake_device = 0x2006;
  const Refused unwritten = RefusedSession(true);
  Result(unwritten.fits == VK_SUCCESS &&
             Has(unwritten.log,
                 "could not write etc2gpu_test_missing/bc-encoder.txt") &&
             Count(unwritten.log, kNextStart) == 0,
         "a record that cannot be written promises nothing for the next "
         "start");

  fake_heap_mib = 1024;
  std::remove(path.c_str());
#if defined(_WIN32)
  RemoveDirectoryA(kFolder);
#else
  rmdir(kFolder);
#endif
}

struct StorageCase {
  const char* what;
  VkPhysicalDeviceType type;
  std::vector<std::pair<std::uint64_t, VkMemoryHeapFlags>> heaps;
  bool bc;
  std::uint32_t vendor = 0x10de;
};

void StorageModeTests() {
  Result(Etc2StorageMode(nullptr) == Etc2Storage::kDecoded &&
             Etc2StorageMode("") == Etc2Storage::kDecoded &&
             Etc2StorageMode("decoded") == Etc2Storage::kDecoded &&
             Etc2StorageMode("BC") == Etc2Storage::kDecoded &&
             Etc2StorageMode("bc") == Etc2Storage::kBc &&
             Etc2StorageMode("auto") == Etc2Storage::kAutomatic,
         "BLOX7_ETC2_STORAGE: unset, empty, decoded and BC decode, bc stores "
         "BC, auto decides per GPU");
  constexpr VkMemoryHeapFlags kLocal = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
  constexpr VkPhysicalDeviceType kDiscrete =
      VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
  constexpr VkPhysicalDeviceType kIntegrated =
      VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
  constexpr std::uint32_t kAmd = 0x1002;
  constexpr std::uint32_t kIntel = 0x8086;
  const StorageCase cases[] = {
      {"discrete, 1024 MB and a 214 MB window", kDiscrete,
       {{1024, kLocal}, {16384, 0}, {214, kLocal}}, true},
      {"discrete, 512 MB", kDiscrete, {{512, kLocal}, {8192, 0}}, true},
      {"discrete, 768 MB and a 256 MB window", kDiscrete,
       {{768, kLocal}, {8192, 0}, {256, kLocal}}, true},
      {"discrete, 1536 MB", kDiscrete, {{1536, kLocal}, {8192, 0}}, true},
      {"discrete, 1537 MB", kDiscrete, {{1537, kLocal}, {8192, 0}}, true},
      {"discrete, 1792 MB and a 256 MB window", kDiscrete,
       {{1792, kLocal}, {8192, 0}, {256, kLocal}}, true},
      {"discrete, 2048 MB", kDiscrete, {{2048, kLocal}, {8192, 0}}, true},
      {"discrete, 3072 MB", kDiscrete, {{3072, kLocal}, {8192, 0}}, true},
      {"discrete AMD, 3840 MB and a 256 MB window", kDiscrete,
       {{3840, kLocal}, {16384, 0}, {256, kLocal}}, true, kAmd},
      {"discrete, 4096 MB and a 214 MB window", kDiscrete,
       {{4096, kLocal}, {16384, 0}, {214, kLocal}}, true},
      {"discrete, 4097 MB", kDiscrete, {{4097, kLocal}, {8192, 0}}, false},
      {"discrete, 6144 MB", kDiscrete, {{6144, kLocal}, {16384, 0}}, false},
      {"discrete AMD, 8176 MB in one window", kDiscrete,
       {{8176, kLocal}, {16384, 0}}, false, kAmd},
      {"discrete, 16303 MB and a 214 MB window", kDiscrete,
       {{16303, kLocal}, {32768, 0}, {214, kLocal}}, false},
      {"discrete, no device-local heap", kDiscrete, {{8192, 0}}, false},
      {"integrated AMD, 512 MB carve-out", kIntegrated,
       {{512, kLocal}, {8192, 0}}, true, kAmd},
      {"integrated AMD, 2048 MB carve-out", kIntegrated,
       {{2048, kLocal}, {14336, 0}}, true, kAmd},
      {"integrated AMD, 32768 MB shared", kIntegrated, {{32768, kLocal}},
       true, kAmd},
      {"integrated Intel, 512 MB carve-out", kIntegrated,
       {{512, kLocal}, {8192, 0}}, false, kIntel},
      {"integrated Intel, 32768 MB shared", kIntegrated, {{32768, kLocal}},
       false, kIntel},
      {"virtual, 1024 MB", VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU,
       {{1024, kLocal}}, false},
      {"virtual AMD, 1024 MB", VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU,
       {{1024, kLocal}}, false, kAmd},
      {"CPU, 1024 MB", VK_PHYSICAL_DEVICE_TYPE_CPU, {{1024, kLocal}}, false},
  };
  bool all = true;
  for (const StorageCase& test : cases) {
    VkPhysicalDeviceProperties device_properties{};
    device_properties.deviceType = test.type;
    device_properties.vendorID = test.vendor;
    VkPhysicalDeviceMemoryProperties memory{};
    for (const auto& [mib, flags] : test.heaps) {
      memory.memoryHeaps[memory.memoryHeapCount++] = {VkDeviceSize{mib} << 20,
                                                      flags};
    }
    const bool bc = Etc2AutomaticStoresBc(device_properties, memory);
    if (bc != test.bc) {
      std::printf("    %s: %s, expected %s\n", test.what,
                  bc ? "BC" : "decoded", test.bc ? "BC" : "decoded");
      all = false;
    }
  }
  Result(all, "automatic storage picks BC only on a discrete GPU with 4096 "
              "MB or less of its own memory and on an AMD integrated GPU: " +
                  std::to_string(std::size(cases)) + " cases");
  std::string apu_log;
  std::string card_log;
  fake_type = kIntegrated;
  fake_vendor = kAmd;
  fake_device = 0x15d8;
  fake_driver = 1;
  fake_heap_mib = 512;
  const bool apu = AutomaticSession(-1, 0, &apu_log);
  fake_type = kDiscrete;
  fake_vendor = 0x10de;
  fake_device = 0x1f82;
  fake_heap_mib = 4096;
  const bool card = AutomaticSession(-1, 0, &card_log);
  fake_heap_mib = 1024;
  Result(
      apu && card &&
          Has(apu_log, "is an AMD integrated GPU, ETC2 is stored as BC") &&
          Has(card_log, "is a discrete GPU with 4096 MB, ETC2 is stored as BC"),
      "the device setup stores BC on an AMD APU and on a 4 GB card and "
      "says why in the log");
  std::printf("     automatic storage on this GPU: %s (%llu MB, %s)\n",
              Etc2AutomaticStoresBc(properties, memory_properties) ? "BC"
                                                                   : "decoded",
              static_cast<unsigned long long>(
                  LargestDeviceLocalHeap(memory_properties) >> 20),
              properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU
                  ? "discrete"
                  : "not discrete");
}

struct PadCase {
  std::uint32_t row;
  std::uint32_t rows;
  std::uint32_t width;
  std::uint32_t height;
  std::uint32_t want_row;
  std::uint32_t want_rows;
  bool changed;
};

template <typename Region>
bool PadsLike(const CompressedBlock& block, const PadCase& test,
              Region region) {
  region.bufferRowLength = test.row;
  region.bufferImageHeight = test.rows;
  region.imageExtent = {test.width, test.height, 1};
  const bool changed = PadCompressedCopyRows(block, &region);
  return changed == test.changed && region.bufferRowLength == test.want_row &&
         region.bufferImageHeight == test.want_rows;
}

void CopyPaddingTests() {
  CompressedBlock block;
  const bool known =
      CompressedBlockExtent(VK_FORMAT_BC1_RGB_UNORM_BLOCK, &block) &&
      block.width == 4 && block.height == 4 &&
      CompressedBlockExtent(VK_FORMAT_EAC_R11G11_SNORM_BLOCK, &block) &&
      block.width == 4 && block.height == 4 &&
      CompressedBlockExtent(VK_FORMAT_ASTC_8x6_SRGB_BLOCK, &block) &&
      block.width == 8 && block.height == 6 &&
      CompressedBlockExtent(VK_FORMAT_ASTC_12x12_SFLOAT_BLOCK, &block) &&
      block.width == 12 && block.height == 12 &&
      !CompressedBlockExtent(VK_FORMAT_R8G8B8A8_UNORM, &block) &&
      !CompressedBlockExtent(VK_FORMAT_D32_SFLOAT, &block);
  Result(known, "block sizes: BC, ETC2/EAC and ASTC formats known, plain "
                "formats are not compressed");
  const CompressedBlock four{4, 4};
  const PadCase cases[] = {{0, 0, 585, 559, 588, 560, true},
                           {585, 0, 585, 559, 588, 560, true},
                           {0, 0, 512, 512, 0, 0, false},
                           {600, 0, 585, 512, 600, 0, false},
                           {0, 0, 2, 2, 4, 4, true},
                           {0, 0, 1, 9, 4, 12, true},
                           {0, 559, 512, 559, 512, 560, true}};
  bool all = true;
  for (const PadCase& test : cases) {
    VkBufferImageCopy2 second{};
    second.sType = VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2;
    if (!PadsLike(four, test, VkBufferImageCopy{}) ||
        !PadsLike(four, test, second)) {
      std::printf("    row %u rows %u extent %ux%u padded wrong\n", test.row,
                  test.rows, test.width, test.height);
      all = false;
    }
  }
  const PadCase astc{0, 0, 100, 50, 104, 54, true};
  all = all && PadsLike(CompressedBlock{8, 6}, astc, VkBufferImageCopy{});
  Result(all, "copy rows padded to whole blocks: a tight 585x559 copy reads "
              "588 texels per row, whole-block copies stay as they are");
}

bool PaddedUpload(VulkanEtc2Emulation& emulation, Queue& queue,
                  VkFormat format, std::uint32_t block_bytes,
                  std::uint32_t width, std::uint32_t height) {
  VkImageCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
  info.imageType = VK_IMAGE_TYPE_2D;
  info.format = format;
  info.extent = {width, height, 1};
  info.mipLevels = 1;
  info.arrayLayers = 1;
  info.samples = VK_SAMPLE_COUNT_1_BIT;
  info.tiling = VK_IMAGE_TILING_OPTIMAL;
  info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT |
               VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
  info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  VkImage image = VK_NULL_HANDLE;
  if (emulation.CreateImage(device, &info, nullptr, &image) != VK_SUCCESS) {
    return false;
  }
  VkMemoryRequirements requirements{};
  vk.GetImageMemoryRequirements(device, image, &requirements);
  VkMemoryAllocateInfo allocate{};
  allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  allocate.allocationSize = requirements.size;
  allocate.memoryTypeIndex = MemoryType(requirements.memoryTypeBits,
                                        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  VkDeviceMemory memory = VK_NULL_HANDLE;
  vk.AllocateMemory(device, &allocate, nullptr, &memory);
  vk.BindImageMemory(device, image, memory, 0);
  const std::uint32_t across = (width + 3) / 4;
  const std::uint32_t down = (height + 3) / 4;
  const std::size_t bytes =
      static_cast<std::size_t>(across) * down * block_bytes;
  Buffer source = MakeBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
  Buffer direct = MakeBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
  Buffer padded = MakeBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
  FillRandom(source.data, bytes);
  std::memset(direct.data, 0, bytes);
  std::memset(padded.data, 0, bytes);
  Begin(queue);
  MoveImage(queue.command, image, VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  VkBufferImageCopy region{};
  region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.imageExtent = {width, height, 1};
  emulation.CmdCopyBufferToImage(device, queue.command, source.buffer, image,
                                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                                 &region);
  MoveImage(queue.command, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  VkBufferImageCopy whole = region;
  whole.bufferRowLength = across * 4;
  whole.bufferImageHeight = down * 4;
  vk.CmdCopyImageToBuffer(queue.command, image,
                          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, direct.buffer,
                          1, &whole);
  emulation.CmdCopyImageToBuffer(device, queue.command, image,
                                 VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                 padded.buffer, 1, &region);
  HostBarrier(queue.command);
  vk.EndCommandBuffer(queue.command);
  bool ok = SubmitAndWait(queue);
  ok = ok && std::memcmp(direct.data, source.data, bytes) == 0 &&
       std::memcmp(padded.data, source.data, bytes) == 0;
  FreeBuffer(&source);
  FreeBuffer(&direct);
  FreeBuffer(&padded);
  emulation.DestroyImage(device, image, nullptr);
  vk.FreeMemory(device, memory, nullptr);
  return ok;
}

void PaddedUploadTests(PFN_vkGetDeviceProcAddr gdpa) {
  VulkanEtc2Emulation emulation;
  emulation.RegisterDevice(device, physical, false, memory_properties, gdpa);
  emulation.PadCompressedCopies(device);
  struct Kind {
    VkFormat format;
    std::uint32_t block_bytes;
    const char* name;
  };
  const Kind kinds[] = {{VK_FORMAT_BC1_RGB_UNORM_BLOCK, 8, "BC1"},
                        {VK_FORMAT_BC3_UNORM_BLOCK, 16, "BC3"},
                        {VK_FORMAT_BC7_UNORM_BLOCK, 16, "BC7"}};
  const std::uint32_t sizes[][2] = {{585, 559}, {150, 150}, {6, 6},
                                    {2, 9},     {13, 1},    {512, 256}};
  bool all = true;
  for (const Kind& kind : kinds) {
    for (const auto& size : sizes) {
      if (!PaddedUpload(emulation, queues[0], kind.format, kind.block_bytes,
                        size[0], size[1])) {
        std::printf("    %s %ux%u came back different\n", kind.name, size[0],
                    size[1]);
        all = false;
      }
    }
  }
  Result(all, "compressed copies with padded rows: BC1, BC3 and BC7 at "
              "585x559, 150x150, 6x6, 2x9, 13x1 and 512x256 read back byte "
              "for byte");
  emulation.DestroyDevice(device);
}

void DecoderBenchmark(Etc2GpuDecoder& decoder, Queue& main) {
  const std::uint32_t kCount = 64;
  const std::uint32_t kSize = 1024;
  std::vector<Spec> specs;
  for (std::uint32_t index = 0; index < kCount; ++index) {
    Spec spec;
    spec.format = EtcFormat::kEtc2Rgba8;
    spec.width = kSize;
    spec.height = kSize;
    spec.target_buffer = index % 4;
    specs.push_back(spec);
  }
  Outcome warm;
  Options options;
  options.quiet = true;
  Run("benchmark warm-up", decoder, main, specs, options);
  options.out = &warm;
  Run("benchmark", decoder, main, specs, options);
  const std::size_t compressed =
      static_cast<std::size_t>(kSize / 4) * (kSize / 4) * 16;
  const std::size_t decoded = static_cast<std::size_t>(kSize) * kSize * 4;
  std::vector<std::uint8_t> source(compressed * kCount);
  std::vector<std::uint8_t> target(decoded * kCount);
  FillRandom(source.data(), source.size());
  std::vector<EtcDecodeJob> jobs(kCount);
  for (std::uint32_t index = 0; index < kCount; ++index) {
    jobs[index].format = EtcFormat::kEtc2Rgba8;
    jobs[index].source = source.data() + index * compressed;
    jobs[index].source_bytes = compressed;
    jobs[index].width = kSize;
    jobs[index].height = kSize;
    jobs[index].destination = target.data() + index * decoded;
    jobs[index].destination_bytes = decoded;
  }
  auto start = std::chrono::steady_clock::now();
  DecodeEtcJobs(jobs.data(), jobs.size(), 8);
  const double cpu8 = Seconds(start);
  start = std::chrono::steady_clock::now();
  DecodeEtcJobs(jobs.data(), 8, 1);
  const double cpu1 = Seconds(start) * kCount / 8;
  std::printf("     %u x %ux%u ETC2_RGBA8 (%zu MiB decoded): GPU %.1f ms "
              "submit to done, CPU with 8 threads %.1f ms, CPU on one thread "
              "%.1f ms\n",
              kCount, kSize, kSize, decoded * kCount >> 20,
              warm.seconds * 1000, cpu8 * 1000, cpu1 * 1000);
}

void RenderThreadCost(VulkanEtc2Emulation& emulation, Queue& queue,
                      const char* label) {
  const std::uint32_t kImages = 8;
  const std::uint32_t kSize = 1024;
  const std::uint32_t kMips = 11;
  std::vector<VkImage> images(kImages);
  std::vector<VkDeviceMemory> memories(kImages);
  std::vector<VkBufferImageCopy> regions;
  VkDeviceSize source_end = 0;
  for (std::uint32_t mip = 0; mip < kMips; ++mip) {
    const std::uint32_t size = std::max(1U, kSize >> mip);
    VkBufferImageCopy region{};
    region.bufferOffset = source_end;
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 0, 1};
    region.imageExtent = {size, size, 1};
    regions.push_back(region);
    source_end += VkDeviceSize{(size + 3) / 4} * ((size + 3) / 4) * 16;
  }
  Buffer source = MakeBuffer(source_end * kImages,
                             VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &emulation);
  for (std::uint32_t index = 0; index < kImages; ++index) {
    VkImageCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK;
    info.extent = {kSize, kSize, 1};
    info.mipLevels = kMips;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    emulation.CreateImage(device, &info, nullptr, &images[index]);
    VkMemoryRequirements requirements{};
    vk.GetImageMemoryRequirements(device, images[index], &requirements);
    VkMemoryAllocateInfo allocate{};
    allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocate.allocationSize = requirements.size;
    allocate.memoryTypeIndex = MemoryType(requirements.memoryTypeBits,
                                          VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    vk.AllocateMemory(device, &allocate, nullptr, &memories[index]);
    vk.BindImageMemory(device, images[index], memories[index], 0);
  }
  Begin(queue, 0);
  for (std::uint32_t index = 0; index < kImages; ++index) {
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = images[index];
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, kMips, 0, 1};
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vk.CmdPipelineBarrier(queue.command, VK_PIPELINE_STAGE_TRANSFER_BIT,
                          VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                          nullptr, 1, &barrier);
    std::vector<VkBufferImageCopy> image_regions = regions;
    for (VkBufferImageCopy& region : image_regions) {
      region.bufferOffset += index * source_end;
    }
    emulation.CmdCopyBufferToImage(device, queue.command, source.buffer,
                                   images[index],
                                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, kMips,
                                   image_regions.data());
  }
  vk.EndCommandBuffer(queue.command);
  double best_prepare = 1e9;
  double best_queue = 1e9;
  for (int rep = 0; rep < 5; ++rep) {
    FillRandom(source.data, source.size);
    auto start = std::chrono::steady_clock::now();
    emulation.PrepareSubmit(queue.queue, &queue.command, 1);
    best_prepare = std::min(best_prepare, Seconds(start));
    start = std::chrono::steady_clock::now();
    SubmitAndWait(queue);
    best_queue = std::min(best_queue, Seconds(start));
  }
  std::printf("     %s: %u x %ux%u ETC2_RGBA8 with %u mips, PrepareSubmit "
              "%.2f ms on the submitting thread, queue idle %.2f ms later\n",
              label, kImages, kSize, kSize, kMips, best_prepare * 1000,
              best_queue * 1000);
  emulation.ReleaseCommandBuffer(queue.command);
  for (std::uint32_t index = 0; index < kImages; ++index) {
    emulation.DestroyImage(device, images[index], nullptr);
    vk.FreeMemory(device, memories[index], nullptr);
  }
  FreeBuffer(&source, &emulation);
}

void RenderThreadBenchmarks(PFN_vkGetDeviceProcAddr gdpa) {
  {
    VulkanEtc2Emulation emulation;
    emulation.RegisterDevice(device, physical, true, memory_properties, gdpa,
                             &properties.limits, families.data(),
                             static_cast<std::uint32_t>(families.size()));
    for (const Queue& queue : queues) {
      emulation.RegisterQueue(device, queue.queue, queue.family);
    }
    RenderThreadCost(emulation, queues[0], "GPU decode, graphics queue");
    for (Queue& queue : queues) {
      if (!queue.compute) {
        RenderThreadCost(emulation, queue,
                         "CPU decode carried to GPU staging, transfer queue");
      }
    }
    emulation.DestroyDevice(device);
  }
  {
    VulkanEtc2Emulation emulation;
    emulation.RegisterDevice(device, physical, true, memory_properties, gdpa);
    for (const Queue& queue : queues) {
      emulation.RegisterQueue(device, queue.queue, queue.family);
    }
    RenderThreadCost(emulation, queues[0],
                     "CPU decode into host staging (before this change)");
    emulation.DestroyDevice(device);
  }
}

bool Setup() {
#if defined(_WIN32)
  HMODULE module = LoadLibraryA("vulkan-1.dll");
  gipa = module != nullptr
             ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(
                   reinterpret_cast<void (*)()>(
                       GetProcAddress(module, "vkGetInstanceProcAddr")))
             : nullptr;
#else
  if (!SDL_Init(SDL_INIT_VIDEO) || !SDL_Vulkan_LoadLibrary(nullptr)) {
    std::printf("SDL Vulkan: %s\n", SDL_GetError());
    return false;
  }
  gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
      SDL_Vulkan_GetVkGetInstanceProcAddr());
#endif
  if (gipa == nullptr) {
    std::printf("no Vulkan loader\n");
    return false;
  }
  const auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(
      gipa(VK_NULL_HANDLE, "vkCreateInstance"));
  VkApplicationInfo app{};
  app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
  app.pApplicationName = "etc2gpu_test";
  app.apiVersion = VK_API_VERSION_1_3;
  VkInstanceCreateInfo instance_info{};
  instance_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
  instance_info.pApplicationInfo = &app;
  if (create_instance == nullptr ||
      create_instance(&instance_info, nullptr, &instance) != VK_SUCCESS) {
    std::printf("vkCreateInstance failed\n");
    return false;
  }
#define LOAD_INSTANCE(name) \
  vk.name = reinterpret_cast<PFN_vk##name>(gipa(instance, "vk" #name));
  INSTANCE_FUNCTIONS(LOAD_INSTANCE)
#undef LOAD_INSTANCE
  std::uint32_t count = 0;
  vk.EnumeratePhysicalDevices(instance, &count, nullptr);
  std::vector<VkPhysicalDevice> devices(count);
  vk.EnumeratePhysicalDevices(instance, &count, devices.data());
  const char* wanted = std::getenv("ETC2GPU_DEVICE");
  for (VkPhysicalDevice candidate : devices) {
    VkPhysicalDeviceProperties candidate_properties{};
    vk.GetPhysicalDeviceProperties(candidate, &candidate_properties);
    if (wanted != nullptr && wanted[0] != 0) {
      if (std::strstr(candidate_properties.deviceName, wanted) != nullptr) {
        physical = candidate;
        properties = candidate_properties;
        break;
      }
      continue;
    }
    if (physical == VK_NULL_HANDLE ||
        candidate_properties.deviceType ==
            VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
      physical = candidate;
      properties = candidate_properties;
      if (candidate_properties.deviceType ==
          VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
        break;
      }
    }
  }
  if (physical == VK_NULL_HANDLE) {
    std::printf("no Vulkan device\n");
    return false;
  }
  vk.GetPhysicalDeviceMemoryProperties(physical, &memory_properties);
  vk.GetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
  families.resize(count);
  vk.GetPhysicalDeviceQueueFamilyProperties(physical, &count, families.data());
  const struct {
    const char* name;
    VkQueueFlags wanted;
    VkQueueFlags unwanted;
  } kinds[] = {{"graphics", VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT, 0},
               {"compute-only", VK_QUEUE_COMPUTE_BIT, VK_QUEUE_GRAPHICS_BIT},
               {"transfer-only", VK_QUEUE_TRANSFER_BIT,
                VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT}};
  for (const auto& kind : kinds) {
    for (std::uint32_t family = 0; family < count; ++family) {
      if ((families[family].queueFlags & kind.wanted) == kind.wanted &&
          (families[family].queueFlags & kind.unwanted) == 0 &&
          families[family].queueCount != 0) {
        Queue queue;
        queue.name = kind.name;
        queue.family = family;
        queue.compute =
            (families[family].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0;
        queues.push_back(queue);
        break;
      }
    }
  }
  if (queues.empty() || std::string(queues[0].name) != "graphics") {
    std::printf("no graphics and compute queue family\n");
    return false;
  }
  const float priority = 1.0f;
  std::vector<VkDeviceQueueCreateInfo> queue_infos;
  for (const Queue& queue : queues) {
    VkDeviceQueueCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    info.queueFamilyIndex = queue.family;
    info.queueCount = 1;
    info.pQueuePriorities = &priority;
    queue_infos.push_back(info);
  }
  VkPhysicalDeviceFeatures supported{};
  vk.GetPhysicalDeviceFeatures(physical, &supported);
  VkPhysicalDeviceFeatures enabled{};
  enabled.textureCompressionBC = supported.textureCompressionBC;
  has_bc = supported.textureCompressionBC == VK_TRUE;
  VkDeviceCreateInfo device_info{};
  device_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
  device_info.queueCreateInfoCount =
      static_cast<std::uint32_t>(queue_infos.size());
  device_info.pQueueCreateInfos = queue_infos.data();
  device_info.pEnabledFeatures = &enabled;
  if (vk.CreateDevice(physical, &device_info, nullptr, &device) !=
      VK_SUCCESS) {
    std::printf("vkCreateDevice failed\n");
    return false;
  }
#define LOAD_DEVICE(name)                                        \
  vk.name = reinterpret_cast<PFN_vk##name>(                      \
      vk.GetDeviceProcAddr(device, "vk" #name));                 \
  if (vk.name == nullptr) {                                      \
    std::printf("missing vk" #name "\n");                        \
    return false;                                                \
  }
  DEVICE_FUNCTIONS(LOAD_DEVICE)
#undef LOAD_DEVICE
  has_copy2 = vk.GetDeviceProcAddr(device, "vkCmdCopyBufferToImage2") !=
              nullptr;
  for (Queue& queue : queues) {
    vk.GetDeviceQueue(device, queue.family, 0, &queue.queue);
    VkCommandPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool_info.queueFamilyIndex = queue.family;
    vk.CreateCommandPool(device, &pool_info, nullptr, &queue.pool);
    VkCommandBufferAllocateInfo allocate{};
    allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocate.commandPool = queue.pool;
    allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocate.commandBufferCount = 1;
    vk.AllocateCommandBuffers(device, &allocate, &queue.command);
  }
  return true;
}

void TearDown() {
  vk.DeviceWaitIdle(device);
  for (Queue& queue : queues) {
    vk.DestroyCommandPool(device, queue.pool, nullptr);
  }
  vk.DestroyDevice(device, nullptr);
  vk.DestroyInstance(instance, nullptr);
}

int Session(char** argv) {
  const std::string which = argv[2];
  fake_device = static_cast<std::uint32_t>(std::strtoul(argv[3], nullptr, 16));
  fake_driver = static_cast<std::uint32_t>(std::strtoul(argv[4], nullptr, 16));
  SetEnv("BLOX7_ETC2_STORAGE", which == "compressed"     ? "bc"
                               : which == "uncompressed" ? "decoded"
                                                         : "auto");
  if (!Setup()) {
    return 2;
  }
  if (which == "uncompressed") {
    HookBudget(vk.GetDeviceProcAddr);
    const Refused refused = RefusedSession(true);
    TearDown();
    return !refused.stored && refused.fits == VK_SUCCESS && refused.staged &&
                   !Has(refused.log, "Textures on automatic") &&
                   !Has(refused.log, "from the next start")
               ? 0
               : 1;
  }
  HookRecord(vk.GetDeviceProcAddr);
  fault = which == "die-in-build"      ? Fault::kDieInBuild
          : which == "die-in-check"    ? Fault::kDieInCheck
          : which == "host-staging"    ? Fault::kHostStaging
          : which == "host-blocks"     ? Fault::kHostBlocks
          : which == "no-video-memory" ? Fault::kNoVideoMemory
                                       : Fault::kNone;
  std::string log;
  const bool bc = AutomaticSession(32, 17, &log);
  return bc && GpuTimeLines(log).size() >= 4 &&
                 !Has(log, which == "compressed" ? "Textures on automatic"
                                                 : "its BC encoder took")
             ? 0
             : 1;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc > 4 && std::strcmp(argv[1], "session") == 0) {
    return Session(argv);
  }
  SetEnv("BLOX7_ETC2_STORAGE", "auto");
  const std::uint64_t random_blocks =
      argc > 1 ? std::strtoull(argv[1], nullptr, 10) : (1ULL << 20);
  const bool benchmarks = argc <= 2 || std::strcmp(argv[2], "nobench") != 0;
  if (!Setup()) {
    return 1;
  }
  const VkPhysicalDeviceLimits& limits = properties.limits;
  std::printf("device: %s, maxStorageBufferRange %u, storage offset "
              "alignment %llu, queues:",
              properties.deviceName, limits.maxStorageBufferRange,
              static_cast<unsigned long long>(
                  limits.minStorageBufferOffsetAlignment));
  for (const Queue& queue : queues) {
    std::printf(" %s (family %u)", queue.name, queue.family);
  }
  std::printf("\n");

  const auto gdpa = vk.GetDeviceProcAddr;
  const auto start = std::chrono::steady_clock::now();
  std::unique_ptr<Etc2GpuDecoder> decoder = Etc2GpuDecoder::Create(
      device, limits, memory_properties, families.data(),
      static_cast<std::uint32_t>(families.size()), gdpa);
  Result(decoder != nullptr,
         "decoder created in " + std::to_string(Seconds(start) * 1000) +
             " ms");
  VkPhysicalDeviceLimits tiny = limits;
  tiny.maxStorageBufferRange = 4096;
  tiny.minStorageBufferOffsetAlignment = 256;
  tiny.maxComputeWorkGroupCount[0] = 64;
  tiny.maxComputeWorkGroupCount[1] = 2;
  tiny.maxComputeWorkGroupCount[2] = 1;
  std::unique_ptr<Etc2GpuDecoder> stress = Etc2GpuDecoder::Create(
      device, tiny, memory_properties, families.data(),
      static_cast<std::uint32_t>(families.size()), gdpa);
  Result(stress != nullptr, "decoder with tiny limits created");
  if (decoder == nullptr || stress == nullptr) {
    return 1;
  }

  const auto encoder_start = std::chrono::steady_clock::now();
  std::shared_ptr<Etc2GpuEncoder> built = Etc2GpuEncoder::Start(device, gdpa);
  const double started = Seconds(encoder_start);
  std::unique_ptr<Etc2GpuDecoder> encoder = Etc2GpuDecoder::Create(
      device, limits, memory_properties, families.data(),
      static_cast<std::uint32_t>(families.size()), gdpa, built);
  const bool early = encoder != nullptr && encoder->Encodes();
  if (built != nullptr) {
    built->Wait();
  }
  Result(encoder != nullptr && encoder->Encodes(),
         "BC encoder started in " + std::to_string(started * 1000) +
             " ms, built " + std::to_string(Seconds(encoder_start) * 1000) +
             " ms after the start" +
             (early ? "" : ", the decoder took encodes only once it was built"));
  std::unique_ptr<Etc2GpuDecoder> stress_encoder = Etc2GpuDecoder::Create(
      device, tiny, memory_properties, families.data(),
      static_cast<std::uint32_t>(families.size()), gdpa, built);
  Result(stress_encoder != nullptr && stress_encoder->Encodes(),
         "encoder with tiny limits created");
  if (encoder == nullptr || stress_encoder == nullptr) {
    return 1;
  }

  DecoderTests(*decoder, *stress, queues[0], random_blocks);
  CopyTests(*decoder, *stress);
  StorageModeTests();
  CopyPaddingTests();
  EmulationTests(gdpa);
  EncoderTests(*encoder, *stress_encoder, *decoder, queues[0], random_blocks);
  Result(built->Checked() && encoder->Encodes(),
         "the GPU encoder passed its check against the CPU encoder before "
         "its first upload");
  if (has_bc) {
    StoredFidelity(*encoder, queues[0]);
    StoredKinds(*encoder, queues[0]);
    StoredEmulationTests(gdpa);
    DoubtedEncoderTests(gdpa);
    PaddedUploadTests(gdpa);
    WatchedTests(gdpa);
    RecordTests(gdpa);
    OutOfMemoryTests(gdpa);
  } else {
    std::printf("     no BC formats on this device: stored images not "
                "tested\n");
  }
  if (benchmarks) {
    DecoderBenchmark(*decoder, queues[0]);
    EncoderBenchmark(*encoder, queues[0]);
    RenderThreadBenchmarks(gdpa);
  }

  decoder.reset();
  stress.reset();
  encoder.reset();
  stress_encoder.reset();
  built.reset();
  TearDown();
  if (failures == 0) {
    std::printf("all GPU decodes and encodes match the CPU\n");
    return 0;
  }
  std::printf("%d FAILED\n", failures);
  return 1;
}
