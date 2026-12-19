#include "runtime/game_cache_policy.h"

#define JSON_NOEXCEPTION 1
#include <nlohmann/json.hpp>
#include <string>

namespace blox7 {
namespace runtime {
namespace {

constexpr std::uint64_t kGibibyte = 1024ULL * 1024U * 1024U;
constexpr std::uint64_t kSmallDiskBytes = 64U * kGibibyte;
constexpr std::uint64_t kLowSpaceBytes = 20U * kGibibyte;
constexpr std::uint64_t kAlmostFullBytes = 5U * kGibibyte;
constexpr std::uint64_t kRoomToLetGoBytes = 3U * kGibibyte;
constexpr std::uint32_t kSmallLimitMb = 1000;
constexpr std::uint32_t kSmallestLimitMb = 500;
constexpr char kCapacityOverride[] = "DFIntRbxStorageCapacityFixedMB";

}  // namespace

std::uint32_t CalculateGameCacheLimitMb(std::uint64_t disk_bytes,
                                        std::uint64_t free_bytes,
                                        std::uint32_t previous_limit_mb) {
  if (disk_bytes == 0) return 0;
  const auto below = [&](std::uint64_t space, std::uint32_t limit_mb) {
    const bool held = previous_limit_mb != 0 && previous_limit_mb <= limit_mb;
    return free_bytes < space + (held ? kRoomToLetGoBytes : 0);
  };
  if (below(kAlmostFullBytes, kSmallestLimitMb)) return kSmallestLimitMb;
  if (disk_bytes < kSmallDiskBytes || below(kLowSpaceBytes, kSmallLimitMb))
    return kSmallLimitMb;
  return 0;
}

bool MergeGameCacheClientSettingsOverrides(std::uint32_t limit_mb,
                                           std::string_view base_json,
                                           std::string* merged_json,
                                           std::string* error) {
  if (merged_json == nullptr) {
    if (error != nullptr)
      *error = "game cache client-settings output is required";
    return false;
  }
  nlohmann::json overrides = nlohmann::json::parse(
      base_json.empty() ? "{}" : base_json, nullptr, false, true);
  if (overrides.is_discarded() || !overrides.is_object()) {
    if (error != nullptr)
      *error = "game cache client-settings input must be a JSON object";
    return false;
  }
  if (limit_mb != 0 && !overrides.contains(kCapacityOverride))
    overrides[kCapacityOverride] = std::to_string(limit_mb);
  *merged_json = overrides.dump();
  return true;
}

}  // namespace runtime
}  // namespace blox7
