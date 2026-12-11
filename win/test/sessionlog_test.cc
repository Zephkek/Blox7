#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "runtime/environment.h"
#include "runtime/runtime_paths.h"
#include "runtime/session_log.h"

namespace {

int g_failed;

void check(bool ok, const std::string& what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) g_failed = 1;
}

class MapEnvironment final : public blox7::runtime::Environment {
 public:
  std::optional<std::string> Get(std::string_view name) const override {
    const auto found = values.find(std::string(name));
    if (found == values.end()) return std::nullopt;
    return found->second;
  }
  std::map<std::string, std::string> values;
};

constexpr const char kRoot[] = "/tmp/blox7-sessionlog-test";

std::optional<double> Stamp(const std::string& line) {
  if (line.size() < 3 || line[0] != '+') return std::nullopt;
  const size_t end = line.find("s ");
  if (end == std::string::npos) return std::nullopt;
  return std::strtod(line.c_str() + 1, nullptr);
}

std::string Find(const std::vector<std::string>& lines, std::string_view text) {
  for (const std::string& line : lines) {
    if (line.find(text) != std::string::npos) return line;
  }
  return {};
}

}  // namespace

int main() {
  std::error_code ignored;
  std::filesystem::remove_all(kRoot, ignored);
  MapEnvironment environment;
  environment.values["HOME"] = kRoot;
  environment.values["BLOX7_STATE_ROOT"] = std::string(kRoot) + "/state";
  const blox7::runtime::RuntimePaths paths = blox7::runtime::RuntimePaths::FromEnvironment(environment, kRoot);
  {
    blox7::runtime::SessionLog log = blox7::runtime::SessionLog::Start(environment, paths);
    if (!log) {
      std::fprintf(stderr, "FAIL the session log did not start: %s\nFAILED\n", log.error().c_str());
      return 1;
    }
    std::cout << "[stage 1] Initialising Bionic linker + Pseudo-JVM\n" << std::flush;
    std::cout << "  [window] Creating 1920x1080 window...\n" << std::flush;
    std::cout << "  [runtime] graphics backend=opengl\n" << std::flush;
    std::cout << "[I/Roblox] 2026-12-11T10:00:00.000Z,0.123,line from roblox\n" << std::flush;
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    std::cerr << "  [engine] nativeInitClientSettings\n";
    std::cerr << "  [dns] looking up example.invalid took 1.2 s\n";
    std::cout << "  [settings] flags " << "unchanged" << '\n' << std::flush;
    std::cerr << "  [auth] typed Roblox " << "identity resolved\n";
  }

  std::ifstream file(paths.logs_root() / "latest.log");
  std::vector<std::string> lines;
  for (std::string line; std::getline(file, line);) lines.push_back(line);

  const std::string stage = Find(lines, "[stage 1] Initialising");
  const std::string window = Find(lines, "[window] Creating");
  const std::string runtime = Find(lines, "[runtime] graphics backend");
  const std::string roblox = Find(lines, "line from roblox");
  const std::string engine = Find(lines, "[engine] nativeInitClientSettings");
  const std::string dns = Find(lines, "[dns] looking up");
  const std::string settings = Find(lines, "[settings] flags unchanged");
  const std::string auth = Find(lines, "[auth] typed Roblox identity resolved");

  check(Stamp(stage) && stage.find(" [stage 1] Initialising Bionic linker + Pseudo-JVM") != std::string::npos,
        "a [stage] line gets a time in front: " + stage);
  check(Stamp(window) && window.find("   [window] Creating 1920x1080 window...") != std::string::npos,
        "a [window] line keeps its text after the time: " + window);
  check(runtime == "  [runtime] graphics backend=opengl", "other lines stay as they were: " + runtime);
  check(roblox.rfind("[I/Roblox] ", 0) == 0, "roblox's own lines stay as they were");
  check(Stamp(engine) && Stamp(dns) && Stamp(settings) && Stamp(auth),
        "[engine], [dns], [settings] and [auth] lines from both streams get a time");
  check(Stamp(window) && Stamp(engine) && *Stamp(engine) - *Stamp(window) >= 0.35 &&
            *Stamp(engine) - *Stamp(window) < 5,
        "the times show the 0.4 s wait between the lines");
  check(Stamp(auth) && auth.find("+") == 0 && auth.find("  [auth] typed Roblox identity resolved") != std::string::npos,
        "a line written in pieces gets one time at its start: " + auth);

  std::filesystem::remove_all(kRoot, ignored);
  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
