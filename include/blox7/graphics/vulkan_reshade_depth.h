#ifndef BLOX7_GRAPHICS_VULKAN_RESHADE_DEPTH_H_
#define BLOX7_GRAPHICS_VULKAN_RESHADE_DEPTH_H_

#include <vulkan/vulkan.h>

#include <cstdint>

namespace blox7 {
namespace graphics {

class VulkanReShadeDepth final {
 public:
  VulkanReShadeDepth() = default;
  ~VulkanReShadeDepth();

  VulkanReShadeDepth(const VulkanReShadeDepth&) = delete;
  VulkanReShadeDepth& operator=(const VulkanReShadeDepth&) = delete;

  static PFN_vkVoidFunction DeviceProc(const char* name);

  void RegisterDevice(VkDevice device, std::uint32_t api_version,
                      const VkPhysicalDeviceMemoryProperties& memory,
                      PFN_vkGetDeviceProcAddr get_device_proc_addr);
  void ReleaseDevice(VkDevice device);
  void DestroyDevice(VkDevice device);

  void SwapchainCreated(VkDevice device, VkExtent2D extent);
  void ImageCreated(VkDevice device, VkImage image,
                    const VkImageCreateInfo& info);
  void ImageDestroyed(VkDevice device, VkImage image);
  void ImageViewCreated(VkDevice device, VkImageView view, VkImage image);
  void RenderPassCreated(VkDevice device, VkRenderPass render_pass,
                         const VkRenderPassCreateInfo& info);
  void RenderPassCreated(VkDevice device, VkRenderPass render_pass,
                         const VkRenderPassCreateInfo2& info);

  void CommandBuffersAllocated(VkDevice device,
                               const VkCommandBufferAllocateInfo& info,
                               const VkCommandBuffer* command_buffers);
  void CommandBufferReset(VkCommandBuffer command_buffer);
  void CommandBufferFreed(VkCommandBuffer command_buffer);
  void CommandBufferEnding(VkCommandBuffer command_buffer);
  void Submitting(VkCommandBuffer command_buffer);
  void Presenting(const VkPresentInfoKHR& info);

  struct Impl;

 private:
  Impl* impl_ = nullptr;
};

}  // namespace graphics
}  // namespace blox7

#endif  // BLOX7_GRAPHICS_VULKAN_RESHADE_DEPTH_H_
