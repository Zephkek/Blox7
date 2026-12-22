#ifndef BLOX7_RUNTIME_CLIENT_SETTINGS_PATCH_H_
#define BLOX7_RUNTIME_CLIENT_SETTINGS_PATCH_H_

#include <cstdint>
#include <string>
#include <string_view>

namespace blox7 {
namespace runtime {

std::string ApplyClientSettingsPatches(std::string_view server_json,
                                       std::string_view overrides_json,
                                       std::string_view patches_json,
                                       std::string *note);
std::string LimitForcedSamples(std::string_view overrides_json, int samples);
std::string LimitTextureBudget(std::string_view server_json,
                               std::string_view overrides_json,
                               std::uint64_t memory_mb, std::uint32_t most_mb,
                               std::string *note);

}  // namespace runtime
}  // namespace blox7

#endif  // BLOX7_RUNTIME_CLIENT_SETTINGS_PATCH_H_
