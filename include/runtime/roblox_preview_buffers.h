#ifndef BLOX7_RUNTIME_ROBLOX_PREVIEW_BUFFERS_H_
#define BLOX7_RUNTIME_ROBLOX_PREVIEW_BUFFERS_H_

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>

namespace blox7 {
namespace runtime {

bool IsPreviewBufferChoice(const std::uint8_t* code, std::size_t size,
                           std::size_t at);
std::optional<std::size_t> FindPreviewBufferChoice(const std::uint8_t* code,
                                                   std::size_t size);
bool KeepPreviewBuffersApart(std::uintptr_t base,
                             const std::filesystem::path& cache_file);

}  // namespace runtime
}  // namespace blox7

#endif  // BLOX7_RUNTIME_ROBLOX_PREVIEW_BUFFERS_H_
