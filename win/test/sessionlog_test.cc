#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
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

int EndWithoutClosingTheLog(std::string_view how) {
  MapEnvironment environment;
  const blox7::runtime::RuntimePaths paths = FatalPaths(&environment);
  blox7::runtime::SessionLog log = blox7::runtime::SessionLog::Start(environment, paths);
  for (int i = 0; i < 20; ++i) std::cout << "  [engine] line " << i << '\n';
  if (how == "child") {
    char self[4096] = {};
    if (readlink("/proc/self/exe", self, sizeof self - 1) <= 0) return 9;
    char nap[] = "nap";
    char* argv[] = {self, nap, nullptr};
    pid_t child = 0;
    if (posix_spawn(&child, self, nullptr, nullptr, argv, environ) != 0) return 9;
    std::cerr << "the last line, with a child on the same pipes\n";
    log.Exit(3);
  }
  if (how == "thread") {
    std::thread([] {
      std::fputs("the last line, from another thread\n", stderr);
      std::_Exit(3);
    }).join();
  }
  std::fprintf(stderr, "the last line before %.*s\n", static_cast<int>(how.size()), how.data());
  if (how == "abort") std::abort();
  if (how == "crash") *reinterpret_cast<volatile int*>(std::getenv("BLOX7_NOT_SET")) = 1;
  std::_Exit(3);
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

struct Ended {
  bool started = false;
  bool in_time = false;
  int status = 0;
  double seconds = 0;
  std::vector<std::string> log;
};

Ended RunSelf(std::string mode) {
  Ended ended;
  char self[4096] = {};
  const ssize_t length = readlink("/proc/self/exe", self, sizeof self - 1);
  self[length > 0 ? length : 0] = '\0';
  std::error_code ignored;
  std::filesystem::remove_all(kFatalRoot, ignored);
  char path[] = "PATH=/usr/bin:/bin";
  char* argv[] = {self, mode.data(), nullptr};
  char* env[] = {path, nullptr};
  pid_t child = 0;
  const auto started = std::chrono::steady_clock::now();
  ended.started = posix_spawn(&child, self, nullptr, nullptr, argv, env) == 0;
  if (!ended.started) return ended;
  pid_t done = 0;
  while ((done = waitpid(child, &ended.status, WNOHANG)) == 0 &&
         std::chrono::steady_clock::now() - started < std::chrono::seconds(15)) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  ended.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
  ended.in_time = done == child;
  if (done == 0) {
    kill(child, SIGKILL);
    waitpid(child, &ended.status, 0);
  }
  MapEnvironment environment;
  ended.log = Lines(FatalPaths(&environment).logs_root() / "latest.log");
  std::filesystem::remove_all(kFatalRoot, ignored);
  return ended;
}

void FatalExitsAtOnce() {
  const Ended ended = RunSelf("fatal");
  check(ended.started, "the failing child starts");
  check(ended.in_time && WIFEXITED(ended.status) && WEXITSTATUS(ended.status) == EXIT_FAILURE && ended.seconds < 5,
        "a FATAL while the sign-in check runs ends the process at once with exit 1 (" +
            std::to_string(ended.seconds) + " s)");
  check(!Find(ended.log, "[FATAL] the compatibility check failed").empty(), "the FATAL line is in the session log");
}

void LastLinesAreKept() {
  constexpr int kRuns = 20;
  for (const char* how : {"_Exit", "thread", "abort", "crash"}) {
    int kept = 0;
    double slowest = 0;
    Ended ended;
    for (int run = 0; run < kRuns; ++run) {
      ended = RunSelf(how);
      kept += Find(ended.log, "the last line").empty() ? 0 : 1;
      slowest = std::max(slowest, ended.seconds);
    }
    check(kept == kRuns, std::string("the last line before ") + how + " reaches the session log, " +
                             std::to_string(kept) + " of " + std::to_string(kRuns));
    check(slowest < 3, "and the process ends right after it (" + std::to_string(slowest) + " s)");
    if (how == std::string_view("crash")) {
      check(!Find(ended.log, "[crash] exception 0xc0000005 writing").empty(), "a crash is named: " + Find(ended.log, "[crash]"));
    }
    if (how == std::string_view("abort")) {
      check(!Find(ended.log, "[crash] signal 6 ").empty(), "an abort is named: " + Find(ended.log, "[crash]"));
    }
  }
  const Ended ended = RunSelf("child");
  check(ended.in_time && ended.seconds < 2, "a child that still has the log's pipes does not hold up the exit (" +
                                                std::to_string(ended.seconds) + " s)");
  check(!Find(ended.log, "the last line, with a child").empty(), "and the last line is kept there too");
}

}  // namespace

void OldSessionsGoAway() {
  std::error_code ignored;
  std::filesystem::remove_all(kRoot, ignored);
  MapEnvironment environment;
  environment.values["HOME"] = kRoot;
  environment.values["BLOX7_STATE_ROOT"] = std::string(kRoot) + "/state";
  const blox7::runtime::RuntimePaths paths = blox7::runtime::RuntimePaths::FromEnvironment(environment, kRoot);
  const std::filesystem::path sessions = paths.logs_root() / "sessions";
  std::filesystem::create_directories(sessions, ignored);
  for (int i = 0; i < 130; ++i) {
    char name[64];
    std::snprintf(name, sizeof name, "2026-11-%02d_%02d-00-00.log", 1 + i / 24, i % 24);
    std::ofstream(sessions / name) << "old\n";
  }
  const char* const others[] = {"notes.log", "2026-11-01_00-00-00.txt", "2026-11-01.log"};
  for (const char* other : others) std::ofstream(sessions / other) << "not a session\n";
  { const blox7::runtime::SessionLog log = blox7::runtime::SessionLog::Start(environment, paths); }
  std::vector<std::string> left;
  for (const auto& entry : std::filesystem::directory_iterator(sessions, ignored))
    left.push_back(entry.path().filename().string());
  std::sort(left.begin(), left.end());
  const auto there = [&left](const std::string& name) { return std::binary_search(left.begin(), left.end(), name); };
  check(left.size() == 103, "100 sessions and the 3 other files stay: " + std::to_string(left.size()));
  check(std::any_of(left.begin(), left.end(),
                    [](const std::string& name) { return name > "2026-11-06_09-00-00.log" && name < "a"; }),
        "the new session stays");
  check(!there("2026-11-02_06-00-00.log") && there("2026-11-02_07-00-00.log") && there("2026-11-06_09-00-00.log"),
        "the oldest sessions are the ones that go");
  check(there(others[0]) && there(others[1]) && there(others[2]), "files that aren't sessions are left alone");
  std::filesystem::remove_all(kRoot, ignored);
}

int main(int argc, char** argv) {
  if (argc > 1 && std::string_view(argv[1]) == "fatal") return FailWhileSigningIn();
  if (argc > 1 && std::string_view(argv[1]) == "nap") {
    std::this_thread::sleep_for(std::chrono::seconds(4));
    return 0;
  }
  if (argc > 1) return EndWithoutClosingTheLog(argv[1]);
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
  OldSessionsGoAway();
  FatalExitsAtOnce();
  LastLinesAreKept();
  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
