#include <cstdio>
#include <cstdlib>
#include <string>

#include "runtime/environment.h"
#include "runtime/graphics_launch_policy.h"
#include "runtime/runtime_config.h"

namespace {

using blox7::runtime::ApplyGraphicsLaunchPolicy;
using blox7::runtime::ProcessEnvironment;
using blox7::runtime::RuntimeConfig;

int g_failures = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

std::string Value(const char* name) {
  const char* value = std::getenv(name);
  return value != nullptr ? value : "(unset)";
}

bool Apply(const char* backend) {
  unsetenv("BLOX7_CLIENT_SETTINGS_OVERRIDES_JSON");
  unsetenv("VK_LOADER_DRIVERS_DISABLE");
  setenv("BLOX7_GRAPHICS_BACKEND", backend, 1);
  std::string error;
  const bool ok = ApplyGraphicsLaunchPolicy(RuntimeConfig::FromEnvironment(ProcessEnvironment()), &error);
  if (!ok) std::printf("     error: %s\n", error.c_str());
  return ok;
}

}  // namespace

int main() {
  Expect(Apply("direct-vulkan"), "vulkan launch policy applies");
  Expect(Value("BLOX7_GRAPHICS_BACKEND") == "direct-vulkan" && Value("BLOX7_PRELOAD_VULKAN_SHIM") == "1",
         "vulkan loads the vulkan shim");
  Expect(Value("BLOX7_CLIENT_SETTINGS_OVERRIDES_JSON") == "(unset)",
         "vulkan adds no client settings, roblox's own shader thread deny list applies (got " +
             Value("BLOX7_CLIENT_SETTINGS_OVERRIDES_JSON") + ")");
  Expect(Value("VK_LOADER_DRIVERS_DISABLE") == "lvp_icd:dzn_icd:virtio_icd", "software vulkan drivers stay off");

  setenv("BLOX7_CLIENT_SETTINGS_OVERRIDES_JSON", R"({"FFlagFoo":"True"})", 1);
  std::string error;
  Expect(ApplyGraphicsLaunchPolicy(RuntimeConfig::FromEnvironment(ProcessEnvironment()), &error) &&
             Value("BLOX7_CLIENT_SETTINGS_OVERRIDES_JSON") == R"({"FFlagFoo":"True"})",
         "overrides given by the launcher are kept");

  Expect(Apply("opengl"), "opengl launch policy applies");
  Expect(Value("BLOX7_PRELOAD_VULKAN_SHIM") == "0" && Value("BLOX7_CLIENT_SETTINGS_OVERRIDES_JSON") == "(unset)" &&
             Value("VK_LOADER_DRIVERS_DISABLE") == "(unset)",
         "opengl sets no vulkan settings");

  std::printf(g_failures ? "%d FAILED\n" : "all ok\n", g_failures);
  return g_failures ? 1 : 0;
}
