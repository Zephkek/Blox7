#include <SDL3/SDL.h>
#include <dlfcn.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <variant>

#include "blox7/platform/sdl_event_converter.h"
#include "blox7/platform/sdl_gamepad_manager.h"

extern "C" int __w32_input_priority(int on);
extern "C" void* __w32_pe_open(const char* utf8_path);
extern "C" void* __w32_pe_symbol(void* module, const char* name);

namespace {

using blox7::platform::ConvertSdlEvent;
using blox7::platform::GamepadButtonEvent;
using blox7::platform::GamepadConnectionEvent;
using blox7::platform::PlatformEvent;
using blox7::platform::SdlGamepadManager;

constexpr int kSearchMs = 300;

int g_failures = 0;
pthread_t g_main_thread;
std::atomic<int> g_search_ms{0};
std::atomic<bool> g_searching{false};
std::atomic<uint64_t> g_reads{0};
std::atomic<uint64_t> g_reads_on_main{0};
std::atomic<int> g_priority{-100};

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

double NowMs() {
  timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  return now.tv_sec * 1e3 + now.tv_nsec / 1e6;
}

int OwnPriority() {
  using CurrentThread = void*(__attribute__((ms_abi))*)();
  using ThreadPriority = int(__attribute__((ms_abi))*)(void*);
  static void* const kernel32 = __w32_pe_open("kernel32.dll");
  static const auto thread = reinterpret_cast<CurrentThread>(__w32_pe_symbol(kernel32, "GetCurrentThread"));
  static const auto priority = reinterpret_cast<ThreadPriority>(__w32_pe_symbol(kernel32, "GetThreadPriority"));
  return thread != nullptr && priority != nullptr ? priority(thread()) : -100;
}

struct Seen {
  std::mutex mutex;
  std::int64_t pad = 0;
  int connected = 0;
  int disconnected = 0;
  int presses = 0;
  int releases = 0;
};

void Collect(void* context, const PlatformEvent& event) {
  auto* seen = static_cast<Seen*>(context);
  std::lock_guard<std::mutex> lock(seen->mutex);
  if (const auto* connection = std::get_if<GamepadConnectionEvent>(&event.payload)) {
    ++(connection->connected ? seen->connected : seen->disconnected);
    if (connection->connected) seen->pad = connection->instance_id;
  } else if (const auto* button = std::get_if<GamepadButtonEvent>(&event.payload)) {
    if (button->button == SDL_GAMEPAD_BUTTON_SOUTH) ++(button->pressed ? seen->presses : seen->releases);
  }
}

int Count(Seen* seen, int Seen::*what) {
  std::lock_guard<std::mutex> lock(seen->mutex);
  return seen->*what;
}

SDL_JoystickID AttachPad() {
  SDL_VirtualJoystickDesc desc;
  SDL_INIT_INTERFACE(&desc);
  desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
  desc.vendor_id = 0x045e;
  desc.product_id = 0x028e;
  desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
  desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
  desc.name = "test pad";
  return SDL_AttachVirtualJoystick(&desc);
}

double Turn(SDL_Window* window, SdlGamepadManager* manager) {
  const double start = NowMs();
  SDL_PumpEvents();
  SDL_Event event;
  while (SDL_PeepEvents(&event, 1, SDL_GETEVENT, SDL_EVENT_FIRST, SDL_EVENT_LAST) > 0) {
    PlatformEvent converted;
    if (ConvertSdlEvent(window, event, &converted, false)) manager->HandleEvent(converted);
  }
  return NowMs() - start;
}

template <typename Done>
bool Until(SDL_Window* window, SdlGamepadManager* manager, Done done) {
  const double start = NowMs();
  while (!done() && NowMs() - start < 3000) {
    Turn(window, manager);
    usleep(1000);
  }
  return done();
}

double ReadsPerSecond(SDL_Window* window, SdlGamepadManager* manager) {
  const uint64_t before = g_reads.load();
  const double start = NowMs();
  Until(window, manager, [&] { return NowMs() - start >= 1000; });
  return (g_reads.load() - before) * 1e3 / (NowMs() - start);
}

void PushButton(SDL_JoystickID id, bool down) {
  SDL_Event event{};
  event.type = down ? SDL_EVENT_GAMEPAD_BUTTON_DOWN : SDL_EVENT_GAMEPAD_BUTTON_UP;
  event.gbutton.which = id;
  event.gbutton.button = SDL_GAMEPAD_BUTTON_SOUTH;
  event.gbutton.down = down;
  SDL_PushEvent(&event);
}

void Reads(SDL_Window* window, SdlGamepadManager* manager, Seen* seen, SDL_JoystickID* pad) {
  const double without = ReadsPerSecond(window, manager);
  *pad = AttachPad();
  Expect(*pad != 0 && Until(window, manager, [&] { return Count(seen, &Seen::connected) == 1; }),
         "a pad plugged in later is reported");
  const double with = ReadsPerSecond(window, manager);
  std::printf("      %.0f reads/s without a pad, %.0f with one\n", without, with);
  Expect(without >= 5 && without <= 25, "without a pad the thread only looks around ten times a second");
  Expect(with >= 120 && with <= 300, "with a pad it reads it a few hundred times a second");
}

void Search(SDL_Window* window, SdlGamepadManager* manager, Seen* seen, SDL_JoystickID pad) {
  g_search_ms.store(kSearchMs);
  Expect(Until(window, manager, [] { return g_searching.load(); }), "a slow search for controllers starts");
  const int before = Count(seen, &Seen::presses);
  double longest = 0;
  int turns = 0;
  int pushed = 0;
  while (g_searching.load()) {
    PushButton(pad, turns % 2 == 0);
    if (turns % 2 == 0) ++pushed;
    const double start = NowMs();
    Turn(window, manager);
    manager->ResendState();
    const double took = NowMs() - start;
    if (took > longest) longest = took;
    ++turns;
    usleep(1000);
  }
  std::printf("      %d turns during a %d ms search, the longest %.2f ms\n", turns, kSearchMs, longest);
  Expect(turns >= 50 && longest < 20, "the thread that reads the mouse keeps going during the search");
  Expect(Count(seen, &Seen::presses) - before == pushed, "and button events it finds meanwhile go through");
}

void Priority(SDL_Window* window, SdlGamepadManager* manager) {
  if (__w32_input_priority(1) != 1) {
    std::printf("      one processor here, nothing goes first\n");
    return;
  }
  Expect(Until(window, manager, [] { return g_priority.load() == 1; }),
         "on a busy pc the pads go first together with the mouse");
  __w32_input_priority(0);
  Expect(Until(window, manager, [] { return g_priority.load() == 0; }), "and go back with it");
}

void StopDuringSearch(SDL_Window* window, SdlGamepadManager* manager) {
  g_search_ms.store(kSearchMs);
  Until(window, manager, [] { return g_searching.load(); });
  const double start = NowMs();
  manager->Shutdown();
  const double took = NowMs() - start;
  std::printf("      stopping during a search took %.0f ms\n", took);
  Expect(!g_searching.load() && took < kSearchMs + 200, "stopping waits for a running search and then ends");
  const uint64_t reads = g_reads.load();
  usleep(200000);
  Expect(g_reads.load() == reads, "nothing is read after the stop");
}

void StartAndStop(SDL_Window* window) {
  constexpr int kRounds = 200;
  int missed = 0;
  for (int round = 0; round < kRounds; ++round) {
    Seen seen;
    SdlGamepadManager manager;
    if (!manager.Initialize(&seen, &Collect).ok()) {
      ++missed;
      continue;
    }
    const SDL_JoystickID pad = AttachPad();
    if (round % 4 != 3 && !Until(window, &manager, [&] { return Count(&seen, &Seen::connected) == 1; })) ++missed;
    if (round % 2 == 0) manager.ResendState();
    if (round % 3 == 0) SDL_DetachVirtualJoystick(pad);
    if (round % 6 == 0 && !Until(window, &manager, [&] { return Count(&seen, &Seen::disconnected) == 1; })) ++missed;
    manager.Shutdown();
    if (Count(&seen, &Seen::connected) != Count(&seen, &Seen::disconnected)) ++missed;
  }
  Expect(missed == 0, "200 starts and stops with pads coming and going miss nothing (" + std::to_string(missed) + ")");
}

}  // namespace

