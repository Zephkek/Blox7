#ifndef BLOX7_RUNTIME_ROBLOX_CLOUD_ASSETS_H_
#define BLOX7_RUNTIME_ROBLOX_CLOUD_ASSETS_H_

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string_view>

#include "runtime/roblox_code_site.h"

namespace blox7 {
namespace runtime {

struct CloudAssetTable {
  std::uintptr_t lookup = 0;
  std::uintptr_t map = 0;
  std::uint8_t rows = 0;
};

using HasLocalAsset = bool (*)(std::string_view name);

std::optional<CloudAssetTable> FindCloudAssetTable(
    const RobloxImage& image, std::optional<std::uintptr_t> lookup);
std::optional<std::size_t> KeepAssetsLocal(const RobloxImage& image,
                                           const CloudAssetTable& table,
                                           HasLocalAsset has_local);
void KeepModAssetsLocal(std::uintptr_t base,
                        const std::filesystem::path& cache_file,
                        HasLocalAsset has_local);

}  // namespace runtime
}  // namespace blox7

#endif  // BLOX7_RUNTIME_ROBLOX_CLOUD_ASSETS_H_
