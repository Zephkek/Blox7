#ifndef BLOX7_RUNTIME_ROBLOX_USER_AGENT_H_
#define BLOX7_RUNTIME_ROBLOX_USER_AGENT_H_

#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>

namespace blox7::runtime {

inline constexpr std::string_view kRobloxVersionPlaceholder = "{roblox_version}";

inline std::string ActiveRobloxVersion() {
  const char* version = std::getenv("BLOX7_ROBLOX_VERSION");
  return version != nullptr && *version != '\0' ? version : "";
}

inline std::string FillRobloxVersion(std::string text, std::string_view version) {
  for (std::size_t at = text.find(kRobloxVersionPlaceholder); at != std::string::npos;
       at = text.find(kRobloxVersionPlaceholder, at + version.size()))
    text.replace(at, kRobloxVersionPlaceholder.size(), version);
  return text;
}

inline std::string WithDeviceMemory(std::string text, std::int32_t memory_mb) {
  constexpr std::string_view kPrefix = "Mozilla/5.0 (";
  if (text.rfind(kPrefix, 0) != 0) return text;
  const std::size_t end = text.find_first_not_of("0123456789", kPrefix.size());
  if (end == kPrefix.size() || end == std::string::npos || text.compare(end, 3, "MB;") != 0) return text;
  text.replace(kPrefix.size(), end - kPrefix.size(), std::to_string(memory_mb));
  return text;
}

inline std::string RobloxFallbackUserAgent() {
  const std::string version = ActiveRobloxVersion();
  return "Roblox/" + (version.empty() ? std::string("unknown") : version) + " (Linux; Android 16; SM-S908B)";
}

}  // namespace blox7::runtime

#endif
