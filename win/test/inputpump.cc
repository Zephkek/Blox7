#include <SDL3/SDL.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <strings.h>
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

#include "blox7/platform/sdl_gamepad_manager.h"
#include "window/hardware_cursor.h"
#include "window/window.h"
#include "window/window_state_store.h"

extern "C" uint64_t __w32_perf_thread_cycles();

extern "C" void* __w32_pe_open(const char* utf8_path);
extern "C" void* __w32_pe_symbol(void* module, const char* name);

namespace {

int g_failures = 0;
std::atomic<uint64_t> g_pad_reads{0};
std::atomic<uint64_t> g_pad_reads_in_turns{0};
std::atomic<int> g_search_ms{0};
pthread_t g_main_thread;
std::atomic<int> g_push_rate{0};
std::atomic<bool> g_stop{false};
std::atomic<uint64_t> g_moves{0};
std::atomic<int> g_state_saves{0};
std::filesystem::path g_state_path;
std::atomic<int> g_cursor_builds{0};
int g_cursor_made[4] = {};
std::atomic<SDL_Cursor*> g_last_destroyed{nullptr};
std::atomic<int> g_hidden_reports{0};
std::atomic<int> g_shown_reports{0};
bool g_say_shown = false;
bool g_center_lock = false;
bool g_drag = false;
int g_nested_turns = 0;
uint64_t g_counted_turns = 0;
uint64_t g_counted_input = 0;
uint64_t g_counted_moves = 0;
int64_t g_counted_ns = 0;
std::atomic<int> g_slow_step{-1};
int g_last_step = -2;
int64_t g_last_ns = 0;
sem_t g_spin_go;
std::atomic<bool> g_spin_stop{false};
constexpr int kOtherThread = 3;
constexpr int kAsleep = 4;

bool TakeSlow(int step) {
  int expected = step;
  return g_slow_step.compare_exchange_strong(expected, -1);
}

std::atomic<uint64_t> g_sdl_pumps{0};
std::atomic<uint64_t> g_taken_events{0};
std::atomic<uint64_t> g_message_pumps{0};
std::atomic<uint64_t> g_clock_reads{0};
std::atomic<uint64_t> g_own_clock_reads{0};
std::atomic<uint32_t> g_pump_thread{0};
int g_last_wait = -1;

using ThreadIdFn = uint32_t(__attribute__((ms_abi)) *)();
using PeekMessageFn = int(__attribute__((ms_abi)) *)(void*, void*, unsigned, unsigned, unsigned);
using ReadCounterFn = int(__attribute__((ms_abi)) *)(int64_t*);
ThreadIdFn g_thread_id = nullptr;
PeekMessageFn g_peek_message = nullptr;
ReadCounterFn g_read_counter = nullptr;

__attribute__((ms_abi, no_stack_protector)) int CountingPeekMessage(void* message, void* window, unsigned first,
                                                                     unsigned last, unsigned flags) {
  const int got = g_peek_message(message, window, first, last, flags);
  if (got == 0 && g_thread_id() == g_pump_thread.load(std::memory_order_relaxed)) {
    g_message_pumps.fetch_add(1, std::memory_order_relaxed);
  }
  return got;
}

__attribute__((ms_abi, no_stack_protector)) int CountingClockRead(int64_t* counter) {
  if (g_thread_id() == g_pump_thread.load(std::memory_order_relaxed)) {
    g_clock_reads.fetch_add(1, std::memory_order_relaxed);
  }
  return g_read_counter(counter);
}

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

double NowS() {
  timespec t{};
  clock_gettime(CLOCK_MONOTONIC, &t);
  return static_cast<double>(t.tv_sec) + static_cast<double>(t.tv_nsec) / 1e9;
}

void Spin(double seconds) {
  const double until = NowS() + seconds;
  while (NowS() < until) {
  }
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
      sched_yield();
    }
  }
  return nullptr;
}

void Observe(void*, const blox7::platform::PlatformEvent& event) {
  if (std::holds_alternative<blox7::platform::MouseMotionEvent>(event.payload)) g_moves.fetch_add(1);
  if (!std::holds_alternative<blox7::platform::KeyEvent>(event.payload)) return;
  if (TakeSlow(2)) Spin(0.03);
  if (TakeSlow(kAsleep)) usleep(30000);
  if (TakeSlow(kOtherThread)) {
    sem_post(&g_spin_go);
    sched_yield();
  }
}

