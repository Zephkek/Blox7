#include "runtime/roblox_start_input.h"

#include <cstdio>
#include <cstring>
#include <string>

#include "runtime/roblox_code_site.h"

namespace blox7 {
namespace runtime {
namespace {

constexpr std::size_t kReach = 0x100;
constexpr std::size_t kStoreSize = 10;
constexpr std::uint8_t kRexB = 0x41;
constexpr std::uint32_t kMouseWheel = 3;
constexpr std::uint32_t kTouch = 7;
constexpr std::uint32_t kGamepad1 = 12;

struct Store {
  std::size_t value_at = 0;
  std::uint8_t rex = 0;
  std::uint8_t modrm = 0;
  std::uint32_t disp = 0;
  std::uint32_t value = 0;

  bool SameField(const Store& other) const {
    return rex == other.rex && modrm == other.modrm && disp == other.disp;
  }
};

std::optional<Store> StoreAt(const std::uint8_t* code, std::size_t size,
                             std::size_t at) {
  Store store;
  std::size_t opcode = at;
  if (opcode < size && code[opcode] == kRexB) {
    store.rex = kRexB;
    ++opcode;
  }
  if (opcode >= size || size - opcode < kStoreSize || code[opcode] != 0xC7 ||
      (code[opcode + 1] & 0xF8) != 0x80 || (code[opcode + 1] & 7) == 4) {
    return std::nullopt;
  }
  store.modrm = code[opcode + 1];
  std::memcpy(&store.disp, code + opcode + 2, sizeof store.disp);
  std::memcpy(&store.value, code + opcode + 6, sizeof store.value);
  store.value_at = opcode + 6;
  return store;
}

struct Branch {
  std::size_t next = 0;
  std::size_t target = 0;
};

std::optional<Branch> BranchAt(const std::uint8_t* code, std::size_t size,
                               std::size_t at) {
  if (at >= size || size - at < 2) {
    return std::nullopt;
  }
  Branch branch;
  std::int64_t offset = 0;
  if (code[at] == 0x74 || code[at] == 0x75) {
    branch.next = at + 2;
    offset = static_cast<std::int8_t>(code[at + 1]);
  } else if (size - at >= 6 && code[at] == 0x0F &&
             (code[at + 1] == 0x84 || code[at + 1] == 0x85)) {
    branch.next = at + 6;
    std::int32_t rel32 = 0;
    std::memcpy(&rel32, code + at + 2, sizeof rel32);
    offset = rel32;
  } else {
    return std::nullopt;
  }
  const std::int64_t target = static_cast<std::int64_t>(branch.next) + offset;
  if (target < 0 || static_cast<std::uint64_t>(target) >= size) {
    return std::nullopt;
  }
  branch.target = static_cast<std::size_t>(target);
  return branch;
}

}  // namespace

bool IsTouchStart(const std::uint8_t* code, std::size_t size, std::size_t at) {
  const std::optional<Store> touch = StoreAt(code, size, at);
  if (!touch || touch->value != kTouch) {
    return false;
  }
  const std::size_t from = at > kReach ? at - kReach : 0;
  const std::size_t to = size - at > kReach ? at + kReach : size;
  for (std::size_t jump = from; jump < to; ++jump) {
    const std::optional<Branch> branch = BranchAt(code, size, jump);
    if (!branch || (branch->target != at && branch->next != at)) {
      continue;
    }
    const std::optional<Store> gamepad = StoreAt(
        code, size, branch->target == at ? branch->next : branch->target);
    if (gamepad && gamepad->value == kGamepad1 && gamepad->SameField(*touch)) {
      return true;
    }
  }
  return false;
}

std::optional<std::size_t> FindTouchStart(const std::uint8_t* code,
                                          std::size_t size) {
  std::optional<std::size_t> found;
  bool twice = false;
  const auto consider = [&](std::size_t at) {
    if (IsTouchStart(code, size, at)) {
      twice = twice || found.has_value();
      found = at;
    }
  };
  for (std::size_t opcode = 0; opcode < size; ++opcode) {
    const void* hit = std::memchr(code + opcode, 0xC7, size - opcode);
    if (hit == nullptr) {
      break;
    }
    opcode =
        static_cast<std::size_t>(static_cast<const std::uint8_t*>(hit) - code);
    consider(opcode);
    if (opcode > 0 && code[opcode - 1] == kRexB) {
      consider(opcode - 1);
    }
  }
  return twice ? std::nullopt : found;
}

void StartGamesOnMouse(std::uintptr_t base,
                       const std::filesystem::path& cache_file) {
  const std::optional<RobloxImage> image = ReadRobloxImage(base);
  if (!image) {
    return;
  }
  const Elf64_Phdr* text = image->text;
  auto* code = reinterpret_cast<std::uint8_t*>(base + text->p_vaddr);
  const std::size_t size = text->p_filesz;
  const std::string build_id = RobloxBuildId(*image);
  const CachedCodeSite cached =
      build_id.empty() ? CachedCodeSite{} : ReadCodeSiteCache(cache_file, build_id);
  std::optional<std::size_t> at;
  if (cached.rva && *cached.rva >= text->p_vaddr &&
      IsTouchStart(code, size, *cached.rva - text->p_vaddr)) {
    at = *cached.rva - text->p_vaddr;
  } else if (!cached.known || cached.rva) {
    at = FindTouchStart(code, size);
    if (!build_id.empty()) {
      WriteCodeSiteCache(cache_file, build_id,
                         at ? std::optional<std::uintptr_t>(text->p_vaddr + *at)
                            : std::nullopt);
    }
  }
  if (!at) {
    std::fprintf(stderr,
                 "  [input] games start with touch input, no touch start "
                 "found in this Roblox build\n");
    return;
  }
  const auto rva = static_cast<std::size_t>(text->p_vaddr + *at);
  const std::optional<Store> touch = StoreAt(code, size, *at);
  const std::uint8_t mouse_wheel = kMouseWheel;
  if (!touch || !WriteCode(code + touch->value_at, &mouse_wheel, 1)) {
    std::fprintf(stderr,
                 "  [input] games start with touch input, +0x%zx cannot be "
                 "written\n",
                 rva);
    return;
  }
  std::fprintf(stderr, "  [input] games start with mouse input (+0x%zx)\n",
               rva);
}

}  // namespace runtime
}  // namespace blox7
