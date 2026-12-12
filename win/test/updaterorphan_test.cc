#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>

#include "runtime/environment.h"
#include "runtime/game_activity.h"
#include "runtime/payload_update_preflight.h"
#include "runtime/runtime_paths.h"
#include "update/game_pace.h"

extern char** environ;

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

std::string read(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

bool wait_for(const fs::path& file, int seconds) {
  for (int wait = 0; wait < seconds * 100; ++wait) {
    if (fs::exists(file)) return true;
    usleep(10000);
  }
  return false;
}

pid_t spawn_self(const char* role) {
  std::string me = self();
  std::string argument = role;
  char* arguments[] = {me.data(), argument.data(), nullptr};
  pid_t pid = -1;
  return posix_spawn(&pid, me.c_str(), nullptr, nullptr, arguments, environ) == 0 ? pid : -1;
}

fs::path data_root() { return std::getenv("BLOX7_DATA_ROOT"); }

int preflight_updater() {
  const fs::path data = data_root();
  std::ofstream(data / "first") << (blox7::update::InGame() ? "game" : "none");
  wait_for(data / "go", 30);
  std::ofstream(data / "second") << (blox7::update::InGame() ? "game" : "none");
  return 0;
}

[[noreturn]] void preflight_owner() {
  blox7::runtime::GameRunning game;
  const blox7::runtime::ProcessEnvironment environment;
  const blox7::runtime::RuntimePaths paths = blox7::runtime::RuntimePaths::FromEnvironment(environment);
  std::thread([&] { blox7::runtime::RunPayloadUpdatePreflight(environment, paths); }).detach();
  wait_for(data_root() / "first", 30);
  std::_Exit(0);
}

void updater_after_owner_died() {
  const fs::path data = "/tmp/updaterorphan/preflight";
  fs::create_directories(data);
  setenv("BLOX7_DATA_ROOT", data.c_str(), 1);
  setenv("BLOX7_UPDATE_HELPER", self().c_str(), 1);
  const pid_t owner = spawn_self("preflight-owner");
  int status = -1;
  if (owner > 0) waitpid(owner, &status, 0);
  std::ofstream(data / "go") << "go";
  wait_for(data / "second", 30);
  const std::string seen = read(data / "first") + "," + read(data / "second");
  std::printf("     blox7 exited with status %d in a game; its updater saw %s\n",
              WIFEXITED(status) ? WEXITSTATUS(status) : -1, seen.c_str());
  check(WIFEXITED(status) && WEXITSTATUS(status) == 0 && seen == "game,none",
        "an updater stops pacing once the blox7 that started it is gone");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 3 && std::strcmp(argv[1], "update") == 0 && std::strcmp(argv[2], "--startup-preflight") == 0)
    return preflight_updater();
  if (argc == 2 && std::strcmp(argv[1], "preflight-owner") == 0) preflight_owner();
  fs::remove_all("/tmp/updaterorphan");
  unsetenv("BLOX7_SKIP_UPDATE_CHECK");
  unsetenv("BLOX7_ISOLATED_CANARY");
  unsetenv("ROBLOX_LIB_PATH");
  updater_after_owner_died();
  fs::remove_all("/tmp/updaterorphan");
  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