bool GameLock(void*, blox7::window::MouseLockState* lock) {
  *lock = {};
  lock->in_place_known = true;
  lock->center = g_center_lock;
  return true;
}

struct Pumped {
  double turns_per_s = 0;
  double moves_per_s = 0;
  double longest_ms = 0;
};

Pumped Pump(double seconds, int push_rate) {
  g_push_rate.store(push_rate);
  usleep(20000);
  const uint64_t moves = g_moves.load();
  uint64_t turns = 0;
  double longest = 0;
  const double start = NowS();
  while (NowS() - start < seconds) {
    const double began = NowS();
    blox7::window::PumpEvents();
    longest = std::max(longest, NowS() - began);
    blox7::window::PaceInputPump();
    ++turns;
  }
  const double elapsed = NowS() - start;
  const Pumped pumped{static_cast<double>(turns) / elapsed, static_cast<double>(g_moves.load() - moves) / elapsed,
                      longest * 1e3};
  g_push_rate.store(0);
  usleep(20000);
  for (int i = 0; i < 20; ++i) blox7::window::PumpEvents();
  return pumped;
}

void IgnorePad(void*, const blox7::platform::PlatformEvent&) {}

void ControllerSearch() {
  blox7::platform::SdlGamepadManager pads;
  const bool started = pads.Initialize(nullptr, &IgnorePad).ok();
  Expect(started, "the gamepads get their own thread");
  if (!started) return;
  const Pumped before = Pump(0.5, 4000);
  g_search_ms.store(300);
  const Pumped during = Pump(1.0, 4000);
  const int searched = g_search_ms.load();
  std::printf("      4000 mouse reports/s: %.0f turns/s, %.0f moves/s to roblox, longest turn %.1f ms; with a 300 ms "
              "search for controllers %.0f turns/s, %.0f moves/s, longest %.1f ms\n",
              before.turns_per_s, before.moves_per_s, before.longest_ms, during.turns_per_s, during.moves_per_s,
              during.longest_ms);
  Expect(before.turns_per_s >= 1000, "the pump turns for every mouse report it can");
  Expect(searched == 0 && during.longest_ms < 30, "and a slow search for controllers doesn't hold the mouse up");
  Expect(g_pad_reads.load() > 0 && g_pad_reads_in_turns.load() == 0, "no turn looks for controllers itself");
  pads.Shutdown();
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

void PushFocus(bool gained) {
  int count = 0;
  SDL_Window** windows = SDL_GetWindows(&count);
  SDL_Event event{};
  event.type = gained ? SDL_EVENT_WINDOW_FOCUS_GAINED : SDL_EVENT_WINDOW_FOCUS_LOST;
  event.window.windowID = count > 0 ? SDL_GetWindowID(windows[0]) : 0;
  SDL_free(windows);
  SDL_PushEvent(&event);
  blox7::window::PumpEvents();
}

uint64_t MovesOverTheGame() {
  const uint64_t before = g_moves.load();
  for (int i = 0; i < 5; ++i) {
    SDL_Event event{};
    event.type = SDL_EVENT_MOUSE_MOTION;
    event.motion.x = 100.0f + i;
    event.motion.xrel = 1.0f;
    SDL_PushEvent(&event);
    blox7::window::PumpEvents();
  }
  return g_moves.load() - before;
}

void LockedInTheBackground() {
  PushFocus(false);
  Expect(MovesOverTheGame() == 5 && blox7::window::HardwareCursorAllowed(),
         "in the background with a free mouse roblox sees it and windows draws its cursor");
  g_center_lock = true;
  blox7::window::PumpEvents();
  Expect(MovesOverTheGame() == 0, "in the background with the mouse locked roblox sees no moves");
  Expect(!blox7::window::HardwareCursorAllowed(), "and roblox keeps drawing its cursor in the middle");
  g_center_lock = false;
  blox7::window::PumpEvents();
  Expect(MovesOverTheGame() == 5 && blox7::window::HardwareCursorAllowed(),
         "once the game lets go the moves are back, still in the background");
  PushFocus(true);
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
  blox7::window::HardwareCursorPicture stock = Picture(64, 30);
  for (int i = 0; i < 64 * 64; ++i) {
    const int x = i % 64, y = i / 64;
    stock.rgba[static_cast<std::size_t>(i) * 4 + 3] = x >= 27 && x < 48 && y >= 32 && y < 60 ? 255 : 0;
  }
  const SDL_Cursor* cut = Show(stock);
  Expect(cut != nullptr && cut != SDL_GetDefaultCursor() && g_cursor_made[0] == 32 && g_cursor_made[1] == 32 &&
             g_cursor_made[2] == 5 && g_cursor_made[3] == 0,
         "the stock arrow becomes a 32x32 Windows cursor with its tip in the same place");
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

void PushKey() {
  SDL_Event key{};
  key.type = SDL_EVENT_KEY_DOWN;
  key.key.scancode = SDL_SCANCODE_A;
  key.key.key = SDLK_A;
  key.key.down = true;
  SDL_PushEvent(&key);
}

void HoldTurn(int step) {
  Pump(0.05, 0);
  g_slow_step.store(step);
  if (step == 0) blox7::window::PostHardwareCursor(Picture(64, static_cast<std::uint8_t>(77)));
  if (step >= 2) PushKey();
  for (int turn = 0; turn < 200 && g_slow_step.load() == step; ++turn) {
    blox7::window::PumpEvents();
    blox7::window::PaceInputPump();
  }
}

void StepNames() {
  static const char* const kNames[] = {"window work", "Windows messages", "input delivery"};
  const bool cycles = __w32_perf_thread_cycles() != 0;
  if (!cycles) std::printf("      no invariant TSC here, so no turn may be named\n");
  for (int step = 0; step < 3; ++step) {
    HoldTurn(step);
    Expect(g_slow_step.load() == -1 && g_last_step == (cycles ? step : -1) && g_last_ns >= 25000000,
           std::string("a turn that runs 30 ms in ") + kNames[step] + (cycles ? " is named for it" : " is not named") +
               " (step " + std::to_string(g_last_step) + ", " + std::to_string(g_last_ns / 1000000) + " ms)");
  }
  Show({});
}

using Win32Handle = void*(__attribute__((ms_abi))*)();
using Win32Priority = int(__attribute__((ms_abi))*)(void*, int);
using Win32GetAffinity = int(__attribute__((ms_abi))*)(void*, uintptr_t*, uintptr_t*);
using Win32SetAffinity = int(__attribute__((ms_abi))*)(void*, uintptr_t);

void* SpinWhenTold(void*) {
  void* kernel32 = __w32_pe_open("kernel32.dll");
  const auto thread = reinterpret_cast<Win32Handle>(__w32_pe_symbol(kernel32, "GetCurrentThread"));
  const auto priority = reinterpret_cast<Win32Priority>(__w32_pe_symbol(kernel32, "SetThreadPriority"));
  if (thread == nullptr || priority == nullptr || !priority(thread(), 15)) g_spin_stop.store(true);
  while (sem_wait(&g_spin_go) == 0 && !g_spin_stop.load()) Spin(0.03);
  return nullptr;
}

void StuckNames() {
  if (__w32_perf_thread_cycles() == 0) return;
  HoldTurn(kAsleep);
  Expect(g_slow_step.load() == -1 && g_last_step == 5 && g_last_ns >= 25000000,
         "a turn that waits 30 ms in input delivery is stuck there (step " + std::to_string(g_last_step) + ", " +
             std::to_string(g_last_ns / 1000000) + " ms)");
}

void OtherThread() {
  void* kernel32 = __w32_pe_open("kernel32.dll");
  const auto process = reinterpret_cast<Win32Handle>(__w32_pe_symbol(kernel32, "GetCurrentProcess"));
  const auto get = reinterpret_cast<Win32GetAffinity>(__w32_pe_symbol(kernel32, "GetProcessAffinityMask"));
  const auto set = reinterpret_cast<Win32SetAffinity>(__w32_pe_symbol(kernel32, "SetProcessAffinityMask"));
  uintptr_t mask = 0, system = 0;
  const bool held = process != nullptr && get != nullptr && set != nullptr && get(process(), &mask, &system) &&
                    mask != 0 && set(process(), mask & (0 - mask));
  Expect(held, "the process can be held to one CPU");
  if (!held) return;
  sem_init(&g_spin_go, 0, 0);
  pthread_t spinner;
  pthread_create(&spinner, nullptr, SpinWhenTold, nullptr);
  usleep(50000);
  Expect(!g_spin_stop.load(), "the other thread runs at time-critical priority");
  for (int round = 0; round < 3 && !g_spin_stop.load(); ++round) {
    HoldTurn(kOtherThread);
    Expect(g_slow_step.load() == -1 && g_last_step == 5 && g_last_ns >= 25000000,
           "a turn held up 30 ms only by another thread on its CPU is stuck in the step it was in (step " +
               std::to_string(g_last_step) + ", " + std::to_string(g_last_ns / 1000000) + " ms)");
  }
  g_spin_stop.store(true);
  sem_post(&g_spin_go);
  pthread_join(spinner, nullptr);
  set(process(), mask);
}

template <typename Fn>
bool HookSdlImport(const char* dll, const char* function, Fn replacement, Fn* original) {
  using ProtectFn = int(__attribute__((ms_abi)) *)(void*, size_t, uint32_t, uint32_t*);
  const auto protect = reinterpret_cast<ProtectFn>(__w32_pe_symbol(__w32_pe_open("kernel32.dll"), "VirtualProtect"));
  auto* base = static_cast<uint8_t*>(__w32_pe_open("SDL3.dll"));
  if (protect == nullptr || base == nullptr) return false;
  uint32_t headers = 0;
  uint32_t imports = 0;
  std::memcpy(&headers, base + 0x3c, sizeof headers);
  std::memcpy(&imports, base + headers + 24 + 112 + 8, sizeof imports);
  for (const uint8_t* entry = base + imports;; entry += 20) {
    uint32_t names = 0;
    uint32_t name_of_dll = 0;
    uint32_t slots = 0;
    std::memcpy(&names, entry, sizeof names);
    std::memcpy(&name_of_dll, entry + 12, sizeof name_of_dll);
    std::memcpy(&slots, entry + 16, sizeof slots);
    if (name_of_dll == 0) return false;
    if (strcasecmp(reinterpret_cast<const char*>(base + name_of_dll), dll) != 0) continue;
    auto* name = reinterpret_cast<const uint64_t*>(base + names);
    auto* slot = reinterpret_cast<uint64_t*>(base + slots);
    for (; *name != 0; ++name, ++slot) {
      if ((*name >> 63) != 0 ||
          std::strcmp(reinterpret_cast<const char*>(base + (*name & 0x7fffffff) + 2), function) != 0) {
        continue;
      }
      uint32_t old = 0;
      if (!protect(slot, sizeof *slot, 4, &old)) return false;
      *original = reinterpret_cast<Fn>(*slot);
      __atomic_store_n(slot, reinterpret_cast<uint64_t>(replacement), __ATOMIC_RELEASE);
      protect(slot, sizeof *slot, old, &old);
      return true;
    }
    return false;
  }
}

void PumpsPerWake() {
  g_pump_thread.store(static_cast<uint32_t>(SDL_GetCurrentThreadID()));
  g_thread_id = reinterpret_cast<ThreadIdFn>(__w32_pe_symbol(__w32_pe_open("kernel32.dll"), "GetCurrentThreadId"));
  if (g_thread_id == nullptr ||
      !HookSdlImport("USER32.dll", "PeekMessageW", &CountingPeekMessage, &g_peek_message) ||
      !HookSdlImport("KERNEL32.dll", "QueryPerformanceCounter", &CountingClockRead, &g_read_counter)) {
    Expect(false, "SDL3.dll's window message and clock reads can be counted");
    return;
  }
  g_push_rate.store(1000);
  usleep(20000);
  uint64_t wakes = 0;
  uint64_t wake_pumps = 0;
  uint64_t wake_reads = 0;
  uint64_t wake_own_reads = 0;
  uint64_t wakes_pumping_again = 0;
  uint64_t wakes_taking_nothing = 0;
  uint64_t others = 0;
  uint64_t others_skipping = 0;
  blox7::window::PumpEvents();
  timespec cpu_at_start{};
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu_at_start);
  const double start = NowS();
  while (wakes < 1500 && NowS() - start < 5.0) {
    g_last_wait = -1;
    const uint64_t pumps_at_wait = g_message_pumps.load();
    const uint64_t reads_at_wait = g_clock_reads.load();
    const uint64_t own_reads_at_wait = g_own_clock_reads.load();
    blox7::window::PaceInputPump();
    const bool woke = g_last_wait == 1;
    const uint64_t sdl_pumps = g_sdl_pumps.load();
    const uint64_t taken = g_taken_events.load();
    blox7::window::PumpEvents();
    const bool pumped = g_sdl_pumps.load() != sdl_pumps;
    if (woke) {
      ++wakes;
      wake_pumps += g_message_pumps.load() - pumps_at_wait;
      wake_reads += g_clock_reads.load() - reads_at_wait;
      wake_own_reads += g_own_clock_reads.load() - own_reads_at_wait;
      if (pumped) ++wakes_pumping_again;
      if (g_taken_events.load() == taken) ++wakes_taking_nothing;
    } else {
      ++others;
      if (!pumped) ++others_skipping;
    }
  }
  timespec cpu_at_end{};
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu_at_end);
  const double cpu_us = static_cast<double>(cpu_at_end.tv_sec - cpu_at_start.tv_sec) * 1e6 +
                        static_cast<double>(cpu_at_end.tv_nsec - cpu_at_start.tv_nsec) / 1e3;
  g_push_rate.store(0);
  usleep(20000);
  for (int i = 0; i < 20; ++i) blox7::window::PumpEvents();
  const uint64_t sdl_reads = wake_reads - wake_own_reads;
  std::printf("      1000 mouse reports/s: %llu wakes, %.2f SDL message pumps and %.2f clock reads inside SDL per wake "
              "(Blox7's turn adds %.2f), %llu other turns, %.1f us of pump thread CPU per wake\n",
              static_cast<unsigned long long>(wakes), wakes != 0 ? static_cast<double>(wake_pumps) / wakes : 0.0,
              wakes != 0 ? static_cast<double>(sdl_reads) / wakes : 0.0,
              wakes != 0 ? static_cast<double>(wake_own_reads) / wakes : 0.0, static_cast<unsigned long long>(others),
              wakes != 0 ? cpu_us / static_cast<double>(wakes) : 0.0);
  Expect(wakes >= 500 && wakes_pumping_again == 0, "a turn right after a wait woken by input does not pump SDL again");
  Expect(wakes_taking_nothing == 0, "it still takes the events that woke the wait");
  Expect(others_skipping == 0, "every other turn pumps SDL");
  Expect(wakes != 0 && wake_pumps * 100 <= wakes * 305, "a mouse report costs at most three SDL message pumps");
  Expect(wakes != 0 && sdl_reads * 100 <= wakes * 205, "and at most two clock reads inside SDL");
  Expect(wakes != 0 && wake_own_reads * 100 <= wakes * 305, "Blox7's own turn reads the clock at most three times");
}

