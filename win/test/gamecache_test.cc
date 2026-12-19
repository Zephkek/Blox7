#include <cstdint>
#include <cstdio>
#include <string>

#include <nlohmann/json.hpp>

#include "runtime/game_cache_policy.h"

namespace {

using blox7::runtime::CalculateGameCacheLimitMb;
using blox7::runtime::MergeGameCacheClientSettingsOverrides;

constexpr std::uint64_t kGiB = 1ULL << 30;
constexpr char kFlag[] = "DFIntRbxStorageCapacityFixedMB";

int g_failed;

void check(bool ok, const char* what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) g_failed = 1;
}

std::string merged(std::uint32_t limit, const char* base) {
  std::string out, error;
  return MergeGameCacheClientSettingsOverrides(limit, base, &out, &error) ? out : "error: " + error;
}

}  // namespace

int main() {
  check(CalculateGameCacheLimitMb(931 * kGiB, 300 * kGiB, 0) == 0, "a roomy disk keeps Roblox's own limit");
  check(CalculateGameCacheLimitMb(931 * kGiB, 20 * kGiB, 0) == 0, "20 GB free is still enough");
  check(CalculateGameCacheLimitMb(931 * kGiB, 20 * kGiB - 1, 0) == 1000, "under 20 GB free the cache gets 1000 MB");
  check(CalculateGameCacheLimitMb(57 * kGiB, 40 * kGiB, 0) == 1000, "a 64 GB disk always gets 1000 MB");
  check(CalculateGameCacheLimitMb(931 * kGiB, 5 * kGiB - 1, 0) == 500, "under 5 GB free it gets 500 MB");
  check(CalculateGameCacheLimitMb(57 * kGiB, 4 * kGiB, 0) == 500, "on a small disk too");
  check(CalculateGameCacheLimitMb(931 * kGiB, 22 * kGiB, 1000) == 1000, "the space it gave back does not lift the limit");
  check(CalculateGameCacheLimitMb(931 * kGiB, 23 * kGiB, 1000) == 0, "3 GB more than that do");
  check(CalculateGameCacheLimitMb(931 * kGiB, 7 * kGiB, 500) == 500, "the lower limit holds the same way");
  check(CalculateGameCacheLimitMb(931 * kGiB, 8 * kGiB, 500) == 1000, "and goes back to 1000 MB first");
  check(CalculateGameCacheLimitMb(931 * kGiB, 22 * kGiB, 500) == 1000, "then waits for 23 GB as well");
  check(CalculateGameCacheLimitMb(931 * kGiB, 6 * kGiB, 1000) == 1000, "a limit of 1000 MB does not fall to 500 early");
  check(CalculateGameCacheLimitMb(0, 0, 0) == 0, "a disk that cannot be read changes nothing");

  check(merged(0, "") == "{}", "without a limit no flag is set");
  check(nlohmann::json::parse(merged(1000, "{\"FFlagA\":\"True\"}")) ==
            nlohmann::json({{"FFlagA", "True"}, {kFlag, "1000"}}),
        "a limit is added to the other flags");
  check(nlohmann::json::parse(merged(1000, "{\"DFIntRbxStorageCapacityFixedMB\":\"4000\"}")) ==
            nlohmann::json({{kFlag, "4000"}}),
        "your own flag wins");
  check(merged(1000, "[]").rfind("error: ", 0) == 0, "anything but an object is refused");
  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
