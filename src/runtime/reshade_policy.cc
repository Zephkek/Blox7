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
constexpr char kIdlePageDelay[] = "DFIntRenderingThrottleDelayInMS";
constexpr char kTenMinutes[] = "600000";

void SetIdlePageDelay(nlohmann::json* overrides) {
  if (!overrides->contains(kIdlePageDelay)) {
    (*overrides)[kIdlePageDelay] = kTenMinutes;
  }
}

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
  if (!reshade_loaded) {
    merged_json->assign(base_json);
    return true;
  }
  const auto picked = overrides.find(kAreaScale);
  if (picked != overrides.end()) {
    *full_resolution =
        (picked->is_number_integer() && picked->get<int>() >= 10) ||
        (picked->is_string() && picked->get<std::string>() == "10");
  } else {
    overrides[kAreaScale] = "10";
    if (!overrides.contains(kDpiScale)) {
      overrides[kDpiScale] = "True";
    }
    *full_resolution = true;
  }
  SetIdlePageDelay(&overrides);
  *merged_json = overrides.dump();
  return true;
}

std::string KeepIdlePagesSmooth(std::string_view overrides_json) {
  nlohmann::json overrides = nlohmann::json::parse(
      overrides_json.empty() ? "{}" : overrides_json, nullptr, false, true);
  if (overrides.is_discarded() || !overrides.is_object()) {
    return std::string(overrides_json);
  }
  SetIdlePageDelay(&overrides);
  return overrides.dump();
}

}  // namespace runtime
}  // namespace blox7
