#include <jni.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <thread>

#include "jnivm/jnivm.h"
#include "runtime/environment.h"
#include "runtime/game_activity.h"
#include "runtime/payload_update_preflight.h"
#include "runtime/runtime_paths.h"
#include "update/game_pace.h"

extern "C" void* __w32_pe_open(const char* utf8_path);
extern "C" void* __w32_pe_symbol(void* module, const char* name);
extern "C" void __w32_minimized(int on);

namespace {

namespace fs = std::filesystem;

int g_failed;

void check(bool ok, const char* what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) g_failed = 1;
}

struct PowerThrottling {
  std::uint32_t version, control, state;
};

int full_speed() {
  using GetProcessInformationFn = int(__attribute__((ms_abi)) *)(void*, int, void*, std::uint32_t);
  static const auto get = reinterpret_cast<GetProcessInformationFn>(
      __w32_pe_symbol(__w32_pe_open("kernel32.dll"), "GetProcessInformation"));
  PowerThrottling state{1, 0, 0};
  if (get == nullptr || !get(reinterpret_cast<void*>(static_cast<std::intptr_t>(-1)), 4, &state, sizeof state))
    return -1;
  return (state.control & 1) != 0 ? 1 : 0;
}

bool game_event_exists() {
  using OpenEventWFn = void*(__attribute__((ms_abi)) *)(std::uint32_t, int, const char16_t*);
  static const auto open =
      reinterpret_cast<OpenEventWFn>(__w32_pe_symbol(__w32_pe_open("kernel32.dll"), "OpenEventW"));
  const std::string name = "Local\\Blox7GameRunning-" + std::to_string(getpid());
  const std::u16string wide(name.begin(), name.end());
  return open(0x00100000U, 0, wide.c_str()) != nullptr;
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

int updater(const fs::path& data) {
  const bool first = blox7::update::InGame();
  std::ofstream(data / "first") << (first ? "game" : "none");
  for (int wait = 0; wait < 1000 && !fs::exists(data / "go"); ++wait) usleep(10000);
  std::ofstream(data / "second") << (blox7::update::InGame() ? "game" : "none");
  return 0;
}

template <typename Between>
std::string updater_sees(const fs::path& data, Between between) {
  for (const char* name : {"first", "second", "go"}) fs::remove(data / name);
  const blox7::runtime::ProcessEnvironment environment;
  const blox7::runtime::RuntimePaths paths = blox7::runtime::RuntimePaths::FromEnvironment(environment);
  std::string error;
  std::thread child([&] { error = blox7::runtime::RunPayloadUpdatePreflight(environment, paths).error; });
  for (int wait = 0; wait < 1000 && !fs::exists(data / "first"); ++wait) usleep(10000);
  between();
  std::ofstream(data / "go") << "go";
  child.join();
  const std::string seen = read(data / "first") + "," + read(data / "second");
  std::printf("     the updater saw %s%s%s\n", seen.c_str(), error.empty() ? "" : ", ", error.c_str());
  return seen;
}

void updater_sees_games() {
  const fs::path data = "/tmp/gameactivity/data";
  fs::remove_all("/tmp/gameactivity");
  fs::create_directories(data);
  setenv("BLOX7_DATA_ROOT", data.c_str(), 1);
  setenv("BLOX7_UPDATE_HELPER", self().c_str(), 1);
  unsetenv("BLOX7_SKIP_UPDATE_CHECK");
  unsetenv("ROBLOX_LIB_PATH");
  check(updater_sees(data, [] {}) == "none,none", "an updater started without a game sees none");
  std::unique_ptr<blox7::runtime::GameRunning> game;
  check(updater_sees(data, [&] { game = std::make_unique<blox7::runtime::GameRunning>(); }) == "none,game",
        "a running updater sees the game start");
  check(updater_sees(data, [] {}) == "game,game", "an updater started during a game sees it");
  check(updater_sees(data, [&] { game.reset(); }) == "game,none", "a running updater sees the game end");
  check(game_event_exists(), "the game event exists once an updater has started");
  fs::remove_all("/tmp/gameactivity");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 3 && std::strcmp(argv[1], "update") == 0 && std::strcmp(argv[2], "--startup-preflight") == 0)
    return updater(std::getenv("BLOX7_DATA_ROOT"));
  auto vm = std::make_shared<jnivm::VM>();
  JNIEnv* env = nullptr;
  vm->GetJavaVM()->AttachCurrentThread(reinterpret_cast<void**>(&env), nullptr);
  vm->SetRobloxGameLoadedHook(&blox7::runtime::NoteGameLoaded);
  jclass activity_class = env->FindClass("com/roblox/client/startup/MainGameActivity");
  jmethodID loaded = env->GetMethodID(activity_class, "gameActivity_onGameLoaded", "(J)V");
  jobject activity = env->AllocObject(activity_class);
  const auto game_loaded = [&](jlong place) { env->CallVoidMethod(activity, loaded, place); };
  const auto game_loaded_a = [&](jlong place) {
    jvalue argument;
    argument.j = place;
    env->CallVoidMethodA(activity, loaded, &argument);
  };
  {
    blox7::runtime::GameRunning game;
    check(!game_event_exists(), "a game makes no game event while no updater has started");
  }
  if (full_speed() < 0) {
    std::printf("skipped: this Windows cannot report power throttling (older than Windows 11)\n");
    {
      blox7::runtime::GameRunning game;
      game_loaded(42);
    }
    updater_sees_games();
    std::printf(g_failed ? "FAILED\n" : "ok\n");
    return g_failed;
  }

  check(full_speed() == 1, "Blox7 starts at full speed");
  __w32_minimized(1);
  game_loaded(42);
  check(full_speed() == 1, "a load roblox reports while no game runs changes nothing");
  {
    blox7::runtime::GameRunning game;
    check(full_speed() == 1, "minimized while a game joins, full speed stays");
    game_loaded(0);
    game_loaded_a(0);
    check(full_speed() == 1, "a load without a place keeps full speed");
    game_loaded(42);
    check(full_speed() == 0, "roblox says the game has loaded, windows may slow the minimized window");
    __w32_minimized(0);
    check(full_speed() == 1, "restored, full speed is back");
    __w32_minimized(1);
    check(full_speed() == 0, "minimized again in the loaded game, windows decides");
  }
  check(full_speed() == 1, "the game ends while minimized, full speed is back");
  {
    blox7::runtime::GameRunning next;
    check(full_speed() == 1, "the next game joins at full speed");
    game_loaded_a(7);
    check(full_speed() == 0, "a load reported through CallVoidMethodA counts too");
  }
  auto older = std::make_unique<blox7::runtime::GameRunning>();
  auto newer = std::make_unique<blox7::runtime::GameRunning>();
  game_loaded(8);
  older.reset();
  check(full_speed() == 0, "an older game ending does not reset a newer one that has loaded");
  newer.reset();
  check(full_speed() == 1, "no game left, full speed");
  __w32_minimized(0);
  check(full_speed() == 1, "restored at the end");
  updater_sees_games();
  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
