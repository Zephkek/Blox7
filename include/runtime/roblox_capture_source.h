#ifndef BLOX7_RUNTIME_ROBLOX_CAPTURE_SOURCE_H_
#define BLOX7_RUNTIME_ROBLOX_CAPTURE_SOURCE_H_

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>

#include "runtime/roblox_code_site.h"

namespace blox7 {
namespace runtime {

std::optional<std::uintptr_t> FindVtableByTypeName(const RobloxImage& image, const char* type_name);
std::optional<std::size_t> CaptureSourceStateOffset(const std::uint8_t* render_buffer,
                                                    std::size_t render_buffer_size, const std::uint8_t* poll,
                                                    std::size_t poll_size);
void* CaptureBufferFilter(void* render_buffer, std::size_t state_offset);
bool LetCaptureSourceRun(std::uintptr_t base, const std::filesystem::path& cache_file, const char* renderer);

}  // namespace runtime
}  // namespace blox7

#endif  // BLOX7_RUNTIME_ROBLOX_CAPTURE_SOURCE_H_
