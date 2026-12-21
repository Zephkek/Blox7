#include <cstdio>
#include <string>

#include "runtime/frame_rate_policy.h"
#include "runtime/performance_policy.h"

namespace {

int g_failures = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

bool Has(const std::string& json, const char* pair) { return json.find(pair) != std::string::npos; }

}  // namespace

int main() {
  const std::string fflags =
      R"({"DFIntPerformanceControlMemoryBudgetDebugPrintIntervalSec":"1","FLogGraphics":"Warning",)"
      R"("FFlagVulkanAllocatorPoolSmallOnly":"True","FFlagDebugGraphicsDisableOpenGL":"True",)"
      R"("FFlagDebugGraphicsDisableVulkan":"True"})";
  std::string merged, error;
  Expect(blox7::runtime::MergeRuntimeClientSettingsOverrides(blox7::runtime::FrameRatePolicy{},
                                                             blox7::runtime::PerformancePolicy{}, fflags, &merged,
                                                             &error),
         "the client settings merge");
  Expect(Has(merged, R"("DFIntPerformanceControlMemoryBudgetDebugPrintIntervalSec":"1")"),
         "the memory print interval from fflags.json is kept");
  Expect(Has(merged, R"("FLogGraphics":"Warning")"), "the graphics log level from fflags.json is kept");
  Expect(Has(merged, R"("DFFlagPerformanceControlMemoryBudgetDebugPrint":"True")"),
         "a logging flag fflags.json leaves out still gets blox7's value");
  Expect(Has(merged, R"("FFlagVulkanAllocatorPoolSmallOnly":"False")"), "the fix flags still win over fflags.json");
  for (const char* off : {"DisableOpenGL", "DisableVulkan", "DisableVulkan11", "PreferNoGraphics"})
    Expect(Has(merged, (R"("FFlagDebugGraphics)" + std::string(off) + R"(":"False")").c_str()),
           std::string("fflags.json can't switch a renderer off, ") + off);
  const char* stepped = R"("FFlagFRMUseSteppedFrameTimeTarget":"True")";
  Expect(Has(merged, stepped) && Has(merged, R"("FFlagFRMUseConstantFrameTimeTarget":"False")") &&
             Has(merged, R"("DFIntFRMConstantFrameTimeTargetMs":"0")"),
         "automatic graphics gets roblox's pc frame-time target");
  const auto merge = [&error](const blox7::runtime::FrameRatePolicy& frame_rate, const char* json, std::string* out) {
    return blox7::runtime::MergeRuntimeClientSettingsOverrides(frame_rate, blox7::runtime::PerformancePolicy{}, json,
                                                               out, &error);
  };
  std::string own, fixed30, roblox30, fixed60;
  Expect(merge(blox7::runtime::FrameRatePolicy{}, R"({"FFlagFRMUseConstantFrameTimeTarget":"True"})", &own) &&
             Has(own, R"("FFlagFRMUseConstantFrameTimeTarget":"True")") && !Has(own, "SteppedFrameTimeTarget") &&
             !Has(own, "DFIntFRMConstantFrameTimeTargetMs"),
         "a frame-time flag in fflags.json leaves the whole frame-time target to it");
  blox7::runtime::FrameRatePolicy roblox_cap;
  roblox_cap.roblox_cap = 30;
  Expect(merge(blox7::runtime::FrameRatePolicy{blox7::runtime::FrameRateLimitMode::kFixed, 30}, "{}", &fixed30) &&
             !Has(fixed30, "FrameTimeTarget"),
         "a blox7 frame cap under 60 keeps the phone frame-time target");
  Expect(merge(roblox_cap, "{}", &roblox30) && !Has(roblox30, "FrameTimeTarget"),
         "a roblox frame cap under 60 keeps the phone frame-time target");
  Expect(merge(blox7::runtime::FrameRatePolicy{blox7::runtime::FrameRateLimitMode::kFixed, 60}, "{}", &fixed60) &&
             Has(fixed60, stepped),
         "a 60 fps cap gets the pc frame-time target");
  std::printf("%s\n", g_failures == 0 ? "ok" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