SDL_Window* TestWindow() {
  int count = 0;
  SDL_Window** windows = SDL_GetWindows(&count);
  SDL_Window* window = windows != nullptr && count > 0 ? windows[0] : nullptr;
  SDL_free(windows);
  return window;
}

template <typename Run>
std::string LogOf(Run run) {
  std::fflush(stderr);
  const std::string path = (g_state_path.parent_path() / "stderr.txt").string();
  const int saved = dup(2);
  const int file = open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  if (saved < 0 || file < 0) return "no log file";
  dup2(file, 2);
  run();
  std::fflush(stderr);
  dup2(saved, 2);
  close(saved);
  std::string text;
  char part[4096];
  lseek(file, 0, SEEK_SET);
  for (ssize_t n = 0; (n = read(file, part, sizeof part)) > 0;) text.append(part, static_cast<size_t>(n));
  close(file);
  return text;
}

void NestedTurn(void*) {
  ++g_nested_turns;
  blox7::window::PumpEvents();
}

void DragIsNotAStall() {
  SDL_Window* window = TestWindow();
  Expect(window != nullptr, "the test window is there for the drag");
  if (window == nullptr) return;
  g_say_shown = true;
  blox7::window::NoteVulkanPresent();
  blox7::window::PumpEvents();
  blox7::window::SetLiveResizeTick(&NestedTurn, nullptr);
  g_nested_turns = 0;
  const std::string log = LogOf([] {
    g_drag = true;
    blox7::window::PumpEvents();
    g_drag = false;
    blox7::window::PumpEvents();
  });
  blox7::window::SetLiveResizeTick(nullptr, nullptr);
  g_say_shown = false;
  Expect(g_nested_turns == 1, "a drag runs a turn inside the turn that pumps it");
  Expect(log.find("progress watchdog") == std::string::npos,
         "a drag that ends between two frames is not reported as a stall");
  if (log.find("progress watchdog") != std::string::npos) std::printf("      %s", log.c_str());
}