extern "C" void SDL_UpdateJoysticks(void) {
  static const auto real = reinterpret_cast<void (*)(void)>(dlsym(RTLD_NEXT, "SDL_UpdateJoysticks"));
  g_reads.fetch_add(1);
  if (pthread_equal(pthread_self(), g_main_thread)) g_reads_on_main.fetch_add(1);
  g_priority.store(OwnPriority());
  const int search_ms = g_search_ms.exchange(0);
  SDL_LockJoysticks();
  if (search_ms > 0) {
    g_searching.store(true);
    usleep(static_cast<useconds_t>(search_ms) * 1000);
  }
  if (real != nullptr) real();
  if (search_ms > 0) g_searching.store(false);
  SDL_UnlockJoysticks();
}

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  g_main_thread = pthread_self();
  SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
  SDL_SetHint(SDL_HINT_AUTO_UPDATE_JOYSTICKS, "0");
  SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI, "0");
  SDL_SetHint(SDL_HINT_JOYSTICK_RAWINPUT, "0");
  SDL_SetHint(SDL_HINT_JOYSTICK_WGI, "0");
  SDL_SetHint(SDL_HINT_JOYSTICK_GAMEINPUT, "0");
  SDL_SetHint(SDL_HINT_JOYSTICK_DIRECTINPUT, "0");
  SDL_SetHint(SDL_HINT_XINPUT_ENABLED, "0");
  SDL_Window* window = SDL_Init(SDL_INIT_VIDEO) ? SDL_CreateWindow("gamepadthread", 64, 64, 0) : nullptr;
  Seen seen;
  SdlGamepadManager manager;
  if (window == nullptr || !manager.Initialize(&seen, &Collect).ok()) {
    std::printf("FAIL  no SDL: %s\n", SDL_GetError());
    return 1;
  }
  SDL_JoystickID pad = 0;
  Reads(window, &manager, &seen, &pad);
  Search(window, &manager, &seen, pad);
  Priority(window, &manager);
  StopDuringSearch(window, &manager);
  SDL_DetachVirtualJoystick(pad);
  StartAndStop(window);
  Expect(g_reads_on_main.load() == 0, "the thread that reads the mouse never looks for controllers itself");
  SDL_DestroyWindow(window);
  SDL_Quit();
  std::printf("%s\n", g_failures == 0 ? "ok" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
