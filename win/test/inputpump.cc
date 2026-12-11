#include <SDL3/SDL.h>
#include <dlfcn.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <utility>

#include "window/hardware_cursor.h"
#include "window/window.h"
#include "window/window_state_store.h"

namespace {

int g_failures = 0;
std::atomic<uint64_t> g_pad_reads{0};
std::atomic<int> g_push_rate{0};
std::atomic<bool> g_stop{false};
std::atomic<uint64_t> g_moves{0};
std::atomic<int> g_state_saves{0};
std::filesystem::path g_state_path;
std::atomic<int> g_cursor_builds{0};
std::atomic<SDL_Cursor*> g_last_destroyed{nullptr};
uint64_t g_counted_turns = 0;
uint64_t g_counted_input = 0;
uint64_t g_counted_moves = 0;
int64_t g_counted_ns = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

double NowS() {
  timespec t{};
  clock_gettime(CLOCK_MONOTONIC, &t);
  return static_cast<double>(t.tv_sec) + static_cast<double>(t.tv_nsec) / 1e9;
}

void* PushMotion(void*) {
  double due = NowS();
  while (!g_stop.load()) {
    const int rate = g_push_rate.load();
    if (rate <= 0) {
      usleep(1000);
      due = NowS();
      continue;
    }
    due += 1.0 / rate;
    SDL_Event event{};
    event.type = SDL_EVENT_MOUSE_MOTION;
    event.motion.xrel = 1.0f;
    SDL_PushEvent(&event);
    while (NowS() < due && !g_stop.load()) {
    }
  }
  return nullptr;
}

void Observe(void*, const blox7::platform::PlatformEvent& event) {
  if (std::holds_alternative<blox7::platform::MouseMotionEvent>(event.payload)) g_moves.fetch_add(1);
}

bool FreeMouse(void*, blox7::window::MouseLockState* lock) {
  *lock = {};
  lock->in_place_known = true;
  return true;
}

struct Pumped {
  double turns_per_s = 0;
  double reads_per_s = 0;
  double moves_per_s = 0;
  int late_reads = 0;
  int early_reads = 0;
};

Pumped Pump(double seconds, int push_rate) {
  g_push_rate.store(push_rate);
  usleep(20000);
  const uint64_t reads = g_pad_reads.load();
  const uint64_t moves = g_moves.load();
  uint64_t turns = 0;
  int late = 0;
  int early = 0;
  double read_began = -1;
  double read_ended = -1;
  const double start = NowS();
  while (NowS() - start < seconds) {
    const uint64_t reads_before = g_pad_reads.load();
    const double began = NowS();
    blox7::window::PumpEvents();
    const double ended = NowS();
    const bool read = g_pad_reads.load() != reads_before;
    if (read_ended >= 0 && !read && began - read_ended >= 2.2e-3) ++late;
    if (read_began >= 0 && read && ended - read_began < 2.0e-3) ++early;
    if (read) {
      read_began = began;
      read_ended = ended;
    }
    blox7::window::PaceInputPump();
    ++turns;
  }
  const double elapsed = NowS() - start;
  const Pumped pumped{static_cast<double>(turns) / elapsed, static_cast<double>(g_pad_reads.load() - reads) / elapsed,
                      static_cast<double>(g_moves.load() - moves) / elapsed, late, early};
  g_push_rate.store(0);
  usleep(20000);
  for (int i = 0; i < 20; ++i) blox7::window::PumpEvents();
  return pumped;
}

void GamepadReads() {
  const Pumped idle = Pump(1.0, 0);
  std::printf("      idle: %.0f turns/s, %.0f gamepad reads/s, %d turns skipped a due read, %d read too soon\n",
              idle.turns_per_s, idle.reads_per_s, idle.late_reads, idle.early_reads);
  Expect(idle.reads_per_s >= 100, "gamepads are read while the pump idles");
  const Pumped moving = Pump(1.0, 4000);
  std::printf("      4000 mouse reports/s: %.0f turns/s, %.0f moves/s to roblox, %.0f gamepad reads/s, %d turns "
              "skipped a due read, %d read too soon\n",
              moving.turns_per_s, moving.moves_per_s, moving.reads_per_s, moving.late_reads, moving.early_reads);
  Expect(moving.turns_per_s >= 1000, "the pump turns for every mouse report it can");
  Expect(moving.reads_per_s >= 150 && moving.reads_per_s <= 500, "gamepads are read a few hundred times a second");
  Expect(idle.late_reads + moving.late_reads == 0, "every turn 2.2 ms or more after the last read reads the gamepads");
  Expect(idle.early_reads + moving.early_reads == 0, "no turn reads them again within 2 ms");
}

void PushF11() {
  SDL_Event event{};
  event.type = SDL_EVENT_KEY_DOWN;
  event.key.scancode = SDL_SCANCODE_F11;
  event.key.key = SDLK_F11;
  event.key.down = true;
  SDL_PushEvent(&event);
}

void FullscreenSave() {
  Pump(0.4, 0);
  std::filesystem::remove(g_state_path);
  g_state_saves.store(0);
  PushF11();
  blox7::window::PumpEvents();
  Expect(g_state_saves.load() == 0 && !std::filesystem::exists(g_state_path),
         "F11 saves nothing in the middle of the fullscreen switch");
  Pump(0.4, 0);
  const blox7::window::WindowStateLoadResult saved = blox7::window::LoadWindowState(g_state_path);
  Expect(g_state_saves.load() == 1, "it saves once, after the switch settles");
  Expect(saved.status.ok() && saved.found && saved.state.fullscreen, "the save says fullscreen");
}

blox7::window::HardwareCursorPicture Picture(int size, std::uint8_t tint) {
  blox7::window::HardwareCursorPicture picture;
  picture.width = size;
  picture.height = size;
  picture.rgba.resize(static_cast<std::size_t>(size) * size * 4);
  for (int i = 0; i < size * size; ++i) {
    std::uint8_t* pixel = picture.rgba.data() + static_cast<std::size_t>(i) * 4;
    pixel[0] = tint;
    pixel[1] = static_cast<std::uint8_t>(i);
    pixel[2] = static_cast<std::uint8_t>(i / size);
    pixel[3] = i % size < i / size ? 255 : 0;
  }
  return picture;
}

SDL_Cursor* Show(blox7::window::HardwareCursorPicture picture) {
  blox7::window::PostHardwareCursor(std::move(picture));
  blox7::window::PumpEvents();
  return SDL_GetCursor();
}

void CursorPictures() {
  blox7::window::MarkHardwareCursorHooked();
  const blox7::window::HardwareCursorPicture arrow = Picture(64, 10);
  const blox7::window::HardwareCursorPicture hand = Picture(64, 200);
  g_cursor_builds.store(0);
  SDL_Cursor* first = Show(arrow);
  SDL_Cursor* locked = Show({});
  SDL_Cursor* back = Show(arrow);
  Expect(first != nullptr && locked == SDL_GetDefaultCursor() && back == first,
         "shift lock hands the cursor to Roblox and gets the same Windows cursor back");
  Expect(g_cursor_builds.load() == 1, "leaving shift lock does not build the cursor again");
  SDL_Cursor* pointing = Show(hand);
  SDL_Cursor* again = Show(arrow);
  Expect(pointing != first && again == first, "hovering a clickable part swaps to the hand and back");
  Expect(g_cursor_builds.load() == 2, "only the hand is new");
  const blox7::window::HardwareCursorPicture big = Picture(256, 90);
  g_cursor_builds.store(0);
  SDL_Cursor* large = Show(big);
  Show(arrow);
  Expect(large != nullptr && g_last_destroyed.load() == large,
         "a picture over 128 px is not kept once another one replaces it");
  Show(big);
  Expect(g_cursor_builds.load() == 2, "so it is built again when it comes back, and the arrow is not");
  Show({});
}

void TurnCounters() {
  const uint64_t turns0 = g_counted_turns, input0 = g_counted_input, moves0 = g_counted_moves;
  const int64_t ns0 = g_counted_ns;
  const uint64_t seen0 = g_moves.load();
  uint64_t turns = 0;
  double inside_s = 0;
  for (int rate : {0, 2000}) {
    g_push_rate.store(rate);
    const double start = NowS();
    while (NowS() - start < 0.5) {
      const double before = NowS();
      blox7::window::PumpEvents();
      inside_s += NowS() - before;
      blox7::window::PaceInputPump();
      ++turns;
    }
  }
  g_push_rate.store(0);
  const uint64_t moves = g_counted_moves - moves0;
  const uint64_t input = g_counted_input - input0;
  const double counted_s = static_cast<double>(g_counted_ns - ns0) / 1e9;
  std::printf("      %llu turns, %llu with input, %llu moves, %.1f of %.1f ms\n",
              static_cast<unsigned long long>(g_counted_turns - turns0),
              static_cast<unsigned long long>(input), static_cast<unsigned long long>(moves),
              counted_s * 1e3, inside_s * 1e3);
  Expect(g_counted_turns - turns0 == turns, "the perf summary counts every pump turn");
  Expect(moves > 0 && moves == g_moves.load() - seen0, "and every mouse move sent to Roblox");
  Expect(input > 0 && input >= moves / 2 && input <= turns, "turns with input are counted");
  Expect(counted_s > 0.5 * inside_s && counted_s <= inside_s, "the counted pump time is the time inside the turns");
}

}  // namespace