void ResizeWaitsForRoblox() {
  if (std::strcmp(getenv("BLOX7_GRAPHICS_BACKEND"), "direct-vulkan") != 0) return;
  SDL_Window* window = TestWindow();
  int width = 0, height = 0;
  Expect(window != nullptr && SDL_GetWindowSize(window, &width, &height), "the test window has a size");
  if (window == nullptr) return;
  for (int i = 0; i < 5; ++i) blox7::window::PumpEvents();
  const auto resize = [&] {
    blox7::window::NoteVulkanSurfaceOutOfDate();
    SDL_SetWindowSize(window, width + 60, height + 20);
    blox7::window::PumpEvents();
  };
  const std::string at_once = LogOf(resize);
  Expect(at_once.find("queued typed surface") == std::string::npos,
         "the turn that sees a resize leaves the swapchain to Roblox");
  const double start = NowS();
  std::string later;
  while (later.find("queued typed surface") == std::string::npos && NowS() - start < 3.0) {
    later = LogOf([] { blox7::window::PumpEvents(); });
    usleep(2000);
  }
  const double waited = NowS() - start;
  std::printf("      the surface is rebuilt %.2f s after a resize nobody presented for\n", waited);
  Expect(waited > 0.8 && waited < 2.0, "it is rebuilt after a second without a present");
}

