#include "runtime/roblox_resolution_target.h"

#include <cstdio>
#include <cstring>
#include <string>

#include "runtime/roblox_code_site.h"

namespace blox7 {
namespace runtime {
namespace {

constexpr std::uint8_t kLevelBytes[] = {0x48, 0x6B, 0xC0, 0x38};
constexpr std::size_t kLongestSite = 32;
constexpr std::size_t kDivision = 16;
constexpr std::int32_t kFarthestJump = 0x400;
constexpr double kMillisecondsPerSecond = 1000.0;
constexpr std::uint8_t kAlways[] = {0x90, 0xE9};

bool IsRex(std::uint8_t byte) { return (byte & 0xF0) == 0x40; }

bool TakeScalarDouble(const std::uint8_t* code, std::size_t* at,
                      std::uint8_t opcode) {
  std::size_t next = *at;
  if (code[next++] != 0xF2) {
    return false;
  }
  if (IsRex(code[next])) {
    ++next;
  }
  if (code[next] != 0x0F || code[next + 1] != opcode) {
    return false;
  }
  *at = next + 2;
  return true;
}

bool DividesByCap(const std::uint8_t* code, std::size_t size, std::size_t at) {
  if (!TakeScalarDouble(code, &at, 0x10) || (code[at] & 0xC7) != 0x05) {
    return false;
  }
  std::int32_t distance = 0;
  std::memcpy(&distance, code + at + 1, sizeof distance);
  at += 5;
  const std::int64_t constant = static_cast<std::int64_t>(at) + distance;
  if (constant < 0 ||
      static_cast<std::size_t>(constant) > size - sizeof(double)) {
    return false;
  }
  double value = 0.0;
  std::memcpy(&value, code + constant, sizeof value);
  if (value != kMillisecondsPerSecond || !TakeScalarDouble(code, &at, 0x5E)) {
    return false;
  }
  ++at;
  return TakeScalarDouble(code, &at, 0x5F);
}

std::optional<std::size_t> CapJump(const std::uint8_t* code, std::size_t size,
                                   std::size_t at) {
  if (at > size || size - at < kLongestSite ||
      std::memcmp(code + at, kLevelBytes, sizeof kLevelBytes) != 0) {
    return std::nullopt;
  }
  std::size_t next = at + sizeof kLevelBytes;
  if (!TakeScalarDouble(code, &next, 0x10) || (code[next] & 0xC7) != 0x84) {
    return std::nullopt;
  }
  next += 6;
  const std::uint8_t rex = IsRex(code[next]) ? code[next++] : 0x40;
  const std::uint8_t modrm = code[next + 1];
  if (code[next] != 0x84 || modrm < 0xC0 ||
      ((modrm >> 3) & 7) != (modrm & 7) || ((rex >> 2) & 1) != (rex & 1) ||
      code[next + 2] != 0x0F || code[next + 3] != 0x84) {
    return std::nullopt;
  }
  const std::size_t jump = next + 2;
  std::int32_t distance = 0;
  std::memcpy(&distance, code + jump + 2, sizeof distance);
  const std::size_t from = jump + 6;
  if (distance < static_cast<std::int32_t>(kDivision) ||
      distance > kFarthestJump ||
      static_cast<std::size_t>(distance) + kDivision > size - from) {
    return std::nullopt;
  }
  const std::size_t to = from + static_cast<std::size_t>(distance);
  for (std::size_t in = from; in + kDivision <= to; ++in) {
    if (DividesByCap(code, size, in)) {
      return jump;
    }
  }
  return std::nullopt;
}

}  // namespace

bool IsFrameCapTarget(const std::uint8_t* code, std::size_t size,
                      std::size_t at) {
  return CapJump(code, size, at).has_value();
}

std::optional<std::size_t> FindFrameCapTarget(const std::uint8_t* code,
                                              std::size_t size) {
  std::optional<std::size_t> found;
  for (std::size_t at = 0; at < size; ++at) {
    const void* hit =
        memmem(code + at, size - at, kLevelBytes, sizeof kLevelBytes);
    if (hit == nullptr) {
      break;
    }
    at = static_cast<std::size_t>(static_cast<const std::uint8_t*>(hit) - code);
    if (!IsFrameCapTarget(code, size, at)) {
      continue;
    }
    if (found) {
      return std::nullopt;
    }
    found = at;
  }
  return found;
}

bool KeepResolutionOffFrameCap(std::uintptr_t base,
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
      IsFrameCapTarget(code, size, *cached.rva - text->p_vaddr)) {
    at = *cached.rva - text->p_vaddr;
  } else if (!cached.known || cached.rva) {
    at = FindFrameCapTarget(code, size);
    if (!build_id.empty()) {
      WriteCodeSiteCache(cache_file, build_id,
                         at ? std::optional<std::uintptr_t>(text->p_vaddr + *at)
                            : std::nullopt);
    }
  }
  if (!at) {
    std::fprintf(stderr,
                 "  [graphics] no fixed frame cap in this Roblox build's 3D "
                 "resolution\n");
    return false;
  }
  const auto rva = static_cast<std::size_t>(text->p_vaddr + *at);
  if (!WriteCode(code + *CapJump(code, size, *at), kAlways, sizeof kAlways)) {
    std::fprintf(stderr,
                 "  [graphics] the 3D resolution follows the frame cap: "
                 "+0x%zx cannot be written\n",
                 rva);
    return false;
  }
  std::fprintf(stderr,
               "  [graphics] the 3D resolution doesn't follow the frame cap "
               "(+0x%zx)\n",
               rva);
  return true;
}

}  // namespace runtime
}  // namespace blox7
