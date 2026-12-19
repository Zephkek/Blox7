#ifndef BLOX7_GRAPHICS_VULKAN_ETC2_GPU_DECODER_H_
#define BLOX7_GRAPHICS_VULKAN_ETC2_GPU_DECODER_H_

#include <vulkan/vulkan.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "blox7/graphics/etc2_bc_encoder.h"
#include "blox7/graphics/etc2_decoder.h"

namespace blox7::graphics {

inline constexpr VkDeviceSize kEtc2GpuTargetAlignment = 16;

bool Etc2GpuDecodable(EtcFormat format, std::uint32_t width);

std::uint64_t AddEtc2Time(std::atomic<std::uint64_t>* total,
                          std::uint64_t nanoseconds);

struct Etc2GpuUpload {
  EtcFormat format = EtcFormat::kEtc2Rgb8;
  VkBuffer source = VK_NULL_HANDLE;
  VkDeviceSize source_offset = 0;
  VkDeviceSize source_row_stride = 0;
  VkDeviceSize source_layer_stride = 0;
  VkBuffer target = VK_NULL_HANDLE;
  VkDeviceSize target_offset = 0;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t layers = 1;
  bool bc = false;
  bool host_target = false;
};

struct Etc2GpuCopy {
  const std::uint8_t* data = nullptr;
  VkDeviceSize size = 0;
  VkBuffer target = VK_NULL_HANDLE;
  VkDeviceSize target_offset = 0;
};

struct Etc2BcRecord;

std::shared_ptr<Etc2BcRecord> ReadEtc2BcRecord(
    std::string path, const VkPhysicalDeviceProperties& gpu, bool* usable,
    bool* ran_out, std::string* reason);
bool KeepEtc2RanOut(Etc2BcRecord* record);

class Etc2GpuEncoder final {
 public:
  static std::shared_ptr<Etc2GpuEncoder> Start(
      VkDevice device, PFN_vkGetDeviceProcAddr get_device_proc_addr,
      EtcToBcEncoder reference = EncodeEtcImageToBc,
      std::shared_ptr<Etc2BcRecord> record = nullptr);
  static void KeepUntilExit(std::shared_ptr<Etc2GpuEncoder> encoder);
  ~Etc2GpuEncoder();
  Etc2GpuEncoder(const Etc2GpuEncoder&) = delete;
  Etc2GpuEncoder& operator=(const Etc2GpuEncoder&) = delete;

  VkPipeline Pipeline() const;
  const std::vector<std::uint8_t>& CheckBlocks() const;
  const std::vector<std::uint8_t>& CheckExpected() const;
  bool Checked() const;
  void Checking();
  void Judge(bool ran, bool agrees);
  void Time(std::uint64_t blocks, std::uint64_t nanoseconds);
  void Wait();

  struct State;

 private:
  explicit Etc2GpuEncoder(State* state);
  State* state_;
};

class Etc2GpuDecoder final {
 public:
  static std::unique_ptr<Etc2GpuDecoder> Create(
      VkDevice device, const VkPhysicalDeviceLimits& limits,
      const VkPhysicalDeviceMemoryProperties& memory,
      const VkQueueFamilyProperties* families, std::uint32_t family_count,
      PFN_vkGetDeviceProcAddr get_device_proc_addr,
      std::shared_ptr<Etc2GpuEncoder> encoder = nullptr);
  ~Etc2GpuDecoder();
  Etc2GpuDecoder(const Etc2GpuDecoder&) = delete;
  Etc2GpuDecoder& operator=(const Etc2GpuDecoder&) = delete;

  bool DecodesOn(std::uint32_t family) const;
  bool Encodes() const;
  bool CopiesOn(std::uint32_t family) const;
  bool Accepts(const Etc2GpuUpload& upload) const;
  bool Decode(VkQueue queue, std::uint32_t family,
              const Etc2GpuUpload* uploads, std::size_t count);
  bool Copy(VkQueue queue, std::uint32_t family, const Etc2GpuCopy* copies,
            std::size_t count);
  VkDeviceSize ReleaseIdleMemory();

  struct State;

 private:
  explicit Etc2GpuDecoder(State* state);
  State* state_;
};

}  // namespace blox7::graphics

#endif  // BLOX7_GRAPHICS_VULKAN_ETC2_GPU_DECODER_H_