void HiddenIsNotMinimized() {
  SDL_Window* window = TestWindow();
  Expect(window != nullptr && (SDL_GetWindowFlags(window) & SDL_WINDOW_HIDDEN) != 0,
         "the test window is still hidden, like before the first frame or after it is destroyed");
  if (window == nullptr) return;
  g_hidden_reports.store(0);
  g_shown_reports.store(0);
  SDL_Event event{};
  event.type = SDL_EVENT_WINDOW_FOCUS_LOST;
  event.window.windowID = SDL_GetWindowID(window);
  SDL_PushEvent(&event);
  blox7::window::PumpEvents();
  Expect(g_shown_reports.load() > 0 && g_hidden_reports.load() == 0,
         "the perf summary is not told a hidden window is minimized");
}

}  // namespace

extern "C" void __w32_perf_shown(int shown) { (shown != 0 ? g_shown_reports : g_hidden_reports).fetch_add(1); }

extern "C" void __w32_perf_pump(int64_t ns, int events, int moves, int step) {
  ++g_counted_turns;
  if (events != 0) ++g_counted_input;
  g_counted_moves += static_cast<uint64_t>(moves);
  g_counted_ns += ns;
  g_last_step = step;
  g_last_ns = ns;
}

extern "C" SDL_WindowFlags SDL_GetWindowFlags(SDL_Window* window) {
  static const auto real =
      reinterpret_cast<SDL_WindowFlags (*)(SDL_Window*)>(dlsym(RTLD_NEXT, "SDL_GetWindowFlags"));
  const SDL_WindowFlags flags = real != nullptr ? real(window) : 0;
  return g_say_shown ? flags & ~SDL_WINDOW_HIDDEN : flags;
}

