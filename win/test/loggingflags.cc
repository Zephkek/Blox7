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
      R"("FFlagVulkanAllocatorPoolSmallOnly":"True"})";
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
  std::printf("%s\n", g_failures == 0 ? "ok" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
