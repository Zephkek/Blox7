#include <cstdio>
#include <string>

#define JSON_NOEXCEPTION 1
#include <nlohmann/json.hpp>

#include "runtime/reshade_policy.h"

namespace {

using blox7::runtime::KeepIdlePagesSmooth;
using blox7::runtime::MergeReShadeClientSettingsOverrides;

int g_failures = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

struct Merged {
  bool ok = false;
  bool full = false;
  std::string json;
  std::string error;
};

Merged Merge(bool reshade, const std::string& base) {
  Merged out;
  out.full = true;
  out.ok = MergeReShadeClientSettingsOverrides(reshade, base, &out.json, &out.full, &out.error);
  return out;
}

nlohmann::json Parse(const std::string& text) { return nlohmann::json::parse(text, nullptr, false, true); }

}  // namespace

int main() {
  const std::string base = R"({"FFlagFoo":"True","DFIntTaskSchedulerTargetFps":"240"})";

  Merged off = Merge(false, base);
  Expect(off.ok && off.json == base && !off.full, "no reshade leaves the overrides as they are");

  Merged pinned = Merge(true, base);
  nlohmann::json p = Parse(pinned.json);
  Expect(pinned.ok && pinned.full, "reshade without a picked resolution renders at full resolution");
  Expect(p.value("DFIntDebugAutomaticDRSAreaScaleOverrideTenths", "") == "10", "the area scale is pinned at 10");
  Expect(p.value("DFFlagDisableDPIScale", "") == "True", "dpi scaling is off with it, like Native");
  Expect(p.value("FFlagFoo", "") == "True" && p.value("DFIntTaskSchedulerTargetFps", "") == "240",
         "the other overrides survive");
  Expect(p.value("DFIntRenderingThrottleDelayInMS", "") == "600000",
         "the start page keeps its frame rate while ReShade's menu is open");

  Merged picked = Merge(true, R"({"DFIntDebugAutomaticDRSAreaScaleOverrideTenths":5,"DFFlagDisableDPIScale":"True"})");
  Expect(picked.ok && !picked.full && Parse(picked.json)["DFIntDebugAutomaticDRSAreaScaleOverrideTenths"] == 5,
         "a picked 71% stays and is not called full resolution");
  Expect(Parse(picked.json).value("DFIntRenderingThrottleDelayInMS", "") == "600000" && Parse(picked.json).size() == 3,
         "a picked resolution keeps the start page's frame rate too");

  Merged native = Merge(true, R"({"DFIntDebugAutomaticDRSAreaScaleOverrideTenths":10,"DFFlagDisableDPIScale":"True"})");
  Expect(native.ok && native.full, "a picked Native counts as full resolution");

  Merged native_text = Merge(true, R"({"DFIntDebugAutomaticDRSAreaScaleOverrideTenths":"10"})");
  Expect(native_text.ok && native_text.full && Parse(native_text.json).size() == 2 &&
             !Parse(native_text.json).contains("DFFlagDisableDPIScale"),
         "Native written as text counts too and the dpi flag is not added");

  Merged own_delay = Merge(true, R"({"DFIntRenderingThrottleDelayInMS":5})");
  Expect(own_delay.ok && Parse(own_delay.json)["DFIntRenderingThrottleDelayInMS"] == 5,
         "the player's own delay is kept");

  Merged own_dpi = Merge(true, R"({"DFFlagDisableDPIScale":"False"})");
  nlohmann::json d = Parse(own_dpi.json);
  Expect(own_dpi.ok && own_dpi.full && d.value("DFIntDebugAutomaticDRSAreaScaleOverrideTenths", "") == "10" &&
             d.value("DFFlagDisableDPIScale", "") == "False",
         "the player's own dpi flag is kept");

  Merged empty = Merge(true, "");
  Expect(empty.ok && empty.full && Parse(empty.json).size() == 3, "no overrides at all still gets the three rows");

  Merged broken = Merge(true, "[1,2]");
  Expect(!broken.ok && !broken.error.empty(), "overrides that are not an object are refused");

  std::string json;
  std::string error;
  Expect(!MergeReShadeClientSettingsOverrides(true, base, &json, nullptr, &error) && !error.empty(),
         "a missing output is refused");

  nlohmann::json idle = Parse(KeepIdlePagesSmooth(base));
  Expect(idle.size() == 3 && idle.value("DFIntRenderingThrottleDelayInMS", "") == "600000" &&
             idle.value("FFlagFoo", "") == "True",
         "without vulkan only the start page's frame rate changes");
  Expect(Parse(KeepIdlePagesSmooth(R"({"DFIntRenderingThrottleDelayInMS":5})"))["DFIntRenderingThrottleDelayInMS"] == 5,
         "the player's own delay is kept there too");
  Expect(Parse(KeepIdlePagesSmooth("")).size() == 1, "no overrides at all get the one row");
  Expect(KeepIdlePagesSmooth("[1,2]") == "[1,2]", "overrides that are not an object stay as they are");

  std::printf("%d failure(s)\n", g_failures);
  return g_failures == 0 ? 0 : 1;
}
