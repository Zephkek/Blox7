#include "runtime/roblox_mouse_lock.h"

#include <algorithm>
#include <cstddef>
#include <cstring>

namespace blox7 {
namespace runtime {
namespace {

constexpr std::size_t kExportBytes = 128;
constexpr std::size_t kReaderBytes = 96;
constexpr std::size_t kReaderPrologue = 16;
constexpr std::size_t kCompareReach = 32;
constexpr std::int32_t kLargestInput = 0x10000;
constexpr std::int32_t kLargestState = 0x1000;
constexpr int kRax = 0;
constexpr int kRsp = 4;
constexpr int kRdi = 7;

struct Code {
  const std::uint8_t* bytes = nullptr;
  std::size_t size = 0;
  std::uintptr_t vaddr = 0;
};

struct Load {
  int target = 0;
  std::int32_t offset = 0;
  std::size_t size = 0;
};

struct StateRead {
  int target = -1;
  std::int32_t offset = 0;
  std::size_t size = 0;
};

std::optional<Code> CodeAt(const RobloxImage& image, std::uintptr_t vaddr,
                           std::size_t size) {
  const Elf64_Phdr& text = *image.text;
  if (vaddr < text.p_vaddr || vaddr - text.p_vaddr >= text.p_filesz) {
    return std::nullopt;
  }
  return Code{reinterpret_cast<const std::uint8_t*>(image.base + vaddr),
              std::min<std::size_t>(size, text.p_filesz - (vaddr - text.p_vaddr)),
              vaddr};
}

std::int32_t Read32(const std::uint8_t* at) {
  std::int32_t value = 0;
  std::memcpy(&value, at, sizeof value);
  return value;
}

std::optional<std::uintptr_t> CallTarget(const Code& code, std::size_t at) {
  if (code.size < 5 || at > code.size - 5 || code.bytes[at] != 0xE8) {
    return std::nullopt;
  }
  return static_cast<std::uintptr_t>(
      static_cast<std::int64_t>(code.vaddr + at + 5) + Read32(code.bytes + at + 1));
}

std::optional<int> MoveFrom(const Code& code, std::size_t at, int source) {
  if (code.size < 3 || at > code.size - 3) {
    return std::nullopt;
  }
  const std::uint8_t rex = code.bytes[at];
  const std::uint8_t modrm = code.bytes[at + 2];
  if ((rex & 0xFA) != 0x48 || code.bytes[at + 1] != 0x89 || (modrm & 0xC0) != 0xC0) {
    return std::nullopt;
  }
  if ((((modrm >> 3) & 7) | ((rex & 0x04) << 1)) != source) {
    return std::nullopt;
  }
  return (modrm & 7) | ((rex & 0x01) << 3);
}

std::optional<Load> LoadFrom(const Code& code, std::size_t at, int base) {
  if (code.size < 7 || at > code.size - 7) {
    return std::nullopt;
  }
  const std::uint8_t rex = code.bytes[at];
  const std::uint8_t modrm = code.bytes[at + 2];
  if ((rex & 0xFA) != 0x48 || code.bytes[at + 1] != 0x8B || (modrm & 0xC0) != 0x80 ||
      (modrm & 7) == kRsp || ((modrm & 7) | ((rex & 0x01) << 3)) != base) {
    return std::nullopt;
  }
  return Load{((modrm >> 3) & 7) | ((rex & 0x04) << 1), Read32(code.bytes + at + 3), 7};
}

std::optional<StateRead> StateFrom(const Code& code, std::size_t at, int base) {
  std::size_t i = at;
  std::uint8_t rex = 0;
  if (i < code.size && (code.bytes[i] & 0xF0) == 0x40) {
    rex = code.bytes[i++];
  }
  if ((rex & 0x0A) != 0 || code.size < 7 || i > code.size - 7) {
    return std::nullopt;
  }
  const std::uint8_t opcode = code.bytes[i];
  const std::uint8_t modrm = code.bytes[i + 1];
  if ((modrm & 0xC0) != 0x80 || (modrm & 7) == kRsp ||
      ((modrm & 7) | ((rex & 0x01) << 3)) != base) {
    return std::nullopt;
  }
  const std::int32_t offset = Read32(code.bytes + i + 2);
  if (opcode == 0x8B) {
    return StateRead{((modrm >> 3) & 7) | ((rex & 0x04) << 1), offset, i + 6 - at};
  }
  if (opcode == 0x83 && ((modrm >> 3) & 7) == 7 && (rex & 0x04) == 0 &&
      code.bytes[i + 6] == kMouseLockedCenter) {
    return StateRead{-1, offset, i + 7 - at};
  }
  return std::nullopt;
}

bool SetsOnEqual(const Code& code, std::size_t at) {
  return code.size >= 2 && at <= code.size - 2 && code.bytes[at] == 0x0F &&
         code.bytes[at + 1] == 0x94;
}

bool ComparedWithCenter(const Code& code, std::size_t at, int target) {
  std::uint8_t compare[6] = {0x41, 0x83, static_cast<std::uint8_t>(0xF8 | (target & 7)),
                             kMouseLockedCenter, 0x0F, 0x94};
  const std::uint8_t* wanted = target >= 8 ? compare : compare + 1;
  const std::size_t size = target >= 8 ? 6 : 5;
  const std::size_t end = std::min(code.size, at + kCompareReach);
  for (std::size_t i = at; i + size <= end; ++i) {
    if (std::memcmp(code.bytes + i, wanted, size) == 0) {
      return true;
    }
  }
  return false;
}

bool Plausible(const MouseLockSite& site) {
  return site.input > 0 && site.input < kLargestInput && site.input % 8 == 0 &&
         site.state >= 0 && site.state < kLargestState && site.state % 4 == 0;
}

std::optional<MouseLockSite> StateBehind(const Code& code, std::size_t from, int window,
                                         MouseLockSite site) {
  std::optional<MouseLockSite> found;
  for (std::size_t at = from; at < code.size; ++at) {
    const std::optional<Load> load = LoadFrom(code, at, window);
    if (!load) {
      continue;
    }
    const std::size_t after = at + load->size;
    const std::optional<StateRead> state = StateFrom(code, after, load->target);
    if (!state) {
      continue;
    }
    const std::size_t next = after + state->size;
    const bool compared = state->target < 0 ? SetsOnEqual(code, next)
                                            : ComparedWithCenter(code, next, state->target);
    if (!compared) {
      continue;
    }
    if (found) {
      return std::nullopt;
    }
    site.input = load->offset;
    site.state = state->offset;
    found = site;
  }
  return found && Plausible(*found) ? found : std::nullopt;
}

std::optional<MouseLockSite> StateInReader(const Code& reader, MouseLockSite site) {
  const std::size_t end = std::min(reader.size, kReaderPrologue);
  for (std::size_t at = 0; at < end; ++at) {
    const std::optional<int> window = MoveFrom(reader, at, kRdi);
    if (window && *window != kRdi && *window != kRsp) {
      return StateBehind(reader, at + 3, *window, site);
    }
  }
  return std::nullopt;
}

}  // namespace

std::optional<MouseLockSite> FindMouseLockSite(const RobloxImage& image,
                                               std::uintptr_t locked_center) {
  const std::optional<Code> code = CodeAt(image, locked_center, kExportBytes);
  if (!code) {
    return std::nullopt;
  }
  std::optional<MouseLockSite> found;
  for (std::size_t at = 0; at + 10 <= code->size; ++at) {
    if (code->bytes[at] != 0xBF || code->bytes[at + 5] != 0xE8) {
      continue;
    }
    MouseLockSite site;
    site.window = Read32(code->bytes + at + 1);
    const std::optional<std::uintptr_t> main_window = CallTarget(*code, at + 5);
    if (!main_window || !CodeAt(image, *main_window, 1)) {
      continue;
    }
    site.main_window = *main_window;
    const std::size_t after = at + 10;
    const std::optional<int> window = MoveFrom(*code, after, kRax);
    if (!window || *window == kRsp) {
      continue;
    }
    std::optional<MouseLockSite> decoded;
    if (*window == kRdi) {
      const std::optional<std::uintptr_t> reader = CallTarget(*code, after + 3);
      const std::optional<Code> reader_code =
          reader ? CodeAt(image, *reader, kReaderBytes) : std::nullopt;
      if (reader_code) {
        decoded = StateInReader(*reader_code, site);
      }
    } else {
      decoded = StateBehind(*code, after + 3, *window, site);
    }
    if (decoded) {
      if (found) {
        return std::nullopt;
      }
      found = decoded;
    }
  }
  return found;
}

std::int32_t ReadMouseLock(const RobloxImage& image, const MouseLockSite& site) {
  using MainWindow = std::uint8_t* (*)(std::int32_t);
  const auto main_window = reinterpret_cast<MainWindow>(image.base + site.main_window);
  std::uint8_t* const window = main_window(site.window);
  if (window == nullptr) {
    return kMouseFree;
  }
  std::uint8_t* const input = __atomic_load_n(
      reinterpret_cast<std::uint8_t* const*>(window + site.input), __ATOMIC_ACQUIRE);
  if (input == nullptr) {
    return kMouseFree;
  }
  return __atomic_load_n(reinterpret_cast<const std::int32_t*>(input + site.state),
                         __ATOMIC_ACQUIRE);
}

}  // namespace runtime
}  // namespace blox7
