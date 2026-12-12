#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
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

std::vector<std::string> Lines(const std::filesystem::path& path) {
  std::ifstream file(path);
  std::vector<std::string> lines;
  for (std::string line; std::getline(file, line);) lines.push_back(line);
  return lines;
}

constexpr const char kFatalRoot[] = "/tmp/blox7-sessionlog-fatal";

blox7::runtime::RuntimePaths FatalPaths(MapEnvironment* environment) {
  environment->values["HOME"] = kFatalRoot;
  environment->values["BLOX7_STATE_ROOT"] = std::string(kFatalRoot) + "/state";
  return blox7::runtime::RuntimePaths::FromEnvironment(*environment, kFatalRoot);
}

int FailWhileSigningIn() {
  MapEnvironment environment;
  const blox7::runtime::RuntimePaths paths = FatalPaths(&environment);
  blox7::runtime::SessionLog log = blox7::runtime::SessionLog::Start(environment, paths);
  std::future<int> signing_in = std::async(std::launch::async, [] {
    std::this_thread::sleep_for(std::chrono::seconds(20));
    return 0;
  });
  std::cerr << "[FATAL] the compatibility check failed while the sign-in check runs\n";
  log.Exit(EXIT_FAILURE);
}

void FatalExitsAtOnce() {
  char self[4096] = {};
  const ssize_t length = readlink("/proc/self/exe", self, sizeof self - 1);
  self[length > 0 ? length : 0] = '\0';
  std::error_code ignored;
  std::filesystem::remove_all(kFatalRoot, ignored);
  char fatal[] = "fatal";
  char path[] = "PATH=/usr/bin:/bin";
  char* argv[] = {self, fatal, nullptr};
  char* env[] = {path, nullptr};
  pid_t child = 0;
  const auto started = std::chrono::steady_clock::now();
  if (posix_spawn(&child, self, nullptr, nullptr, argv, env) != 0) {
    check(false, "the failing child starts");
    return;
  }
  int status = 0;
  pid_t done = 0;
  while ((done = waitpid(child, &status, WNOHANG)) == 0 &&
         std::chrono::steady_clock::now() - started < std::chrono::seconds(15)) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
  if (done == 0) {
    kill(child, SIGKILL);
    waitpid(child, &status, 0);
  }
  MapEnvironment environment;
  const std::vector<std::string> lines = Lines(FatalPaths(&environment).logs_root() / "latest.log");
  check(done == child && WIFEXITED(status) && WEXITSTATUS(status) == EXIT_FAILURE && took < 5,
        "a FATAL while the sign-in check runs ends the process at once with exit 1 (" + std::to_string(took) + " s)");
  check(!Find(lines, "[FATAL] the compatibility check failed").empty(), "the FATAL line is in the session log");
  std::filesystem::remove_all(kFatalRoot, ignored);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc > 1 && std::string_view(argv[1]) == "fatal") return FailWhileSigningIn();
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
  FatalExitsAtOnce();
  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