extern "C" void __w32_perf_pump(int64_t ns, int events, int moves) {
  ++g_counted_turns;
  if (events != 0) ++g_counted_input;
  g_counted_moves += static_cast<uint64_t>(moves);
  g_counted_ns += ns;
}

extern "C" SDL_Cursor* SDL_CreateColorCursor(SDL_Surface* surface, int hot_x, int hot_y) {
  g_cursor_builds.fetch_add(1);
  static const auto real =
      reinterpret_cast<SDL_Cursor* (*)(SDL_Surface*, int, int)>(dlsym(RTLD_NEXT, "SDL_CreateColorCursor"));
  return real != nullptr ? real(surface, hot_x, hot_y) : nullptr;
}

extern "C" void SDL_DestroyCursor(SDL_Cursor* cursor) {
  g_last_destroyed.store(cursor);
  static const auto real = reinterpret_cast<void (*)(SDL_Cursor*)>(dlsym(RTLD_NEXT, "SDL_DestroyCursor"));
  if (real != nullptr) real(cursor);
}

extern "C" int rename(const char* from, const char* to) {
  const char* name = std::strrchr(to, '/');
  if (name != nullptr && std::strcmp(name + 1, "window-state.json") == 0) g_state_saves.fetch_add(1);
  static const auto real = reinterpret_cast<int (*)(const char*, const char*)>(dlsym(RTLD_NEXT, "rename"));
  return real != nullptr ? real(from, to) : -1;
}