extern "C" void SDL_PumpEvents(void) {
  g_sdl_pumps.fetch_add(1);
  if (std::exchange(g_drag, false)) {
    Spin(0.005);
    blox7::window::NoteVulkanPresent();
    SDL_Event event{};
    event.type = SDL_EVENT_WINDOW_EXPOSED;
    event.window.windowID = SDL_GetWindowID(TestWindow());
    event.window.data1 = 1;
    SDL_PushEvent(&event);
  }
  if (TakeSlow(1)) Spin(0.03);
  static const auto real = reinterpret_cast<void (*)(void)>(dlsym(RTLD_NEXT, "SDL_PumpEvents"));
  if (real != nullptr) real();
}

extern "C" SDL_Cursor* SDL_CreateColorCursor(SDL_Surface* surface, int hot_x, int hot_y) {
  g_cursor_builds.fetch_add(1);
  g_cursor_made[0] = surface->w, g_cursor_made[1] = surface->h, g_cursor_made[2] = hot_x, g_cursor_made[3] = hot_y;
  if (TakeSlow(0)) Spin(0.03);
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
  if (pthread_equal(pthread_self(), g_main_thread)) g_pad_reads_in_turns.fetch_add(1);
  usleep(static_cast<useconds_t>(g_search_ms.exchange(0)) * 1000);
  static const auto real = reinterpret_cast<void (*)(void)>(dlsym(RTLD_NEXT, "SDL_UpdateJoysticks"));
  if (real != nullptr) real();
}

