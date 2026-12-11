#include <cstdio>
#include <string>

#define JSON_NOEXCEPTION 1
#include <nlohmann/json.hpp>

#include "runtime/client_settings_patch.h"

namespace {

using blox7::runtime::ApplyClientSettingsPatches;
using Json = nlohmann::ordered_json;

constexpr char kLockstep[] = "FStringFRMLockstepProfileOverride";
constexpr char kEnable[] = "FFlagEnableFRMLockstepTableOverrides";
constexpr char kTable[] =
    R"({"Distance":{"1":500,"2":800,"4-12":1600,"18-21":100000},"StepHill":{"0-21":2},"BloomCutoff":6,)"
    R"("CullPixelsMainViewLow":8.0,"CloudsReprojectionCutoff":15})";
constexpr char kSsaoOff[] = R"({"FStringFRMLockstepProfileOverride":{"SSAO":{"0-21":0}}})";
constexpr char kPatched[] = "patched FStringFRMLockstepProfileOverride";
constexpr char kNoTable[] = "skipped FStringFRMLockstepProfileOverride: the server sends no table";

int g_failures = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

std::string Server(const std::string& table) {
  Json settings = Json::object();
  settings[kEnable] = "True";
  if (!table.empty()) settings[kLockstep] = table;
  Json server = Json::object();
  server["applicationSettings"] = settings;
  return server.dump();
}

struct Result {
  Json overrides;
  Json table;
  std::string note;
};

Result Apply(const std::string& server, const std::string& overrides, const std::string& patches) {
  Result result;
  result.overrides =
      Json::parse(ApplyClientSettingsPatches(server, overrides, patches, &result.note), nullptr, false);
  const auto table = result.overrides.find(kLockstep);
  if (table != result.overrides.end() && table->is_string()) {
    result.table = Json::parse(table->get<std::string>(), nullptr, false);
  }
  std::printf("      %s\n", result.note.c_str());
  return result;
}

bool AllLevelsOff(const Json& table) {
  const auto ssao = table.find("SSAO");
  bool all = ssao != table.end() && ssao->is_object() && ssao->size() == 22;
  for (int level = 0; all && level < 22; ++level) {
    const auto at = ssao->find(std::to_string(level));
    all = at != ssao->end() && *at == 0;
  }
  return all;
}

void Patches() {
  Json server_table = Json::parse(kTable);
  Result r = Apply(Server(kTable), "{}", kSsaoOff);
  Expect(r.table.is_object() && AllLevelsOff(r.table), "ambient occlusion off goes into the server's table");
  r.table.erase("SSAO");
  Expect(r.table == server_table, "the server's own entries stay as sent");
  Expect(r.overrides.value(kEnable, "") == "True" && r.note == kPatched, "table overrides are switched on");

  r = Apply(Server(kTable), R"({"FStringFRMLockstepProfileOverride":"{\"Distance\":{\"0-21\":900}}"})", kSsaoOff);
  Expect(r.overrides.value(kLockstep, "") == R"({"Distance":{"0-21":900}})" && !r.overrides.contains(kEnable) &&
             r.note == "skipped FStringFRMLockstepProfileOverride: fflags.json sets it",
         "a table in fflags.json wins and the switch is left alone");
  r = Apply(Server(kTable), R"({"FFlagEnableFRMLockstepTableOverrides":"False"})", kSsaoOff);
  Expect(r.overrides.value(kEnable, "") == "False", "table overrides turned off in fflags.json stay off");
  r = Apply(Server(""), R"({"DFIntTaskSchedulerTargetFps":"240"})", kSsaoOff);
  Expect(r.overrides == Json::parse(R"({"DFIntTaskSchedulerTargetFps":"240"})") && r.note == kNoTable,
         "no table from the server: nothing is added");
  r = Apply(Server("{not json"), "{}", kSsaoOff);
  Expect(r.overrides == Json::object(), "unreadable table from the server: nothing is added");
  r = Apply(Server(kTable), "{}", R"({"FStringFRMLockstepProfileOverride":{"SSAO":{"0-21":3}}})");
  Expect(r.overrides == Json::object(), "ambient occlusion out of range is refused");
  r = Apply(Server(kTable), "{}", R"({"FIntRenderShadowIntensity":{"x":1}})");
  Expect(r.overrides == Json::object(), "other flags are not patched");
  r = Apply(Server(kTable), R"({"DFIntTaskSchedulerTargetFps":"240"})", "{oops");
  Expect(r.overrides == Json::parse(R"({"DFIntTaskSchedulerTargetFps":"240"})"),
         "unreadable patches leave the overrides as they are");
}

void ServerTables() {
  const struct {
    const char* server;
    const char* what;
  } found[] = {
      {R"({"applicationSettings": {"FStringFRMLockstepProfileOverride" :)" "\n"
       R"( "{\"BloomCutoff\":6}"}})",
       "spaces and a line break around the colon"},
      {R"({"applicationSettings":{"FStringNote":"{\"FStringFRMLockstepProfileOverride\":\"{\\\"BloomCutoff\\\":1}\"}",)"
       R"("FStringFRMLockstepProfileOverride":"{\"BloomCutoff\":6}"}})",
       "the name inside another flag's text is not the table"},
      {R"({"applicationSettings":{"FStringWhich":"FStringFRMLockstepProfileOverride",)"
       R"("FStringFRMLockstepProfileOverride":"{\"BloomCutoff\":6}"}})",
       "the name as another flag's value is not the table"},
      {R"({"applicationSettings":{"x\"FStringFRMLockstepProfileOverride":"{\"BloomCutoff\":1}",)"
       R"("FStringFRMLockstepProfileOverride":"{\"BloomCutoff\":6}"}})",
       "a key that only ends with the name is not the table"},
      {R"({"FStringFRMLockstepProfileOverride":"{\"BloomCutoff\":6}"})", "a table at the top level"},
  };
  for (const auto& c : found) {
    const Result r = Apply(c.server, "{}", kSsaoOff);
    Expect(r.table.is_object() && r.table.value("BloomCutoff", 0) == 6 && AllLevelsOff(r.table), c.what);
  }
  const struct {
    const char* server;
    const char* what;
  } missing[] = {
      {R"({"applicationSettings":{"FStringFRMLockstepProfileOverride":5}})", "a number instead of a table"},
      {R"({"applicationSettings":{"FStringFRMLockstepProfileOverride":"{\"Bloo)", "a table cut short"},
      {R"({"applicationSettings":{"FStringFRMLockstepProfileOverrides":"{}"}})", "a longer flag name"},
      {"", "no settings at all"},
  };
  for (const auto& c : missing) {
    const Result r = Apply(c.server, "{}", kSsaoOff);
    Expect(r.overrides == Json::object() && r.note == kNoTable, c.what);
  }
}

}  // namespace

int main() {
  Patches();
  ServerTables();
  std::printf("%s\n", g_failures == 0 ? "all passed" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
