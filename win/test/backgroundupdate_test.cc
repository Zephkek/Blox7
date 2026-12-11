#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

#include <nlohmann/json.hpp>

#include "runtime/environment.h"
#include "runtime/payload_update_preflight.h"
#include "runtime/runtime_paths.h"

namespace {

namespace fs = std::filesystem;

int g_failed;

void check(bool ok, const char* what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) g_failed = 1;
}

std::string self() {
  char path[4096] = {};
  const ssize_t size = readlink("/proc/self/exe", path, sizeof path - 1);
  return size > 0 ? std::string(path, static_cast<std::size_t>(size)) : std::string();
}

double first_check_seconds(const fs::path& data, const nlohmann::json& state) {
  fs::create_directories(data);
  if (!state.is_null()) std::ofstream(data / "update.json") << state.dump();
  setenv("BLOX7_DATA_ROOT", data.c_str(), 1);
  const blox7::runtime::ProcessEnvironment environment;
  blox7::runtime::BackgroundPayloadUpdate update;
  const auto start = std::chrono::steady_clock::now();
  update.Start(environment, blox7::runtime::RuntimePaths::FromEnvironment(environment));
  double seconds = -1;
  while (std::chrono::steady_clock::now() - start < std::chrono::seconds(9)) {
    if (fs::exists(data / "ran")) {
      seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  update.Stop();
  std::printf("     first check after %.1f s\n", seconds);
  return seconds;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 3 && std::strcmp(argv[1], "update") == 0 && std::strcmp(argv[2], "--download-only") == 0) {
    std::ofstream(fs::path(std::getenv("BLOX7_DATA_ROOT")) / "ran") << "x";
    return 0;
  }
  const fs::path root = "/tmp/backgroundupdate";
  fs::remove_all(root);
  setenv("BLOX7_UPDATE_HELPER", self().c_str(), 1);
  unsetenv("BLOX7_SKIP_UPDATE_CHECK");
  unsetenv("BLOX7_ISOLATED_CANARY");
  unsetenv("ROBLOX_LIB_PATH");
  const long long now = std::time(nullptr);
  check(first_check_seconds(root / "recent", {{"checked_at", now - 60}, {"stale", false}}) < 0,
        "after a check a minute ago the next one waits two minutes");
  const double overdue = first_check_seconds(root / "overdue", {{"checked_at", now - 2 * 24 * 60 * 60}});
  check(overdue >= 4 && overdue < 8, "after a check two days ago the next one runs right away");
  const double never = first_check_seconds(root / "never", nullptr);
  check(never >= 4 && never < 8, "the first check ever runs right away");
  const double future = first_check_seconds(root / "future", {{"checked_at", now + 24 * 60 * 60}});
  check(future >= 4 && future < 8, "a check dated in the future does not delay the next one");
  const double outdated = first_check_seconds(root / "outdated", {{"checked_at", now - 60}, {"stale", true}});
  check(outdated >= 4 && outdated < 8, "an out of date roblox is checked right away");
  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
