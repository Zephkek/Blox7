#ifndef BLOX7_RUNTIME_RESHADE_POLICY_H_
#define BLOX7_RUNTIME_RESHADE_POLICY_H_

#include <string>
#include <string_view>

namespace blox7 {
namespace runtime {

bool MergeReShadeClientSettingsOverrides(bool reshade_loaded,
                                         std::string_view base_json,
                                         std::string* merged_json,
                                         bool* full_resolution,
                                         std::string* error);
std::string KeepIdlePagesSmooth(std::string_view overrides_json);

}  // namespace runtime
}  // namespace blox7

#endif  // BLOX7_RUNTIME_RESHADE_POLICY_H_
