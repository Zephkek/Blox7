#include <jni.h>

#include <cstdint>
#include <cstdio>
#include <memory>

#include "jnivm/jnivm.h"
#include "runtime/game_activity.h"

extern "C" void* __w32_pe_open(const char* utf8_path);
extern "C" void* __w32_pe_symbol(void* module, const char* name);
extern "C" void __w32_minimized(int on);

namespace {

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

}  // namespace

int main() {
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
  if (full_speed() < 0) {
    std::printf("skipped: this Windows cannot report power throttling (older than Windows 11)\n");
    blox7::runtime::GameRunning game;
    game_loaded(42);
    std::printf("ok\n");
    return 0;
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
  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
