#include "runtime/roblox_cloud_assets.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <string>

namespace blox7 {
namespace runtime {
namespace {

constexpr std::string_view kKnownAsset =
    "rbxasset://sounds/action_footsteps_plastic.mp3";
constexpr std::string_view kLocalScheme = "rbxasset://";
constexpr std::string_view kCloudScheme = "https://";
constexpr std::size_t kLookupBytes = 0x100;
constexpr std::uint32_t kMostRows = 1 << 20;

constexpr int kAny = -1;
constexpr int kFindRow[] = {0x48, 0x8D, 0x3D, kAny, kAny, kAny, kAny,
                            0x48, 0x8D, 0xB5, kAny, kAny, kAny, kAny,
                            0xE8, kAny, kAny, kAny, kAny};
constexpr int kReadRow[] = {0x48, 0x8B, 0x48, kAny, 0x89, 0xD2, 0x48,
                            0xC1, 0xE2, 0x05, 0x48, 0x8B, 0x44, 0x11,
                            0x10, 0x48, 0x8B, 0x54, 0x11, 0x18};

struct CloudAsset {
  std::string_view name;
  std::string_view address;
};
static_assert(sizeof(CloudAsset) == 32);

template <std::size_t N>
bool Matches(const std::uint8_t* code, const int (&pattern)[N]) {
  return std::equal(
      std::begin(pattern), std::end(pattern), code,
      [](int wanted, int byte) { return wanted == kAny || wanted == byte; });
}

std::optional<CloudAssetTable> ReadTable(const RobloxImage& image,
                                         const CodeRange& function) {
  const std::size_t size =
      std::min<std::size_t>(function.end - function.start, kLookupBytes);
  if (!InText(image, function.start, size)) {
    return std::nullopt;
  }
  const std::uint8_t* code = At(image, function.start);
  for (std::size_t find = 0; find + std::size(kFindRow) <= size; ++find) {
    if (!Matches(code + find, kFindRow)) {
      continue;
    }
    for (std::size_t read = find + std::size(kFindRow);
         read + std::size(kReadRow) <= size; ++read) {
      if (!Matches(code + read, kReadRow)) {
        continue;
      }
      const CloudAssetTable table = {
          function.start, *RipTarget(code, size, find + 1, function.start),
          code[read + 3]};
      if (!InData(image, table.map, table.rows + sizeof(CloudAsset*))) {
        return std::nullopt;
      }
      return table;
    }
  }
  return std::nullopt;
}

bool StartsWith(const RobloxImage& image, std::string_view text,
                std::string_view scheme) {
  const std::uintptr_t vaddr =
      reinterpret_cast<std::uintptr_t>(text.data()) - image.base;
  return text.size() > scheme.size() && IsLoaded(image, vaddr, text.size()) &&
         text.substr(0, scheme.size()) == scheme;
}

}  // namespace

std::optional<CloudAssetTable> FindCloudAssetTable(
    const RobloxImage& image, std::optional<std::uintptr_t> lookup) {
  std::optional<CodeRange> function;
  if (lookup) {
    function = FunctionAround(image, *lookup);
    if (!function || function->start != *lookup) {
      return std::nullopt;
    }
  } else {
    const std::optional<std::uintptr_t> name = FindString(image, kKnownAsset);
    const std::optional<std::uintptr_t> use =
        name ? FindLea(image, *name) : std::nullopt;
    if (use) {
      function = FunctionAround(image, *use);
    }
  }
  return function ? ReadTable(image, *function) : std::nullopt;
}

std::optional<std::size_t> KeepAssetsLocal(const RobloxImage& image,
                                           const CloudAssetTable& table,
                                           HasLocalAsset has_local) {
  using Lookup = std::string_view (*)(std::string_view);
  const auto lookup = reinterpret_cast<Lookup>(image.base + table.lookup);
  const std::string_view known = lookup(kKnownAsset);
  std::uint32_t count = 0;
  CloudAsset* rows = nullptr;
  std::memcpy(&count, At(image, table.map), sizeof count);
  std::memcpy(&rows, At(image, table.map + table.rows), sizeof rows);
  if (known.empty() || rows == nullptr || count > kMostRows) {
    return std::nullopt;
  }
  bool known_row = false;
  for (std::uint32_t i = 0; i < count; ++i) {
    if (!StartsWith(image, rows[i].name, kLocalScheme) ||
        !StartsWith(image, rows[i].address, kCloudScheme)) {
      return std::nullopt;
    }
    known_row |= rows[i].name == kKnownAsset &&
                 rows[i].address.data() == known.data();
  }
  if (!known_row) {
    return std::nullopt;
  }
  std::size_t kept = 0;
  for (std::uint32_t i = 0; i < count; ++i) {
    if (has_local(rows[i].name.substr(kLocalScheme.size()))) {
      rows[i].address = rows[i].address.substr(0, 0);
      ++kept;
    }
  }
  return kept;
}

void KeepModAssetsLocal(std::uintptr_t base,
                        const std::filesystem::path& cache_file,
                        HasLocalAsset has_local) {
  const std::optional<RobloxImage> image = ReadRobloxImage(base);
  if (!image) {
    return;
  }
  const std::string build_id = RobloxBuildId(*image);
  const CachedCodeSite cached = build_id.empty()
                                    ? CachedCodeSite{}
                                    : ReadCodeSiteCache(cache_file, build_id);
  std::optional<CloudAssetTable> table;
  if (cached.rva) {
    table = FindCloudAssetTable(*image, cached.rva);
  }
  if (!table && (!cached.known || cached.rva)) {
    table = FindCloudAssetTable(*image, std::nullopt);
    if (!build_id.empty()) {
      WriteCodeSiteCache(cache_file, build_id,
                         table ? std::optional<std::uintptr_t>(table->lookup)
                               : std::nullopt);
    }
  }
  const std::optional<std::size_t> kept =
      table ? KeepAssetsLocal(*image, *table, has_local) : std::nullopt;
  if (!kept) {
    std::fprintf(stderr,
                 "  [mods] the list of online files is not known in this Roblox "
                 "build, mods cannot replace its sounds\n");
  } else if (*kept != 0) {
    std::fprintf(stderr,
                 "  [mods] online files replaced from the mods folder: %zu\n",
                 *kept);
  }
}

}  // namespace runtime
}  // namespace blox7