extern "C" Uint64 SDL_GetTicksNS(void) {
  if (SDL_GetCurrentThreadID() == g_pump_thread.load(std::memory_order_relaxed)) g_own_clock_reads.fetch_add(1);
  static const auto real = reinterpret_cast<Uint64 (*)(void)>(dlsym(RTLD_NEXT, "SDL_GetTicksNS"));
  return real != nullptr ? real() : 0;
}

extern "C" int SDL_PeepEvents(SDL_Event* events, int count, SDL_EventAction action, Uint32 first, Uint32 last) {
  static const auto real = reinterpret_cast<int (*)(SDL_Event*, int, SDL_EventAction, Uint32, Uint32)>(
      dlsym(RTLD_NEXT, "SDL_PeepEvents"));
  const int got = real != nullptr ? real(events, count, action, first, last) : -1;
  if (got > 0 && action == SDL_GETEVENT) g_taken_events.fetch_add(static_cast<uint64_t>(got));
  return got;
}

extern "C" bool SDL_WaitEventTimeout(SDL_Event* event, Sint32 timeout_ms) {
  static const auto real = reinterpret_cast<bool (*)(SDL_Event*, Sint32)>(dlsym(RTLD_NEXT, "SDL_WaitEventTimeout"));
  const bool woke = real != nullptr && real(event, timeout_ms);
  g_last_wait = woke ? 1 : 0;
  return woke;
}

int main(int argc, char** argv) {
  if (argc < 2) {
    std::printf("usage: inputpump <empty directory>\n");
    return 2;
  }
  g_main_thread = pthread_self();
  g_state_path = std::filesystem::path(argv[1]) / "window-state.json";
  std::filesystem::remove(g_state_path);
  setenv("BLOX7_GRAPHICS_BACKEND", "direct-vulkan", 0);
  setenv("BLOX7_SHOW_WINDOW_ON_FIRST_SWAP", "0", 1);
  if (!blox7::window::ConfigureWindowStatePersistence(g_state_path).ok() ||
      !blox7::window::Init(640, 400, "input pump test")) {
    std::printf("FAIL  the hidden test window opens\n");
    return 1;
  }
  Expect(SDL_InitSubSystem(SDL_INIT_GAMEPAD), "SDL gamepads start like in a session");
  int context = 0;
  blox7::window::SetPlatformEventObserver(&Observe, &context);
  blox7::window::SetMouseLockQueryCallback(&GameLock, &context);
  pthread_t pusher;
  pthread_create(&pusher, nullptr, PushMotion, nullptr);
  ControllerSearch();
  FullscreenSave();
  LockedInTheBackground();
  CursorPictures();
  TurnCounters();
  StepNames();
  StuckNames();
  OtherThread();
  PumpsPerWake();
  HiddenIsNotMinimized();
  DragIsNotAStall();
  ResizeWaitsForRoblox();
  g_stop.store(true);
  pthread_join(pusher, nullptr);
  blox7::window::ClearMouseLockQueryCallback();
  blox7::window::ClearPlatformEventObserver();
  blox7::window::Shutdown();
  std::printf("%s\n", g_failures == 0 ? "ok" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
