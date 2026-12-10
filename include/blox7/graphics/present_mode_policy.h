#ifndef BLOX7_GRAPHICS_PRESENT_MODE_POLICY_H_
#define BLOX7_GRAPHICS_PRESENT_MODE_POLICY_H_

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include <vulkan/vulkan.h>

namespace blox7 {
namespace graphics {

enum class PresentModePolicy {
  kHostDefault,
  kVsync,
  kUnthrottled,
  kFifo,
  kMailbox,
  kImmediate,
};

PresentModePolicy ResolvePresentModePolicy(std::string_view vsync_value,
                                           std::string_view frame_rate_value,
                                           std::string_view present_mode = "auto");

std::optional<VkPresentModeKHR> ExplicitPresentMode(PresentModePolicy policy);
int ResolveSwapInterval(PresentModePolicy policy, int requested,
                        bool composited);

PresentModePolicy CachedPresentModePolicy();

std::vector<VkPresentModeKHR>
FilterPresentModes(PresentModePolicy policy,
                   const std::vector<VkPresentModeKHR> &host_modes);
const char *PresentModePolicyName(PresentModePolicy policy);
const char *PresentModeKhrName(VkPresentModeKHR mode);

std::uint32_t PreferSwapchainMinImageCount(PresentModePolicy policy,
                                           std::uint32_t requested,
                                           std::uint32_t min_images,
                                           std::uint32_t max_images);

} // namespace graphics
} // namespace blox7

#endif // BLOX7_GRAPHICS_PRESENT_MODE_POLICY_H_
