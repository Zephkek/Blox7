#include "runtime/roblox_preview_buffers.h"

#include <cstdio>
#include <cstring>
#include <iterator>
#include <string>

#include "runtime/roblox_code_site.h"

namespace blox7 {
namespace runtime {
namespace {

constexpr std::size_t kSizesReach = 0x180;
constexpr std::size_t kTwoReach = 12;
constexpr std::uint8_t kRexB = 0x41;
constexpr std::uint8_t kJumpEqual = 0x74;
constexpr std::uint8_t kJumpEqualNear = 0x84;
constexpr std::uint32_t kPreviewSizes[] = {0x81, 0x101, 0x201};

struct Compare {
  std::size_t next = 0;
  std::uint8_t rex = 0;
  std::uint8_t modrm = 0;
  std::uint8_t value = 0;
};

std::optional<Compare> CompareAt(const std::uint8_t* code, std::size_t size,
                                 std::size_t at) {
  Compare compare;
  if (at < size && code[at] == kRexB) {
    compare.rex = kRexB;
    ++at;
  } else if (at > 0 && at <= size && code[at - 1] == kRexB) {
    return std::nullopt;
  }
  if (at >= size || size - at < 3 || code[at] != 0x83 ||
      (code[at + 1] & 0xF8) != 0xF8) {
    return std::nullopt;
  }
  compare.modrm = code[at + 1];
  compare.value = code[at + 2];
  compare.next = at + 3;
  return compare;
}

std::optional<std::size_t> JumpAt(const std::uint8_t* code, std::size_t size,
                                  std::size_t at, std::size_t* next) {
  if (at < size && size - at >= 2 && code[at] == kJumpEqual) {
    *next = at + 2;
    return at;
  }
  if (at < size && size - at >= 6 && code[at] == 0x0F &&
      code[at + 1] == kJumpEqualNear) {
    *next = at + 6;
    return at + 1;
  }
  return std::nullopt;
}

bool ComparesSizes(const std::uint8_t* code, std::size_t from, std::size_t to) {
  std::size_t wanted = 0;
  for (std::size_t at = from; at + 5 <= to; ++at) {
    const bool short_form = code[at] == 0x3D;
    const bool long_form = code[at] == 0x81 && (code[at + 1] & 0xF8) == 0xF8;
    if (!short_form && (!long_form || at + 6 > to)) {
      continue;
    }
    std::uint32_t value = 0;
    std::memcpy(&value, code + at + (short_form ? 1 : 2), sizeof value);
    if (value == kPreviewSizes[wanted] && ++wanted == std::size(kPreviewSizes)) {
      return true;
    }
  }
  return false;
}

std::size_t JumpOpcode(const std::uint8_t* code, std::size_t size,
                       std::size_t at) {
  std::size_t next = 0;
  return *JumpAt(code, size, CompareAt(code, size, at)->next, &next);
}

}  // namespace

bool IsPreviewBufferChoice(const std::uint8_t* code, std::size_t size,
                           std::size_t at) {
  const std::optional<Compare> four = CompareAt(code, size, at);
  std::size_t next = 0;
  if (!four || four->value != 4 || !JumpAt(code, size, four->next, &next)) {
    return false;
  }
  for (std::size_t skip = 0; skip <= kTwoReach; ++skip) {
    const std::optional<Compare> two = CompareAt(code, size, next + skip);
    if (two && two->rex == four->rex && two->modrm == four->modrm &&
        two->value == 2) {
      return ComparesSizes(code, at > kSizesReach ? at - kSizesReach : 0, at);
    }
  }
  return false;
}

std::optional<std::size_t> FindPreviewBufferChoice(const std::uint8_t* code,
                                                   std::size_t size) {
  std::optional<std::size_t> found;
  for (std::size_t opcode = 0; opcode < size; ++opcode) {
    const void* hit = std::memchr(code + opcode, 0x83, size - opcode);
    if (hit == nullptr) {
      break;
    }
    opcode =
        static_cast<std::size_t>(static_cast<const std::uint8_t*>(hit) - code);
    const std::size_t at =
        opcode > 0 && code[opcode - 1] == kRexB ? opcode - 1 : opcode;
    if (!IsPreviewBufferChoice(code, size, at)) {
      continue;
    }
    if (found) {
      return std::nullopt;
    }
    found = at;
  }
  return found;
}

bool KeepPreviewBuffersApart(std::uintptr_t base,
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
      IsPreviewBufferChoice(code, size, *cached.rva - text->p_vaddr)) {
    at = *cached.rva - text->p_vaddr;
  } else if (!cached.known || cached.rva) {
    at = FindPreviewBufferChoice(code, size);
    if (!build_id.empty()) {
      WriteCodeSiteCache(cache_file, build_id,
                         at ? std::optional<std::uintptr_t>(text->p_vaddr + *at)
                            : std::nullopt);
    }
  }
  if (!at) {
    std::fprintf(stderr,
                 "  [graphics] 3D previews take up to 4x anti-aliasing in this "
                 "Roblox build\n");
    return false;
  }
  const std::size_t opcode = JumpOpcode(code, size, *at);
  const std::uint8_t at_least = code[opcode] - 1;
  const auto rva = static_cast<std::size_t>(text->p_vaddr + *at);
  if (!WriteCode(code + opcode, &at_least, 1)) {
    std::fprintf(stderr,
                 "  [graphics] 3D previews take up to 4x anti-aliasing, "
                 "+0x%zx cannot be written\n",
                 rva);
    return false;
  }
  std::fprintf(stderr, "  [graphics] 3D previews take 8x anti-aliasing (+0x%zx)\n",
               rva);
  return true;
}

}  // namespace runtime
}  // namespace blox7
