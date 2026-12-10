#ifndef BLOX7_RUNTIME_ROBLOX_HARDWARE_CURSOR_H_
#define BLOX7_RUNTIME_ROBLOX_HARDWARE_CURSOR_H_

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>

#include "runtime/roblox_code_site.h"

namespace blox7 {
namespace runtime {

struct CursorFrame {
  std::uintptr_t entry = 0;
  std::size_t prologue = 0;
  std::uint32_t flags = 0;
  std::uint8_t hardware_bit = 0;
  std::uint32_t cursor = 0;
};

std::optional<CursorFrame> FindCursorFrame(
    const RobloxImage& image, std::optional<std::uintptr_t> entry);
void HandCursorToWindows(std::uintptr_t base,
                         const std::filesystem::path& cache_file);

}  // namespace runtime
}  // namespace blox7

#endif  // BLOX7_RUNTIME_ROBLOX_HARDWARE_CURSOR_H_
