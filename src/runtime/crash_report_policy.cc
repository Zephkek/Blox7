#include "runtime/crash_report_policy.h"

#define JSON_NOEXCEPTION 1
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>

namespace blox7 {
namespace runtime {
namespace {

struct ClientSetting {
  std::string_view name;
  std::string_view value;
};

constexpr ClientSetting kCrashReportSettings[] = {
    {"DFStringCrashpadUploadToBacktraceAndroidPlayerToken", ""},
    {"DFIntCrashUploadAttachmentKiloByteLimit", "0"},
    {"DFStringCrashUploadToBacktraceBaseUrl", ""},
    {"DFIntCrashUploadToBacktracePercentage", "0"},
    {"DFIntCrashUploadToBacktraceRolloutMinimumPercentage", "0"},
    {"FStringErrorUploadToBacktraceBaseUrl", ""},
    {"FStringErrorUploadToBacktraceLuaAppToken", ""},
    {"DFIntCrashMetricStorageHundredthPercentageSent", "0"},
    {"DFIntSessionReportCrashErrorEventIngestThrottleHundredthsPercent", "0"},
    {"DFIntSessionReportCrashErrorPointsThrottleHundredthsPercent", "0"},
    {"FIntCoreScriptBacktraceErrorReportPercentage", "0"},
    {"FIntLuaAppBacktraceErrorReportPercentage", "0"},
    {"FStringCoreScriptBacktraceErrorUploadToken", ""},
    {"FStringBacktraceLogTags", ""},
    {"DFFlagInferredCrashReportToBacktrace2", "False"},
    {"DFFlagInferredCrashReportToBacktraceRegister", "False"},
    {"DFIntInferredCrashReportToBacktraceThrottleHundredthsPercentage", "0"},
    {"DFStringInferredCrashReportBacktraceToken", ""},
    {"DFStringInferredCrashReportBacktraceTokenSync", ""},
    {"DFFlagObtainAndroidInferredCrashExitLog", "False"},
    {"FFlagLuaAppInferredCrashReportOnStateChange", "False"},
};

bool ParseOverrideObject(std::string_view base_json, std::string_view label,
                         nlohmann::json* overrides, std::string* error) {
  *overrides = nlohmann::json::parse(base_json.empty() ? "{}" : base_json,
                                     nullptr, false, true);
  if (!overrides->is_discarded() && overrides->is_object()) {
    return true;
  }
  if (error != nullptr) {
    *error = std::string(label) + " must be a JSON object";
  }
  return false;
}

}  // namespace

bool MergeCrashReportClientSettingsOverrides(std::string_view base_json,
                                             std::string* merged_json,
                                             std::string* error) {
  if (merged_json == nullptr) {
    if (error != nullptr) {
      *error = "crash-report client-settings output is required";
    }
    return false;
  }

  nlohmann::json overrides;
  if (!ParseOverrideObject(base_json, "client-settings overrides", &overrides,
                           error)) {
    return false;
  }

  for (const ClientSetting& setting : kCrashReportSettings) {
    overrides[std::string(setting.name)] = std::string(setting.value);
  }
  *merged_json = overrides.dump();
  return true;
}

}  // namespace runtime
}  // namespace blox7
