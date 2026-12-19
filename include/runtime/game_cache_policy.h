#ifndef BLOX7_RUNTIME_GAME_CACHE_POLICY_H_
#define BLOX7_RUNTIME_GAME_CACHE_POLICY_H_

#include <cstdint>
#include <string>
#include <string_view>

namespace blox7 {
namespace runtime {

std::uint32_t CalculateGameCacheLimitMb(std::uint64_t disk_bytes,
                                        std::uint64_t free_bytes,
                                        std::uint32_t previous_limit_mb);

bool MergeGameCacheClientSettingsOverrides(std::uint32_t limit_mb,
                                           std::string_view base_json,
                                           std::string* merged_json,
                                           std::string* error);

}  // namespace runtime
}  // namespace blox7

#endif  // BLOX7_RUNTIME_GAME_CACHE_POLICY_H_
