#include <SDL3/SDL.h>
#include <time.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <variant>

#include "blox7/platform/sdl_event_converter.h"
#include "blox7/platform/sdl_gamepad_manager.h"

namespace {

using blox7::platform::ConvertSdlEvent;
using blox7::platform::GamepadConnectionEvent;
using blox7::platform::PlatformEvent;
using blox7::platform::SdlGamepadManager;
using blox7::platform::SdlGamepadWarmup;

int g_failures = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

struct Seen {
  std::mutex mutex;
  SDL_JoystickID pads[2] = {0, 0};
  int connected = 0;
  int disconnected = 0;
};

void Collect(void* context, const PlatformEvent& event) {
  auto* seen = static_cast<Seen*>(context);
  std::lock_guard<std::mutex> lock(seen->mutex);
  const auto* connection = std::get_if<GamepadConnectionEvent>(&event.payload);
  if (connection != nullptr && connection->instance_id != 0 &&
      (connection->instance_id == seen->pads[0] ||
       connection->instance_id == seen->pads[1])) {
    ++(connection->connected ? seen->connected : seen->disconnected);
  }
}

double NowMs() {
  timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  return now.tv_sec * 1e3 + now.tv_nsec / 1e6;
}

SDL_JoystickID AttachPad(const char* name) {
  SDL_VirtualJoystickDesc desc;
  SDL_INIT_INTERFACE(&desc);
  desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
  desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
  desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
  desc.name = name;
  return SDL_AttachVirtualJoystick(&desc);
}

bool GamepadsOn() { return SDL_WasInit(SDL_INIT_GAMEPAD) != 0; }

int Count(Seen* seen, int Seen::*what) {
  std::lock_guard<std::mutex> lock(seen->mutex);
  return seen->*what;
}

template <typename Done>
bool Until(SDL_Window* window, SdlGamepadManager* manager, double limit_ms,
           Done done) {
  const double start = NowMs();
  while (!done() && NowMs() - start < limit_ms) {
    SDL_PumpEvents();
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
      PlatformEvent converted;
      if (ConvertSdlEvent(window, event, &converted, false)) {
        manager->HandleEvent(converted);
      }
    }
    usleep(1000);
  }
  return done();
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
  SDL_SetHint(SDL_HINT_AUTO_UPDATE_JOYSTICKS, "0");
  SDL_Window* window = SDL_Init(SDL_INIT_VIDEO)
                           ? SDL_CreateWindow("gamepadwarm", 64, 64, 0)
                           : nullptr;
  if (window == nullptr) {
    std::printf("FAIL  no SDL window: %s\n", SDL_GetError());
    return 1;
  }

  double started = NowMs();
  const bool cold_ok = SDL_InitSubSystem(SDL_INIT_GAMEPAD);
  const double cold_ms = NowMs() - started;
  SDL_QuitSubSystem(SDL_INIT_GAMEPAD);

  SdlGamepadWarmup warmup;
  warmup.Start();
  warmup.Start();
  Expect(cold_ok && GamepadsOn(), "the warm-up turns the gamepads on");
  const SDL_JoystickID first = AttachPad("pad plugged in at start");
  Seen seen;
  seen.pads[0] = first;
  SdlGamepadManager manager;
  started = NowMs();
  const bool initialized = manager.Initialize(&seen, &Collect).ok();
  const double handover_ms = NowMs() - started;
  warmup.Release();
  warmup.Release();

  Expect(first != 0 && initialized, "the manager takes the gamepads over");
  Expect(Count(&seen, &Seen::connected) == 1,
         "the pad plugged in before the manager existed is reported");
  char timing[160];
  std::snprintf(timing, sizeof timing,
                "the manager starts in a fifth of a cold start or less "
                "(%.2f ms after the warm-up, %.2f ms cold)",
                handover_ms, cold_ms);
  Expect(handover_ms * 5 < cold_ms, timing);
  Expect(GamepadsOn(),
         "letting the warm-up go, twice even, leaves the manager's gamepads "
         "on");

  Expect(!Until(window, &manager, 200,
                [&] { return Count(&seen, &Seen::connected) != 1; }),
         "the queued added event for that pad does not report it again");
  {
    std::lock_guard<std::mutex> lock(seen.mutex);
    seen.pads[1] = AttachPad("pad plugged in later");
  }
  Expect(Until(window, &manager, 2000,
               [&] { return Count(&seen, &Seen::connected) == 2; }),
         "a pad plugged in later is reported");
  SDL_DetachVirtualJoystick(seen.pads[1]);
  Expect(Until(window, &manager, 2000,
               [&] { return Count(&seen, &Seen::disconnected) == 1; }),
         "unplugging it is reported");

  manager.Shutdown();
  Expect(!GamepadsOn(),
         "the manager's shutdown then turns them off, the warm-up held one "
         "reference");

  {
    SdlGamepadWarmup forgotten;
    forgotten.Start();
  }
  Expect(!GamepadsOn(), "a warm-up nobody lets go of lets go when it ends");

  {
    SdlGamepadWarmup never_started;
    SdlGamepadManager cold;
    Seen none;
    const bool cold_started = cold.Initialize(&none, &Collect).ok();
    never_started.Release();
    Expect(cold_started && GamepadsOn(),
           "with no handoff to wait for, the manager starts them cold and "
           "keeps them");
    cold.Shutdown();
  }
  Expect(!GamepadsOn(), "and turns them off at its shutdown");
  SDL_DestroyWindow(window);
  SDL_Quit();
  std::printf("%s\n", g_failures == 0 ? "ok" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
