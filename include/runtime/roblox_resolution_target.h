#ifndef BLOX7_RUNTIME_ROBLOX_RESOLUTION_TARGET_H_
#define BLOX7_RUNTIME_ROBLOX_RESOLUTION_TARGET_H_

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>

namespace blox7 {
namespace runtime {

bool IsFrameCapTarget(const std::uint8_t* code, std::size_t size,
                      std::size_t at);
std::optional<std::size_t> FindFrameCapTarget(const std::uint8_t* code,
                                              std::size_t size);
bool KeepResolutionOffFrameCap(std::uintptr_t base,
                               const std::filesystem::path& cache_file);

}  // namespace runtime
}  // namespace blox7

#endif  // BLOX7_RUNTIME_ROBLOX_RESOLUTION_TARGET_H_
