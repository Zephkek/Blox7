#include <SDL3/SDL.h>
#include <time.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "blox7/platform/sdl_event_converter.h"
#include "blox7/platform/sdl_gamepad_manager.h"

namespace {

using blox7::platform::ConvertSdlEvent;
using blox7::platform::GamepadButtonEvent;
using blox7::platform::GamepadConnectionEvent;
using blox7::platform::PlatformEvent;
using blox7::platform::SdlGamepadManager;

constexpr int kA = SDL_GAMEPAD_BUTTON_SOUTH;
constexpr int kB = SDL_GAMEPAD_BUTTON_EAST;
constexpr int kX = SDL_GAMEPAD_BUTTON_WEST;
constexpr int kY = SDL_GAMEPAD_BUTTON_NORTH;

int g_failures = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

double NowMs() {
  timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  return now.tv_sec * 1e3 + now.tv_nsec / 1e6;
}

struct Seen {
  std::mutex mutex;
  std::int64_t pad = 0;
  std::uint32_t buttons = 0;
  std::vector<GamepadButtonEvent> presses;
};

void Collect(void* context, const PlatformEvent& event) {
  auto* seen = static_cast<Seen*>(context);
  std::lock_guard<std::mutex> lock(seen->mutex);
  if (const auto* connection =
          std::get_if<GamepadConnectionEvent>(&event.payload)) {
    if (connection->connected) {
      seen->pad = connection->instance_id;
      seen->buttons = connection->descriptor.buttons;
    }
  } else if (const auto* button =
                 std::get_if<GamepadButtonEvent>(&event.payload)) {
    seen->presses.push_back(*button);
  }
}

void Turn(SDL_Window* window, SdlGamepadManager* manager) {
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

std::vector<GamepadButtonEvent> Presses(SDL_Window* window,
                                        SdlGamepadManager* manager, Seen* seen,
                                        std::size_t at_least) {
  const double start = NowMs();
  double changed = start;
  std::size_t count = 0;
  while (NowMs() - start < 2000 &&
         (count < at_least || NowMs() - changed < 12)) {
    Turn(window, manager);
    std::lock_guard<std::mutex> lock(seen->mutex);
    if (seen->presses.size() != count) changed = NowMs();
    count = seen->presses.size();
  }
  std::lock_guard<std::mutex> lock(seen->mutex);
  return std::exchange(seen->presses, {});
}

bool Connected(SDL_Window* window, SdlGamepadManager* manager, Seen* seen,
               SDL_JoystickID id) {
  const double start = NowMs();
  while (NowMs() - start < 2000) {
    {
      std::lock_guard<std::mutex> lock(seen->mutex);
      if (seen->pad == id) return true;
    }
    Turn(window, manager);
  }
  return false;
}

struct Pad {
  const char* name;
  std::uint16_t vendor;
  std::uint16_t product;
  int south;
  int east;
  int west;
  int north;
  const char* mapping = nullptr;
  std::uint32_t mask = 0;
};

SDL_JoystickID Attach(const Pad& pad) {
  SDL_VirtualJoystickDesc desc;
  SDL_INIT_INTERFACE(&desc);
  desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
  desc.vendor_id = pad.vendor;
  desc.product_id = pad.product;
  desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
  desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
  desc.button_mask = pad.mask;
  desc.name = pad.name;
  return SDL_AttachVirtualJoystick(&desc);
}

bool Arrives(SDL_Window* window, SdlGamepadManager* manager, Seen* seen,
             SDL_Joystick* joystick, int position, int expected) {
  bool ok = true;
  Presses(window, manager, seen, 0);
  for (const bool down : {true, false}) {
    SDL_SetJoystickVirtualButton(joystick, position, down);
    const auto sent = Presses(window, manager, seen, 1);
    ok = ok && sent.size() == 1 && sent[0].button == expected &&
         sent[0].pressed == down;
    manager->ResendState();
    int held = -1;
    const auto state = Presses(window, manager, seen, 2);
    for (const auto& press : state) {
      if (press.pressed) held = held == -1 ? press.button : -2;
    }
    ok = ok && state.size() >= 2 && held == (down ? expected : -1);
  }
  return ok;
}

void Check(SDL_Window* window, SdlGamepadManager* manager, Seen* seen,
           const Pad& pad) {
  const std::string name = pad.name;
  const SDL_JoystickID id = Attach(pad);
  const bool connected = Connected(window, manager, seen, id);
  SDL_Joystick* joystick = SDL_OpenJoystick(id);
  if (id == 0 || joystick == nullptr || !connected) {
    Expect(false, name + " connects: " + SDL_GetError());
    return;
  }
  if (pad.mapping != nullptr) {
    Expect(SDL_SetGamepadMapping(id, pad.mapping), name + " takes a mapping");
    Presses(window, manager, seen, 1);
  }
  Expect(Arrives(window, manager, seen, joystick, 0, pad.south) &&
             Arrives(window, manager, seen, joystick, 1, pad.east) &&
             Arrives(window, manager, seen, joystick, 2, pad.west) &&
             Arrives(window, manager, seen, joystick, 3, pad.north),
         name + ": the letters on the buttons arrive");
  if (pad.mapping == nullptr) {
    Expect(Arrives(window, manager, seen, joystick, SDL_GAMEPAD_BUTTON_START,
                   SDL_GAMEPAD_BUTTON_START) &&
               Arrives(window, manager, seen, joystick,
                       SDL_GAMEPAD_BUTTON_DPAD_UP, SDL_GAMEPAD_BUTTON_DPAD_UP),
           name + ": start and the d-pad stay where they are");
  }
  SDL_CloseJoystick(joystick);
  SDL_DetachVirtualJoystick(id);
  Presses(window, manager, seen, 0);
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
  SDL_SetHint(SDL_HINT_AUTO_UPDATE_JOYSTICKS, "0");
  SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI, "0");
  SDL_SetHint(SDL_HINT_JOYSTICK_RAWINPUT, "0");
  SDL_SetHint(SDL_HINT_JOYSTICK_WGI, "0");
  SDL_SetHint(SDL_HINT_JOYSTICK_GAMEINPUT, "0");
  SDL_SetHint(SDL_HINT_JOYSTICK_DIRECTINPUT, "0");
  SDL_SetHint(SDL_HINT_XINPUT_ENABLED, "0");
  SDL_Window* window = SDL_Init(SDL_INIT_VIDEO)
                           ? SDL_CreateWindow("padletters", 64, 64, 0)
                           : nullptr;
  Seen seen;
  SdlGamepadManager manager;
  if (window == nullptr || !manager.Initialize(&seen, &Collect).ok()) {
    std::printf("FAIL  no SDL: %s\n", SDL_GetError());
    return 1;
  }

  const Pad pads[] = {
      {"Switch Pro", 0x057e, 0x2009, kB, kA, kY, kX},
      {"Switch 2 Pro", 0x057e, 0x2069, kB, kA, kY, kX},
      {"Joy-Con pair", 0x057e, 0x2008, kB, kA, kY, kX},
      {"GameCube adapter", 0x057e, 0x0337, kA, kX, kB, kY},
      {"left Joy-Con", 0x057e, 0x2006, kA, kB, kX, kY},
      {"right Joy-Con", 0x057e, 0x2007, kA, kB, kX, kY},
      {"Xbox 360", 0x045e, 0x028e, kA, kB, kX, kY},
      {"DualSense", 0x054c, 0x0ce6, kA, kB, kX, kY},
      {"unknown pad", 0x1234, 0x5678, kA, kB, kX, kY},
      {"8BitDo pad", 0x2dc8, 0x6001, kB, kA, kY, kX,
       "none,8BitDo pad,a:b0,b:b1,x:b2,y:b3,"
       "hint:!SDL_GAMECONTROLLER_USE_BUTTON_LABELS:=1,"},
  };
  for (const Pad& pad : pads) Check(window, &manager, &seen, pad);

  const SDL_JoystickID id =
      Attach({"HORI Switch pad", 0x0f0d, 0x00f6, kB, kA, kY, kX, nullptr,
              1u << SDL_GAMEPAD_BUTTON_SOUTH});
  Expect(Connected(window, &manager, &seen, id) && seen.buttons == 1u << kB,
         "a Switch pad with only its bottom button has a B and no A");

  manager.Shutdown();
  SDL_DestroyWindow(window);
  SDL_Quit();
  std::printf("%s\n", g_failures == 0 ? "ok" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
