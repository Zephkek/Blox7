#ifndef BLOX7_GRAPHICS_RESHADE_ADDON_H_
#define BLOX7_GRAPHICS_RESHADE_ADDON_H_

#include <cstdint>
#include <functional>
#include <optional>

namespace blox7 {
namespace graphics {

struct ReShadeDepthPick {
  std::uint64_t used;
  std::uint64_t picked;
  std::uint64_t view;
};

using ReShadeDepthView =
    std::function<std::optional<std::uint64_t>(const ReShadeDepthPick&)>;

bool RegisterReShadeAddon(ReShadeDepthView view);
void UnregisterReShadeAddon();
bool VisitReShadeDepthPick(std::uint64_t swapchain,
                           const std::function<void(ReShadeDepthPick*)>& visit);
bool ReShadeReadsDepth(std::uint64_t view);

}  // namespace graphics
}  // namespace blox7

#endif  // BLOX7_GRAPHICS_RESHADE_ADDON_H_
