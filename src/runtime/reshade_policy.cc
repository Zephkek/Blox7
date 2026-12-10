#include "runtime/reshade_policy.h"

#define JSON_NOEXCEPTION 1
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>

namespace blox7 {
namespace runtime {
namespace {

constexpr char kAreaScale[] = "DFIntDebugAutomaticDRSAreaScaleOverrideTenths";
constexpr char kDpiScale[] = "DFFlagDisableDPIScale";

}  // namespace

bool MergeReShadeClientSettingsOverrides(bool reshade_loaded,
                                         std::string_view base_json,
                                         std::string* merged_json,
                                         bool* full_resolution,
                                         std::string* error) {
  if (merged_json == nullptr || full_resolution == nullptr) {
    if (error != nullptr) {
      *error = "ReShade client-settings output is required";
    }
    return false;
  }
  *full_resolution = false;
  nlohmann::json overrides = nlohmann::json::parse(
      base_json.empty() ? "{}" : base_json, nullptr, false, true);
  if (overrides.is_discarded() || !overrides.is_object()) {
    if (error != nullptr) {
      *error = "client-settings overrides must be a JSON object";
    }
    return false;
  }
  const auto picked = overrides.find(kAreaScale);
  if (!reshade_loaded || picked != overrides.end()) {
    *full_resolution =
        reshade_loaded &&
        ((picked->is_number_integer() && picked->get<int>() >= 10) ||
         (picked->is_string() && picked->get<std::string>() == "10"));
    merged_json->assign(base_json);
    return true;
  }
  overrides[kAreaScale] = "10";
  if (!overrides.contains(kDpiScale)) {
    overrides[kDpiScale] = "True";
  }
  *full_resolution = true;
  *merged_json = overrides.dump();
  return true;
}

}  // namespace runtime
}  // namespace blox7