extern "C" void SDL_UpdateJoysticks(void) {
  g_pad_reads.fetch_add(1);
  static const auto real = reinterpret_cast<void (*)(void)>(dlsym(RTLD_NEXT, "SDL_UpdateJoysticks"));
  if (real != nullptr) real();
}

int main(int argc, char** argv) {
  if (argc < 2) {
    std::printf("usage: inputpump <empty directory>\n");
    return 2;
  }
  g_state_path = std::filesystem::path(argv[1]) / "window-state.json";
  std::filesystem::remove(g_state_path);
  setenv("BLOX7_GRAPHICS_BACKEND", "direct-vulkan", 1);
  if (!blox7::window::ConfigureWindowStatePersistence(g_state_path).ok() ||
      !blox7::window::Init(640, 400, "input pump test")) {
    std::printf("FAIL  the hidden test window opens\n");
    return 1;
  }
  Expect(SDL_InitSubSystem(SDL_INIT_GAMEPAD), "SDL gamepads start like in a session");
  int context = 0;
  blox7::window::SetPlatformEventObserver(&Observe, &context);
  blox7::window::SetMouseLockQueryCallback(&FreeMouse, &context);
  pthread_t pusher;
  pthread_create(&pusher, nullptr, PushMotion, nullptr);
  GamepadReads();
  FullscreenSave();
  CursorPictures();
  TurnCounters();
  g_stop.store(true);
  pthread_join(pusher, nullptr);
  blox7::window::ClearMouseLockQueryCallback();
  blox7::window::ClearPlatformEventObserver();
  blox7::window::Shutdown();
  std::printf("%s\n", g_failures == 0 ? "ok" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
