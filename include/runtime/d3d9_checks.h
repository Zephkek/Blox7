#ifndef BLOX7_RUNTIME_D3D9_CHECKS_H_
#define BLOX7_RUNTIME_D3D9_CHECKS_H_

#include <cstdint>
#include <string>
#include <string_view>

namespace blox7 {
namespace runtime {

bool ParseDirect3D9GpuChoice(std::string_view text, std::uint32_t* vendor,
                             std::uint32_t* device);
std::string Direct3D9MissingFeature(std::uint32_t features);
std::string Direct3D9DriverText(const std::uint32_t (&driver)[4]);

}  // namespace runtime
}  // namespace blox7

#endif  // BLOX7_RUNTIME_D3D9_CHECKS_H_
