#ifndef BLOX7_RUNTIME_ROBLOX_MOUSE_LOCK_H_
#define BLOX7_RUNTIME_ROBLOX_MOUSE_LOCK_H_

#include <cstdint>
#include <optional>

#include "runtime/roblox_code_site.h"

namespace blox7 {
namespace runtime {

constexpr std::int32_t kMouseFree = 0;
constexpr std::int32_t kMouseLockedCenter = 1;
constexpr std::int32_t kMouseLockedInPlace = 2;

struct MouseLockSite {
  std::uintptr_t main_window = 0;
  std::int32_t window = 0;
  std::int32_t input = 0;
  std::int32_t state = 0;
};

std::optional<MouseLockSite> FindMouseLockSite(const RobloxImage& image,
                                               std::uintptr_t locked_center);
std::int32_t ReadMouseLock(const RobloxImage& image, const MouseLockSite& site);

}  // namespace runtime
}  // namespace blox7

#endif  // BLOX7_RUNTIME_ROBLOX_MOUSE_LOCK_H_
