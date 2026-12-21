#ifndef BLOX7_RUNTIME_ROBLOX_WINDOW_FOCUS_H_
#define BLOX7_RUNTIME_ROBLOX_WINDOW_FOCUS_H_

#include <cstdint>
#include <optional>

#include "runtime/roblox_code_site.h"

namespace blox7 {
namespace runtime {

struct WindowFocusSite {
  std::uintptr_t main_window = 0;
  std::int32_t window = 0;
  std::uintptr_t window_id = 0;
  std::uintptr_t change = 0;
};

std::optional<WindowFocusSite> FindWindowFocusSite(const RobloxImage& image,
                                                   std::uintptr_t mouse_move);
void ChangeWindowFocus(const RobloxImage& image, const WindowFocusSite& site,
                       bool focused);

}  // namespace runtime
}  // namespace blox7

#endif  // BLOX7_RUNTIME_ROBLOX_WINDOW_FOCUS_H_
