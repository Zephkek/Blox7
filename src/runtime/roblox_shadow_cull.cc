#include "runtime/roblox_shadow_cull.h"

#include <elf.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <utility>

namespace blox7 {
namespace runtime {
namespace {

constexpr std::uint8_t kSizeCull = 0x20;
constexpr std::uint8_t kNodeCull = 0x24;
constexpr std::int32_t kTreeStride = 0x80;
constexpr std::size_t kLongestLoads = 14;
constexpr std::size_t kNoMoves = static_cast<std::size_t>(-1);
constexpr float kUltraOverLowest = 2.0f / 8.0f;

struct Load {
  std::uint8_t xmm = 0;
  std::uint8_t base = 0;
  std::uint8_t disp = 0;
  std::size_t size = 0;
};

struct Lea {
  std::uint8_t base = 0;
  std::int32_t disp = 0;
  std::size_t size = 0;
};

std::optional<Load> ReadLoad(const std::uint8_t* code, std::size_t left) {
  if (left < 5 || code[0] != 0xF3) {
    return std::nullopt;
  }
  std::size_t at = 1;
  std::uint8_t high = 0;
  if (code[at] == 0x41) {
    high = 8;
    ++at;
  }
  if (left < at + 4 || code[at] != 0x0F || code[at + 1] != 0x10) {
    return std::nullopt;
  }
  const std::uint8_t modrm = code[at + 2];
  if ((modrm >> 6) != 1) {
    return std::nullopt;
  }
  at += 3;
  if ((modrm & 7) == 4) {
    if (left < at + 2 || code[at] != 0x24) {
      return std::nullopt;
    }
    ++at;
  }
  Load load;
  load.xmm = static_cast<std::uint8_t>((modrm >> 3) & 7);
  load.base = static_cast<std::uint8_t>((modrm & 7) | high);
  load.disp = code[at];
  load.size = at + 1;
  return load;
}

std::optional<std::pair<std::uint8_t, std::size_t>> ReadLoads(
    const std::uint8_t* code, std::size_t left) {
  const std::optional<Load> first = ReadLoad(code, left);
  if (!first) {
    return std::nullopt;
  }
  const std::optional<Load> second =
      ReadLoad(code + first->size, left - first->size);
  if (!second || second->base != first->base) {
    return std::nullopt;
  }
  const bool size_first = first->xmm == 1 && first->disp == kSizeCull &&
                          second->xmm == 0 && second->disp == kNodeCull;
  const bool node_first = first->xmm == 0 && first->disp == kNodeCull &&
                          second->xmm == 1 && second->disp == kSizeCull;
  if (!size_first && !node_first) {
    return std::nullopt;
  }
  return std::make_pair(first->base, first->size + second->size);
}

std::optional<Lea> ReadLeaRdi(const std::uint8_t* code, std::size_t left) {
  if (left < 7 || (code[0] != 0x48 && code[0] != 0x49) || code[1] != 0x8D) {
    return std::nullopt;
  }
  const std::uint8_t modrm = code[2];
  if ((modrm >> 6) != 2 || ((modrm >> 3) & 7) != 7) {
    return std::nullopt;
  }
  std::size_t at = 3;
  if ((modrm & 7) == 4) {
    if (code[3] != 0x24) {
      return std::nullopt;
    }
    at = 4;
  }
  if (left < at + 4) {
    return std::nullopt;
  }
  Lea lea;
  lea.base = static_cast<std::uint8_t>((modrm & 7) | ((code[0] & 1) << 3));
  std::memcpy(&lea.disp, code + at, sizeof lea.disp);
  lea.size = at + 4;
  return lea;
}

std::optional<std::uintptr_t> ReadCall(const std::uint8_t* code,
                                       std::size_t left,
                                       std::uintptr_t vaddr) {
  if (left < 5 || code[0] != 0xE8) {
    return std::nullopt;
  }
  std::int32_t displacement = 0;
  std::memcpy(&displacement, code + 1, sizeof displacement);
  return static_cast<std::uintptr_t>(static_cast<std::int64_t>(vaddr + 5) +
                                     displacement);
}

std::size_t SkipMoves(const std::uint8_t* code, std::size_t left) {
  std::size_t at = 0;
  while (left - at >= 3 && (code[at] & 0xFA) == 0x48 && code[at + 1] == 0x89 &&
         (code[at + 2] >> 6) == 3) {
    const std::uint8_t source = static_cast<std::uint8_t>(
        ((code[at + 2] >> 3) & 7) | ((code[at] & 4) << 1));
    if (source == 0 || at >= 12) {
      return kNoMoves;
    }
    at += 3;
  }
  return at;
}

std::size_t WriteFlagTest(std::uint8_t params, std::uint8_t* out) {
  std::size_t at = 0;
  if (params >= 8) {
    out[at++] = 0x41;
  }
  out[at++] = 0x80;
  const std::uint8_t low = params & 7;
  if (low == 5) {
    out[at++] = 0x7D;
    out[at++] = 0x00;
  } else {
    out[at++] = static_cast<std::uint8_t>(0x38 | low);
    if (low == 4) {
      out[at++] = 0x24;
    }
  }
  out[at++] = 0x00;
  return at;
}

std::optional<ShadowCullSite> MatchAt(const RobloxImage& image,
                                      std::uintptr_t loads) {
  const Elf64_Phdr& text = *image.text;
  if (loads < text.p_vaddr + 16 || loads - text.p_vaddr >= text.p_filesz) {
    return std::nullopt;
  }
  const auto* code = reinterpret_cast<const std::uint8_t*>(image.base) +
                     text.p_vaddr;
  const std::size_t size = text.p_filesz;
  const std::size_t at = loads - text.p_vaddr;
  const auto pair = ReadLoads(code + at, size - at);
  if (!pair || pair->second < kJumpSize || pair->second > kLongestLoads) {
    return std::nullopt;
  }
  const std::uint8_t params = pair->first;
  std::optional<Lea> lea;
  std::size_t lea_at = 0;
  for (const std::size_t length : {std::size_t{7}, std::size_t{8}}) {
    if (at < length + 5) {
      continue;
    }
    const std::optional<Lea> candidate =
        ReadLeaRdi(code + at - length, length);
    if (candidate && candidate->size == length) {
      lea = candidate;
      lea_at = at - length;
      break;
    }
  }
  if (!lea) {
    return std::nullopt;
  }
  const std::optional<std::uintptr_t> tree =
      ReadCall(code + lea_at - 5, 5, text.p_vaddr + lea_at - 5);
  if (!tree) {
    return std::nullopt;
  }
  std::size_t next = at + pair->second;
  std::size_t moves = SkipMoves(code + next, size - next);
  if (moves == kNoMoves) {
    return std::nullopt;
  }
  next += moves;
  if (ReadCall(code + next, size - next, text.p_vaddr + next) != tree) {
    return std::nullopt;
  }
  next += 5;
  std::uint8_t test[8];
  const std::size_t test_size = WriteFlagTest(params, test);
  if (size - next < test_size + 6 ||
      std::memcmp(code + next, test, test_size) != 0) {
    return std::nullopt;
  }
  next += test_size;
  std::uintptr_t skip = 0;
  if (code[next] == 0x74) {
    skip = text.p_vaddr + next + 2 + static_cast<std::int8_t>(code[next + 1]);
    next += 2;
  } else if (code[next] == 0x0F && code[next + 1] == 0x84) {
    std::int32_t displacement = 0;
    std::memcpy(&displacement, code + next + 2, sizeof displacement);
    skip = static_cast<std::uintptr_t>(
        static_cast<std::int64_t>(text.p_vaddr + next + 6) + displacement);
    next += 6;
  } else {
    return std::nullopt;
  }
  const std::optional<Lea> last = ReadLeaRdi(code + next, size - next);
  if (!last || last->base != lea->base ||
      last->disp != lea->disp + kTreeStride) {
    return std::nullopt;
  }
  next += last->size;
  const auto last_pair = ReadLoads(code + next, size - next);
  if (!last_pair || last_pair->first != params) {
    return std::nullopt;
  }
  next += last_pair->second;
  moves = SkipMoves(code + next, size - next);
  if (moves == kNoMoves) {
    return std::nullopt;
  }
  next += moves;
  if (ReadCall(code + next, size - next, text.p_vaddr + next) != tree ||
      skip != text.p_vaddr + next + 5) {
    return std::nullopt;
  }
  ShadowCullSite site;
  site.loads = loads;
  site.size = pair->second;
  site.params = params;
  return site;
}

std::optional<ShadowCullSite> Scan(const RobloxImage& image) {
  const Elf64_Phdr& text = *image.text;
  const auto* code = reinterpret_cast<const std::uint8_t*>(image.base) +
                     text.p_vaddr;
  const std::size_t size = text.p_filesz;
  std::optional<ShadowCullSite> found;
  for (std::size_t at = 16; at < size;) {
    const void* hit = std::memchr(code + at, 0xF3, size - at);
    if (hit == nullptr) {
      break;
    }
    at = static_cast<std::size_t>(static_cast<const std::uint8_t*>(hit) -
                                  code);
    if (const std::optional<ShadowCullSite> site =
            MatchAt(image, text.p_vaddr + at)) {
      if (found) {
        return std::nullopt;
      }
      found = site;
    }
    ++at;
  }
  return found;
}

}  // namespace

std::optional<ShadowCullSite> FindShadowCullSite(
    const RobloxImage& image, std::optional<std::uintptr_t> loads) {
  return loads ? MatchAt(image, *loads) : Scan(image);
}

bool KeepMovingCastersInShadowMaps(const RobloxImage& image,
                                   const ShadowCullSite& site) {
  auto* loads = reinterpret_cast<std::uint8_t*>(image.base + site.loads);
  const auto page_size = static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
  void* memory = mmap(nullptr, page_size, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (memory == MAP_FAILED) {
    return false;
  }
  auto* code = static_cast<std::uint8_t*>(memory);
  std::memcpy(code, loads, site.size);
  std::size_t at = site.size;
  at += WriteFlagTest(site.params, code + at);
  const std::uint8_t scale_shadow_views[] = {0x75, 0x08, 0xF3, 0x0F, 0x59, 0x0D};
  std::memcpy(code + at, scale_shadow_views, sizeof scale_shadow_views);
  const std::size_t scale_from = at + sizeof scale_shadow_views + 4;
  at = scale_from;
  WriteJump(code + at, loads + site.size);
  at += kJumpSize;
  at = (at + 3) & ~std::size_t{3};
  const auto scale = static_cast<std::int32_t>(at - scale_from);
  std::memcpy(code + scale_from - 4, &scale, sizeof scale);
  std::memcpy(code + at, &kUltraOverLowest, sizeof kUltraOverLowest);
  at += sizeof kUltraOverLowest;
  if (mprotect(memory, page_size, PROT_READ | PROT_EXEC) != 0) {
    munmap(memory, page_size);
    return false;
  }
  __builtin___clear_cache(reinterpret_cast<char*>(code),
                          reinterpret_cast<char*>(code + at));
  std::uint8_t patch[kLongestLoads];
  std::memset(patch, 0xCC, sizeof patch);
  WriteJump(patch, code);
  return WriteCode(loads, patch, site.size);
}

void KeepCharacterShadows(std::uintptr_t base,
                          const std::filesystem::path& cache_file) {
  const std::optional<RobloxImage> image = ReadRobloxImage(base);
  if (!image) {
    return;
  }
  const std::string build_id = RobloxBuildId(*image);
  const CachedCodeSite cached = build_id.empty()
                                    ? CachedCodeSite{}
                                    : ReadCodeSiteCache(cache_file, build_id);
  std::optional<ShadowCullSite> site;
  if (cached.rva) {
    site = FindShadowCullSite(*image, cached.rva);
  }
  if (!site && (!cached.known || cached.rva)) {
    site = FindShadowCullSite(*image, std::nullopt);
    if (!build_id.empty()) {
      WriteCodeSiteCache(cache_file, build_id,
                         site ? std::optional<std::uintptr_t>(site->loads)
                              : std::nullopt);
    }
  }
  if (!site) {
    std::fprintf(stderr,
                 "  [render] shadow culling is not known in this Roblox "
                 "build, characters can lose their shadow below quality 10\n");
    return;
  }
  if (!KeepMovingCastersInShadowMaps(*image, *site)) {
    std::fprintf(stderr,
                 "  [render] shadow culling could not be changed, characters "
                 "can lose their shadow below quality 10\n");
  }
}

}  // namespace runtime
}  // namespace blox7
