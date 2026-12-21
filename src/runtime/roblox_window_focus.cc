#include "runtime/roblox_window_focus.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <string>
#include <vector>

namespace blox7 {
namespace runtime {
namespace {

constexpr std::uintptr_t kReaches[] = {0x4000, 0x100000};
constexpr std::size_t kStateReach = 0x60;
constexpr std::size_t kLongestStore = 7;

std::uintptr_t RelativeTarget(const RobloxImage& image, std::uintptr_t vaddr) {
  std::int32_t offset = 0;
  std::memcpy(&offset, At(image, vaddr), sizeof offset);
  return static_cast<std::uintptr_t>(static_cast<std::int64_t>(vaddr + 4) +
                                     offset);
}

std::optional<CodeRange> FunctionAt(const RobloxImage& image,
                                    std::uintptr_t vaddr) {
  const std::optional<CodeRange> function = FunctionAround(image, vaddr);
  if (!function || function->start != vaddr ||
      !InText(image, vaddr, function->end - vaddr)) {
    return std::nullopt;
  }
  return function;
}

std::optional<CodeRange> NextCall(const RobloxImage& image,
                                  const CodeRange& code) {
  for (std::uintptr_t at = code.start; at + 5 <= code.end; ++at) {
    if (*At(image, at) != 0xE8) {
      continue;
    }
    const std::optional<CodeRange> called =
        FunctionAt(image, RelativeTarget(image, at + 1));
    if (called) {
      return called;
    }
  }
  return std::nullopt;
}

std::optional<CodeRange> ReadMouseMove(const RobloxImage& image,
                                       const CodeRange& exported,
                                       WindowFocusSite* site) {
  static const std::uint8_t kLoadId[] = {0x48, 0x8D, 0x35};
  static const std::uint8_t kPassWindow[] = {0x48, 0x89, 0xC7};
  for (std::uintptr_t at = exported.start; at + 20 <= exported.end; ++at) {
    const std::uint8_t* code = At(image, at);
    if (code[0] != 0xBF || code[5] != 0xE8 ||
        std::memcmp(code + 10, kLoadId, sizeof kLoadId) != 0 ||
        std::memcmp(code + 17, kPassWindow, sizeof kPassWindow) != 0) {
      continue;
    }
    std::memcpy(&site->window, code + 1, sizeof site->window);
    site->main_window = RelativeTarget(image, at + 6);
    site->window_id = RelativeTarget(image, at + 13);
    if (!FunctionAt(image, site->main_window) ||
        !InData(image, site->window_id, sizeof(std::string))) {
      return std::nullopt;
    }
    return NextCall(image, {at + 20, exported.end});
  }
  return std::nullopt;
}

int StateRegister(const std::uint8_t* code, std::size_t size) {
  static const std::uint8_t kTwo[] = {2, 0, 0, 0};
  for (std::size_t at = 0; at + 9 <= size; ++at) {
    const bool high = code[at] == 0x41;
    const std::uint8_t* move = code + at + high;
    const std::uint8_t* subtract = move + 5 + high;
    const int low = move[0] & 7;
    if ((move[0] & 0xF8) == 0xB8 &&
        std::memcmp(move + 1, kTwo, sizeof kTwo) == 0 &&
        (!high || subtract[-1] == 0x41) && subtract[0] == 0x29 &&
        subtract[1] == (0xC8 | low)) {
      return high ? low + 8 : low;
    }
  }
  return -1;
}

bool StoresState(const std::uint8_t* code, int state) {
  if (state >= 8 && *code++ != 0x44) {
    return false;
  }
  if (code[0] != 0x89 || code[1] != (state & 7) << 3) {
    return false;
  }
  code += 2;
  if ((*code & 0xFB) == 0x40) {
    ++code;
  }
  return code[0] == 0x88 && (code[1] & 0xC7) == 0x40;
}

bool Calls(const RobloxImage& image, const CodeRange& function,
           std::uintptr_t target) {
  for (std::uintptr_t at = function.start; at + 5 <= function.end; ++at) {
    if (*At(image, at) == 0xE8 && RelativeTarget(image, at + 1) == target) {
      return true;
    }
  }
  return false;
}

bool ChangesFocus(const RobloxImage& image, const CodeRange& function,
                  const CodeRange& mouse) {
  const std::size_t size = function.end - function.start;
  if (!InText(image, function.start, size)) {
    return false;
  }
  const std::uint8_t* code = At(image, function.start);
  const int state = StateRegister(code, std::min(size, kStateReach));
  if (state < 0) {
    return false;
  }
  for (std::size_t at = 0; at + 5 + kLongestStore <= size; ++at) {
    if (code[at] == 0xE8 && StoresState(code + at + 5, state) &&
        Calls(image, mouse, RelativeTarget(image, function.start + at + 1))) {
      return true;
    }
  }
  return false;
}

std::vector<std::uintptr_t> FindChanges(const RobloxImage& image,
                                        const CodeRange& mouse,
                                        std::uintptr_t reach) {
  std::vector<std::uintptr_t> found;
  std::optional<CodeRange> function = FunctionAround(image, mouse.start - 1);
  while (function && mouse.start - function->start <= reach) {
    if (ChangesFocus(image, *function, mouse)) {
      found.push_back(function->start);
    }
    function = FunctionAround(image, function->start - 1);
  }
  function = FunctionAround(image, mouse.end);
  while (function && function->start - mouse.end <= reach) {
    if (ChangesFocus(image, *function, mouse)) {
      found.push_back(function->start);
    }
    function = FunctionAround(image, function->end);
  }
  return found;
}

}  // namespace

std::optional<WindowFocusSite> FindWindowFocusSite(const RobloxImage& image,
                                                   std::uintptr_t mouse_move) {
  const std::optional<CodeRange> exported = FunctionAt(image, mouse_move);
  WindowFocusSite site;
  const std::optional<CodeRange> mouse =
      exported ? ReadMouseMove(image, *exported, &site) : std::nullopt;
  if (!mouse) {
    return std::nullopt;
  }
  std::vector<std::uintptr_t> found;
  for (std::size_t i = 0; i < std::size(kReaches) && found.empty(); ++i) {
    found = FindChanges(image, *mouse, kReaches[i]);
  }
  if (found.size() != 1) {
    return std::nullopt;
  }
  site.change = found.front();
  return site;
}

void ChangeWindowFocus(const RobloxImage& image, const WindowFocusSite& site,
                       bool focused) {
  using MainWindow = void* (*)(std::int32_t);
  using Change = void (*)(void*, const void*, void*, std::int32_t);
  const auto main_window =
      reinterpret_cast<MainWindow>(image.base + site.main_window);
  const auto change = reinterpret_cast<Change>(image.base + site.change);
  void* const window = main_window(site.window);
  if (window != nullptr) {
    change(window, At(image, site.window_id), nullptr, focused ? 1 : 0);
  }
}

}  // namespace runtime
}  // namespace blox7
