#ifndef BLOX7_GRAPHICS_VULKAN_ETC2_EMULATION_H_
#define BLOX7_GRAPHICS_VULKAN_ETC2_EMULATION_H_

#include <vulkan/vulkan.h>

#include <cstddef>
#include <cstdint>
#include <optional>

#include "blox7/graphics/etc2_bc_encoder.h"
#include "blox7/graphics/etc2_decoder.h"

namespace blox7::graphics {

struct Etc2EmulatedFormat {
  VkFormat host_format = VK_FORMAT_UNDEFINED;
  EtcFormat etc_format = EtcFormat::kEtc2Rgb8;
  VkFormat bc_format = VK_FORMAT_UNDEFINED;
};

bool LookupEmulatedEtc2Format(VkFormat format, Etc2EmulatedFormat* out);

VkFormatFeatureFlags EmulatedEtc2FormatFeatures(
    VkFormatFeatureFlags host_features);

bool Etc2UploadByteCounts(EtcFormat format, const VkExtent3D& extent,
                          std::uint32_t layer_count, VkDeviceSize* compressed,
                          VkDeviceSize* decoded);

bool Etc2SupportAdvertised(const char* value);
bool Etc2SupportAdvertised();

enum class Etc2Storage { kDecoded, kBc, kAutomatic };

Etc2Storage Etc2StorageMode(const char* value);
Etc2Storage Etc2StorageMode();

inline constexpr VkDeviceSize kEtc2AutomaticBcMaxHeap = VkDeviceSize{4096} << 20;
inline constexpr std::uint32_t kAmdVendorId = 0x1002;
VkDeviceSize LargestDeviceLocalHeap(
    const VkPhysicalDeviceMemoryProperties& memory);
bool Etc2AutomaticStoresBc(const VkPhysicalDeviceProperties& properties,
                           const VkPhysicalDeviceMemoryProperties& memory);

inline constexpr std::uint64_t kWindowsFullMegabytes = 64;
bool WindowsIsFull(VkDeviceSize refused,
                   std::optional<std::uint64_t> windows_left);
int RefusedMemoryLine(char* line, std::size_t size, VkDeviceSize refused,
                      std::optional<std::uint64_t> windows_left);

inline constexpr std::uint32_t kSmallTextureMaxExtent = 64;
inline constexpr std::uint32_t kDefaultSmallTextureUpscale = 1;
std::uint32_t SmallTextureUpscale(const char* value);

inline constexpr VkDeviceSize kEtc2StagingBlockBytes = VkDeviceSize{16} << 20;
inline constexpr VkDeviceSize kEtc2StagingAlignment = 256;

struct CompressedBlock {
  std::uint32_t width = 1;
  std::uint32_t height = 1;
};

bool CompressedBlockExtent(VkFormat format, CompressedBlock* block);
bool PadCompressedCopyRows(const CompressedBlock& block,
                           VkBufferImageCopy* region);
bool PadCompressedCopyRows(const CompressedBlock& block,
                           VkBufferImageCopy2* region);

class VulkanEtc2Emulation final {
 public:
  VulkanEtc2Emulation();
  ~VulkanEtc2Emulation();
  VulkanEtc2Emulation(const VulkanEtc2Emulation&) = delete;
  VulkanEtc2Emulation& operator=(const VulkanEtc2Emulation&) = delete;

  bool PhysicalDeviceNeedsEmulation(VkPhysicalDevice physical_device,
                                    PFN_vkGetPhysicalDeviceFeatures host);
  bool PhysicalDeviceStoresBc(
      VkPhysicalDevice physical_device, PFN_vkGetPhysicalDeviceFeatures host,
      PFN_vkGetPhysicalDeviceProperties properties,
      PFN_vkGetPhysicalDeviceMemoryProperties memory);

  void RegisterDevice(VkDevice device, VkPhysicalDevice physical_device,
                      bool emulated,
                      const VkPhysicalDeviceMemoryProperties& memory,
                      PFN_vkGetDeviceProcAddr get_device_proc_addr,
                      const VkPhysicalDeviceLimits* limits = nullptr,
                      const VkQueueFamilyProperties* queue_families = nullptr,
                      std::uint32_t queue_family_count = 0, bool bc = false,
                      EtcToBcEncoder bc_reference = EncodeEtcImageToBc);
  void RegisterQueue(VkDevice device, VkQueue queue,
                     std::uint32_t queue_family);
  void PadCompressedCopies(VkDevice device);
  void DestroyDevice(VkDevice device);
  void ForgetDevice(VkDevice device);
  void WaitForEncoder(VkDevice device);

