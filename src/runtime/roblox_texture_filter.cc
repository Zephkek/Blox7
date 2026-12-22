#include "runtime/roblox_texture_filter.h"

#include <cstdio>
#include <cstring>
#include <string>

#include "runtime/roblox_code_site.h"

namespace blox7 {
namespace runtime {
namespace {

constexpr std::uint8_t kSetAnisotropy[] = {0xBE, 0xFE, 0x84, 0x00, 0x00, 0xE8};
constexpr std::size_t kCallEnd = 10;
constexpr std::size_t kReach = 64;
constexpr std::size_t kCompare = 7;
constexpr std::size_t kJump = 2;
constexpr std::uint32_t kFarthestFlag = 0x1000;
constexpr std::uint8_t kNop[kJump] = {0x90, 0x90};

std::optional<std::size_t> CallAfter(const std::uint8_t* code, std::size_t size,
                                     std::size_t at) {
  const std::size_t end = size - at < kReach ? size : at + kReach;
  const void* hit = memmem(code + at, end - at, kSetAnisotropy,
                           sizeof kSetAnisotropy);
  if (hit == nullptr) {
    return std::nullopt;
  }
  return static_cast<std::size_t>(static_cast<const std::uint8_t*>(hit) - code);
}

}  // namespace

bool IsAnisotropyCheck(const std::uint8_t* code, std::size_t size,
                       std::size_t at) {
  if (at < kCompare || at >= size || size - at < kJump || code[at] != 0x74) {
    return false;
  }
  const std::uint8_t* compare = code + at - kCompare;
  std::uint32_t flag = 0;
  std::memcpy(&flag, compare + 2, sizeof flag);
  if (compare[0] != 0x80 || (compare[1] & 0xF8) != 0xB8 || compare[6] != 0 ||
      flag >= kFarthestFlag) {
    return false;
  }
  const std::optional<std::size_t> call = CallAfter(code, size, at);
  const std::size_t target = at + kJump + code[at + 1];
  return call && code[at + 1] < 0x80 && target >= *call + kCallEnd;
}

std::optional<std::size_t> FindAnisotropyCheck(const std::uint8_t* code,
                                               std::size_t size) {
  std::optional<std::size_t> call;
  for (std::size_t from = 0; from < size;) {
    const void* hit = memmem(code + from, size - from, kSetAnisotropy,
                             sizeof kSetAnisotropy);
    if (hit == nullptr) {
      break;
    }
    if (call) {
      return std::nullopt;
    }
    call = static_cast<std::size_t>(static_cast<const std::uint8_t*>(hit) - code);
    from = *call + 1;
  }
  if (!call) {
    return std::nullopt;
  }
  std::optional<std::size_t> found;
  for (std::size_t at = *call > kReach ? *call - kReach : 0; at < *call; ++at) {
    if (!IsAnisotropyCheck(code, size, at)) {
      continue;
    }
    if (found) {
      return std::nullopt;
    }
    found = at;
  }
  return found;
}

bool LetGlUseAnisotropy(std::uintptr_t base,
                        const std::filesystem::path& cache_file) {
  const std::optional<RobloxImage> image = ReadRobloxImage(base);
  if (!image) {
    return false;
  }
  const Elf64_Phdr* text = image->text;
  auto* code = reinterpret_cast<std::uint8_t*>(base + text->p_vaddr);
  const std::size_t size = text->p_filesz;
  const std::string build_id = RobloxBuildId(*image);
  const CachedCodeSite cached =
      build_id.empty() ? CachedCodeSite{} : ReadCodeSiteCache(cache_file, build_id);
  std::optional<std::size_t> at;
  if (cached.rva && *cached.rva >= text->p_vaddr &&
      IsAnisotropyCheck(code, size, *cached.rva - text->p_vaddr)) {
    at = *cached.rva - text->p_vaddr;
  } else if (!cached.known || cached.rva) {
    at = FindAnisotropyCheck(code, size);
    if (!build_id.empty()) {
      WriteCodeSiteCache(cache_file, build_id,
                         at ? std::optional<std::uintptr_t>(text->p_vaddr + *at)
                            : std::nullopt);
    }
  }
  if (!at) {
    std::fprintf(stderr,
                 "  [graphics] anisotropic filtering stays off on OpenGL ES: "
                 "this Roblox build looks different\n");
    return false;
  }
  if (!WriteCode(code + *at, kNop, sizeof kNop)) {
    std::fprintf(stderr,
                 "  [graphics] anisotropic filtering stays off on OpenGL ES: "
                 "+0x%zx cannot be written\n",
                 static_cast<std::size_t>(text->p_vaddr + *at));
    return false;
  }
  return true;
}

}  // namespace runtime
}  // namespace blox7
