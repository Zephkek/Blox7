#ifndef BLOX7_GRAPHICS_ANDROID_VULKAN_WSI_ADAPTER_H_
#define BLOX7_GRAPHICS_ANDROID_VULKAN_WSI_ADAPTER_H_

#include <cstdint>
#include <string>
#include <vector>

#include "blox7/graphics/vulkan_abi.h"
#include "blox7/graphics/sdl_vulkan_wsi.h"
#include "blox7/status.h"

namespace blox7 {
namespace graphics {

using AndroidVulkanResult = VkResult;

inline constexpr AndroidVulkanResult kAndroidVulkanSuccess =
    static_cast<AndroidVulkanResult>(0);
inline constexpr AndroidVulkanResult kAndroidVulkanErrorInitializationFailed =
    static_cast<AndroidVulkanResult>(-3);

inline constexpr char kAndroidSurfaceExtension[] =
    "VK_KHR_android_surface";

VkResult NormalizeAndroidSwapchainResult(VkResult result);

Status TranslateAndroidVulkanInstanceExtensions(
    const std::vector<std::string>& android_extensions,
    const std::vector<std::string>& host_wsi_extensions,
    std::vector<std::string>* host_extensions);

class AndroidVulkanWsiAdapter final {
 public:
  Status Initialize(SdlVulkanWsi* host_wsi);
  void Shutdown();

  Status TranslateInstanceExtensions(
      const std::vector<std::string>& android_extensions,
      std::vector<std::string>* host_extensions) const;

  AndroidVulkanResult CreateAndroidSurface(
      VkInstance instance, const void* android_create_info,
      const VkAllocationCallbacks* allocator, VkSurfaceKHR* surface) const;
  void DestroySurface(VkInstance instance, VkSurfaceKHR surface,
                      const VkAllocationCallbacks* allocator) const;

 private:
  SdlVulkanWsi* host_wsi_ = nullptr;
};

}  // namespace graphics
}  // namespace blox7

#endif  // BLOX7_GRAPHICS_ANDROID_VULKAN_WSI_ADAPTER_H_