  VkResult CreateImage(VkDevice device, const VkImageCreateInfo* create_info,
                       const VkAllocationCallbacks* allocator, VkImage* image);
  void DestroyImage(VkDevice device, VkImage image,
                    const VkAllocationCallbacks* allocator);
  VkResult CreateImageView(VkDevice device,
                           const VkImageViewCreateInfo* create_info,
                           const VkAllocationCallbacks* allocator,
                           VkImageView* view);
  void GetDeviceImageMemoryRequirements(
      VkDevice device, const VkDeviceImageMemoryRequirements* info,
      VkMemoryRequirements2* requirements);
  void GetDeviceImageSparseMemoryRequirements(
      VkDevice device, const VkDeviceImageMemoryRequirements* info,
      std::uint32_t* count, VkSparseImageMemoryRequirements2* requirements);
  void GetDeviceImageSubresourceLayout(VkDevice device,
                                       const VkDeviceImageSubresourceInfo* info,
                                       VkSubresourceLayout2* layout);
  VkResult AllocateMemory(VkDevice device, const VkMemoryAllocateInfo* info,
                          const VkAllocationCallbacks* allocator,
                          VkDeviceMemory* memory);
  VkResult BindBufferMemory(VkDevice device, VkBuffer buffer,
                            VkDeviceMemory memory, VkDeviceSize offset);
  VkResult BindBufferMemory2(VkDevice device, std::uint32_t count,
                             const VkBindBufferMemoryInfo* infos);
  VkResult MapMemory(VkDevice device, VkDeviceMemory memory,
                     VkDeviceSize offset, VkDeviceSize size,
                     VkMemoryMapFlags flags, void** data);
  VkResult MapMemory2(VkDevice device, const VkMemoryMapInfo* info,
                      void** data);
  void UnmapMemory(VkDevice device, VkDeviceMemory memory);
  VkResult UnmapMemory2(VkDevice device, const VkMemoryUnmapInfo* info);
  void FreeMemory(VkDevice device, VkDeviceMemory memory,
                  const VkAllocationCallbacks* allocator);
  void DestroyBuffer(VkDevice device, VkBuffer buffer,
                     const VkAllocationCallbacks* allocator);
  void CmdCopyBufferToImage(VkDevice device, VkCommandBuffer command_buffer,
                            VkBuffer source, VkImage destination,
                            VkImageLayout layout, std::uint32_t region_count,
                            const VkBufferImageCopy* regions);
  void CmdCopyBufferToImage2(VkDevice device, VkCommandBuffer command_buffer,
                             const VkCopyBufferToImageInfo2* info);
  void CmdCopyImage(VkDevice device, VkCommandBuffer command_buffer,
                    VkImage source, VkImageLayout source_layout,
                    VkImage destination, VkImageLayout destination_layout,
                    std::uint32_t region_count, const VkImageCopy* regions);
  void CmdCopyImage2(VkDevice device, VkCommandBuffer command_buffer,
                     const VkCopyImageInfo2* info);
  void CmdCopyImageToBuffer(VkDevice device, VkCommandBuffer command_buffer,
                            VkImage source, VkImageLayout layout,
                            VkBuffer destination, std::uint32_t region_count,
                            const VkBufferImageCopy* regions);
  void CmdCopyImageToBuffer2(VkDevice device, VkCommandBuffer command_buffer,
                             const VkCopyImageToBufferInfo2* info);
  void CmdExecuteCommands(VkDevice device, VkCommandBuffer command_buffer,
                          std::uint32_t count,
                          const VkCommandBuffer* secondaries);

  bool HasPendingUploads() const;
  void PrepareSubmit(VkQueue queue, const VkCommandBuffer* command_buffers,
                     std::uint32_t count);
  void ReleaseCommandBuffer(VkCommandBuffer command_buffer);

  struct State;

 private:
  State* state_;
};

}  // namespace blox7::graphics

#endif  // BLOX7_GRAPHICS_VULKAN_ETC2_EMULATION_H_
