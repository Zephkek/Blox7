#include <cstdio>
#include <string>

#include <nlohmann/json.hpp>

#include "runtime/http_client_policy.h"

namespace {

int g_failed;

void check(bool ok, const std::string& what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) g_failed = 1;
}

}  // namespace

int main() {
  std::string merged;
  std::string error;
  check(blox7::runtime::MergeHttpClientSettingsOverrides(R"({"FIntSocialTabHttpRetryCount":"1"})", &merged, &error),
        "overrides merge");
  nlohmann::json flags = nlohmann::json::parse(merged, nullptr, false);
  check(flags.is_object() && !flags.contains("FFlagLuaAppDefaultHttpRetry"),
        "the lua app's http retry is left to the server value: " + merged);
  check(flags.value("FIntSocialTabHttpRetryCount", "") == "1", "other overrides pass through");
  check(flags.value("DFFlagHttpClientSkipRetryForStreamingRequests", "") == "True",
        "streaming requests still skip the retry");

  merged.clear();
  check(blox7::runtime::MergeHttpClientSettingsOverrides(R"({"FFlagLuaAppDefaultHttpRetry":"True"})", &merged, &error),
        "overrides with the retry flag merge");
  flags = nlohmann::json::parse(merged, nullptr, false);
  check(flags.is_object() && flags.value("FFlagLuaAppDefaultHttpRetry", "") == "True",
        "a retry value someone sets is kept: " + merged);

  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
