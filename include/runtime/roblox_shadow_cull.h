#ifndef BLOX7_RUNTIME_ROBLOX_SHADOW_CULL_H_
#define BLOX7_RUNTIME_ROBLOX_SHADOW_CULL_H_

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>

#include "runtime/roblox_code_site.h"

namespace blox7 {
namespace runtime {

struct ShadowCullSite {
  std::uintptr_t loads = 0;
  std::size_t size = 0;
  std::uint8_t params = 0;
};

std::optional<ShadowCullSite> FindShadowCullSite(
    const RobloxImage& image, std::optional<std::uintptr_t> loads);
bool KeepMovingCastersInShadowMaps(const RobloxImage& image,
                                   const ShadowCullSite& site);
void KeepCharacterShadows(std::uintptr_t base,
                          const std::filesystem::path& cache_file);

}  // namespace runtime
}  // namespace blox7

#endif  // BLOX7_RUNTIME_ROBLOX_SHADOW_CULL_H_
