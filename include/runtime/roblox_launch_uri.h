#ifndef BLOX7_RUNTIME_ROBLOX_LAUNCH_URI_H_
#define BLOX7_RUNTIME_ROBLOX_LAUNCH_URI_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "blox7/status.h"
#include "runtime/roblox_experience_launch_bridge.h"

namespace blox7 {
namespace runtime {

inline constexpr std::size_t kMaximumRobloxLaunchUriBytes = 64 * 1024;

struct RobloxLaunchLink {
  std::optional<RobloxExperienceLaunchRequest> request;
  std::string auth_ticket;
  std::int64_t launch_time_ms = 0;
  bool needs_sign_in = false;
};

Status ParseRobloxLaunchLink(std::string_view uri, RobloxLaunchLink* link);

Status ParseRobloxLaunchUri(std::string_view uri,
                            RobloxExperienceLaunchRequest* request);

Status ParseRobloxWebViewLaunchGame(std::string_view command,
                                    RobloxExperienceLaunchRequest* request);

}  // namespace runtime
}  // namespace blox7

#endif  // BLOX7_RUNTIME_ROBLOX_LAUNCH_URI_H_
