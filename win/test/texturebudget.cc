#include <cstdint>
#include <cstdio>
#include <string>

#define JSON_NOEXCEPTION 1
#include <nlohmann/json.hpp>

#include "runtime/client_settings_patch.h"

namespace {

int g_failures = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

using blox7::runtime::LimitTextureBudget;

void TestTextureBudget() {
  std::string note;
  const std::string server =
      R"({"applicationSettings":{"FStringRenderTextureBudgetByRam":"1024,32,2048,48,3072,72,4096,512,8192,680,16384,1536","FFlagOther":"True"}})";
  const auto limited = [&](const std::string& settings, const std::string& own, std::uint64_t ram, std::uint32_t most) {
    const nlohmann::json json = nlohmann::json::parse(LimitTextureBudget(settings, own, ram, most, &note), nullptr, false);
    return json.is_object() ? json.value("FStringRenderTextureBudgetByRam", "") : std::string("broken");
  };
  Expect(limited(server, "{}", 2048, 124).empty() && note.empty(), "Roblox's 48 MB for a 2 GB PC stay");
  Expect(limited(server, "{}", 3900, 124) == "1048576,124" && note == "Roblox streams at most 124 MB of textures instead of 512",
         "a 4 GB PC with a 256 MB card gets less than Roblox's 512 MB: " + note);
  Expect(limited(server, "{}", 3900, 512).empty(), "the same number is left alone");
  Expect(limited(server, "{}", 65536, 1214) == "1048576,1214" && note.find("21626") != std::string::npos,
         "without a row for the PC Roblox takes a third of the memory: " + note);
  Expect(limited(R"({"applicationSettings":{"FStringRenderTextureBudgetByRam":"1024,32","FIntRenderTextureTargetPercentUsageOfRam":"1"}})", "{}",
                 65536, 1214)
             .empty(),
         "the server's percentage counts");
  Expect(limited(R"({"applicationSettings":{"FStringRenderTextureBudgetByRam":"1024,32"}})",
                 R"({"FIntRenderTextureTargetPercentUsageOfRam":1})", 65536, 1214)
             .empty(),
         "so does the user's own");
  Expect(limited("{}", "{}", 8000, 512) == "1048576,512" && limited("", "", 8000, 512) == "1048576,512" && limited("nonsense", "{}", 8000, 680).empty(),
         "without the server's settings the known table is taken");
  Expect(limited(server, R"({"FStringRenderTextureBudgetByRam":"1048576,4000"})", 8000, 512) == "1048576,4000" &&
             note == "the texture budget from fflags.json stays",
         "the user's own budget stays");
  Expect(limited(server, "{}", 0, 512) == "1048576,512", "an unknown memory size is limited too");
  Expect(LimitTextureBudget(server, "[1]", 8000, 512, &note) == "[1]" && LimitTextureBudget(server, "{}", 8000, 0, &note) == "{}",
         "broken overrides and no limit are left alone");
  const nlohmann::json kept =
      nlohmann::json::parse(LimitTextureBudget(server, R"({"FFlagMine":"True"})", 8000, 512, &note), nullptr, false);
  Expect(kept.value("FFlagMine", "") == "True" && kept.size() == 2, "other overrides stay");
}

}  // namespace

int main() {
  TestTextureBudget();
  std::printf("%s\n", g_failures == 0 ? "ok" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
