#include <SDL3/SDL.h>
#include <pthread.h>
#include <semaphore.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <variant>
#include <vector>

#include "in_vm.h"
#include "window/window.h"

extern "C" void* __w32_pe_open(const char* utf8_path);
extern "C" void* __w32_pe_symbol(void* module, const char* name);

namespace {

struct MouseInput {
  uint32_t type;
  uint32_t pad;
  int32_t dx;
  int32_t dy;
  uint32_t data;
  uint32_t flags;
  uint32_t time;
  uint32_t pad2;
  uint64_t extra;
};
static_assert(sizeof(MouseInput) == 40);

using SendInputFn = uint32_t(__attribute__((ms_abi)) *)(uint32_t, MouseInput*, int);
using SetCursorPosFn = int(__attribute__((ms_abi)) *)(int, int);
using ThreadFn = void*(__attribute__((ms_abi)) *)();
using SetThreadPriorityFn = int(__attribute__((ms_abi)) *)(void*, int);
using GetThreadPriorityFn = int(__attribute__((ms_abi)) *)(void*);
using SetAffinityFn = uintptr_t(__attribute__((ms_abi)) *)(void*, uintptr_t);
using HoldFn = uint32_t(__attribute__((ms_abi)) *)(void*);
using OpenThreadFn = void*(__attribute__((ms_abi)) *)(uint32_t, int, uint32_t);
using ThreadIdFn = uint32_t(__attribute__((ms_abi)) *)();
using SetTopFn = int(__attribute__((ms_abi)) *)(void*, void*, int, int, int, int, uint32_t);

SendInputFn g_send = nullptr;
SetCursorPosFn g_cursor = nullptr;
ThreadFn g_this_thread = nullptr;
SetThreadPriorityFn g_priority = nullptr;
GetThreadPriorityFn g_level = nullptr;
SetAffinityFn g_affinity = nullptr;
HoldFn g_suspend = nullptr;
HoldFn g_resume = nullptr;
SetTopFn g_place = nullptr;
void* g_main_thread = nullptr;

int g_failures = 0;
std::atomic<int> g_rate{0};
std::vector<double> g_sent;
std::atomic<long> g_work{0};
std::atomic<bool> g_still{false};
std::atomic<bool> g_busy{false};
std::atomic<bool> g_stop{false};
sem_t g_turns[64];
sem_t g_quiet;
int g_threads = 8;
long g_processors = 1;
long g_game_processors = 1;

struct Batch {
  double at;
  int counts;
};
std::vector<Batch> g_batches;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

double NowMs() {
  timespec t{};
  clock_gettime(CLOCK_MONOTONIC, &t);
  return static_cast<double>(t.tv_sec) * 1e3 + static_cast<double>(t.tv_nsec) / 1e6;
}

bool Send(int dx, uint32_t flags) {
  MouseInput input{};
  input.dx = dx;
  input.flags = flags;
  return g_send(1, &input, sizeof input) == 1;
}

void StayOn(long first, long count) {
  g_affinity(g_this_thread(), ((uintptr_t{1} << count) - 1) << first);
}

void* Mouse(void*) {
  StayOn(g_processors - 1, 1);
  g_priority(g_this_thread(), 2);
  double due = NowMs();
  while (!g_stop.load()) {
    const int rate = g_rate.load();
    if (rate == 0) {
      usleep(1000);
      due = NowMs();
      continue;
    }
    const double now = NowMs();
    if (!g_still.load() && Send(1, 0x0001)) g_sent.push_back(now);
    due = std::max(due, now) + 1000.0 / rate;
    while (NowMs() < due) {
    }
  }
  return nullptr;
}

void* Worker(void*) {
  StayOn(0, g_game_processors);
  volatile unsigned x = 0;
  while (!g_stop.load(std::memory_order_relaxed)) {
    if (g_busy.load(std::memory_order_relaxed)) {
      for (int i = 0; i < 20000; ++i) x = x + 1;
      g_work.fetch_add(1, std::memory_order_relaxed);
    } else {
      usleep(2000);
    }
  }
  return nullptr;
}

void* Job(void* index) {
  const long i = reinterpret_cast<long>(index);
  StayOn(0, g_game_processors);
  volatile unsigned x = 0;
  while (!g_stop.load(std::memory_order_relaxed)) {
    sem_wait(&g_turns[i]);
    if (g_busy.load(std::memory_order_relaxed)) {
      for (int part = 0; part < 30; ++part) {
        for (int n = 0; n < 20000; ++n) x = x + 1;
        g_work.fetch_add(1, std::memory_order_relaxed);
      }
    } else {
      usleep(2000);
    }
    sem_post(&g_turns[(i + 1) % g_threads]);
  }
  return nullptr;
}

void* StayAwake(void* processor) {
  StayOn(reinterpret_cast<long>(processor), 1);
  g_priority(g_this_thread(), -15);
  while (!g_stop.load(std::memory_order_relaxed)) {
    if (g_busy.load(std::memory_order_relaxed)) sem_wait(&g_quiet);
  }
  return nullptr;
}

void Observe(void*, const blox7::platform::PlatformEvent& event) {
  const auto* motion = std::get_if<blox7::platform::MouseMotionEvent>(&event.payload);
  if (motion == nullptr || !motion->relative_mode) return;
  g_batches.push_back({NowMs(), static_cast<int>(motion->delta_x)});
}

bool GameLock(void*, blox7::window::MouseLockState* lock) {
  lock->center = true;
  lock->in_place = false;
  lock->in_place_known = true;
  return true;
}

void Run(double ms) {
  const double until = NowMs() + ms;
  while (NowMs() < until) {
    blox7::window::PumpEvents();
    blox7::window::PaceInputPump();
  }
}

double ThreadCpuMs() {
  timespec t{};
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
  return static_cast<double>(t.tv_sec) * 1e3 + static_cast<double>(t.tv_nsec) / 1e6;
}

void* HoldUpInput(void*) {
  for (int i = 0; i < 3; ++i) {
    usleep(100000);
    g_suspend(g_main_thread);
    usleep(40000);
    g_resume(g_main_thread);
  }
  return nullptr;
}

struct Result {
  long work = 0;
  double cpu = 0;
  double delay = 0;
  double at = 0;
  double mean = 0;
  int late = 0;
  int jump = 0;
  int got = 0;
  int sent = 0;
};

Result Measure(int rate, bool busy) {
  g_busy.store(busy);
  Run(busy ? 1000 : 300);
  Send(1, 0x0001);
  Run(100);
  g_batches.clear();
  g_sent.clear();
  const double cpu = ThreadCpuMs();
  const long work = g_work.load();
  g_rate.store(rate);
  Run(2000);
  g_rate.store(0);
  const long worked = g_work.load() - work;
  Run(100);
  if (g_busy.exchange(false)) {
    for (long i = 0; i < g_processors; ++i) sem_post(&g_quiet);
  }
  Result r;
  r.work = worked;
  r.cpu = (ThreadCpuMs() - cpu) / 21;
  r.sent = static_cast<int>(g_sent.size());
  for (std::size_t i = 0; i < g_batches.size(); ++i) {
    for (int count = 0; count < g_batches[i].counts; ++count, ++r.got) {
      if (r.got >= r.sent) continue;
      const double delay = g_batches[i].at - g_sent[r.got];
      r.mean += delay / r.sent;
      if (delay > 8) ++r.late;
      if (delay > r.delay) {
        r.delay = delay;
        r.at = g_sent[r.got] - g_sent[0];
      }
    }
    int frame = 0;
    for (std::size_t j = i; j < g_batches.size() && g_batches[j].at - g_batches[i].at < 16.7; ++j)
      frame += g_batches[j].counts;
    if (frame > r.jump) r.jump = frame;
  }
  return r;
}

std::string Text(const Result& r) {
  char line[200];
  std::snprintf(line, sizeof line,
                "longest delay %.1f ms (at %.0f), %d over 8 ms, mean %.2f ms, biggest jump %d, %d of %d arrived, %.1f%% of a core",
                r.delay, r.at, r.late, r.mean, r.jump, r.got, r.sent, r.cpu);
  return line;
}

}  // namespace

int main(int argc, char** argv) {
  if (!in_vm()) {
    std::printf("this test moves the mouse, it only runs inside a VMware guest\n");
    return 3;
  }
  const int threads = argc > 1 ? std::min(std::atoi(argv[1]), 64) : 8;
  const bool jobs = argc > 3 && std::string(argv[3]) == "jobs";
  const int fast_rate = argc > 4 ? std::atoi(argv[4]) : 4000;
  g_threads = threads;
  g_processors = sysconf(_SC_NPROCESSORS_ONLN);
  g_game_processors = argc > 2 ? std::atol(argv[2]) : g_processors - 1;
  if (g_game_processors < 1 || g_game_processors >= g_processors) {
    std::printf("this test needs a processor of its own for the mouse\n");
    return 3;
  }
  void* user32 = __w32_pe_open("user32.dll");
  void* kernel32 = __w32_pe_open("kernel32.dll");
  g_send = reinterpret_cast<SendInputFn>(__w32_pe_symbol(user32, "SendInput"));
  g_cursor = reinterpret_cast<SetCursorPosFn>(__w32_pe_symbol(user32, "SetCursorPos"));
  g_place = reinterpret_cast<SetTopFn>(__w32_pe_symbol(user32, "SetWindowPos"));
  g_this_thread = reinterpret_cast<ThreadFn>(__w32_pe_symbol(kernel32, "GetCurrentThread"));
  g_priority = reinterpret_cast<SetThreadPriorityFn>(__w32_pe_symbol(kernel32, "SetThreadPriority"));
  g_level = reinterpret_cast<GetThreadPriorityFn>(__w32_pe_symbol(kernel32, "GetThreadPriority"));
  g_suspend = reinterpret_cast<HoldFn>(__w32_pe_symbol(kernel32, "SuspendThread"));
  g_resume = reinterpret_cast<HoldFn>(__w32_pe_symbol(kernel32, "ResumeThread"));
  g_main_thread = reinterpret_cast<OpenThreadFn>(__w32_pe_symbol(kernel32, "OpenThread"))(
      0x0002, 0, reinterpret_cast<ThreadIdFn>(__w32_pe_symbol(kernel32, "GetCurrentThreadId"))());
  g_affinity = reinterpret_cast<SetAffinityFn>(__w32_pe_symbol(kernel32, "SetThreadAffinityMask"));
  setenv("BLOX7_GRAPHICS_BACKEND", "direct3d9", 1);
  if (!blox7::window::Init(640, 400, "input under load test")) {
    std::printf("FAIL  the test window opens: %s\n", SDL_GetError());
    return 1;
  }
  auto* window = static_cast<SDL_Window*>(blox7::window::GetBackendWindow());
  void* hwnd = SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
  int context = 0;
  blox7::window::SetPlatformEventObserver(&Observe, &context);
  SDL_ShowWindow(window);
  g_place(hwnd, reinterpret_cast<void*>(-1), 0, 0, 0, 0, 3);
  for (int tries = 0; tries < 12 && SDL_GetKeyboardFocus() != window; ++tries) {
    int x = 60, y = 500;
    if (tries > 0) {
      SDL_GetWindowPosition(window, &x, &y);
      x += 320;
      y += 200;
    }
    g_cursor(x, y);
    Send(0, 0x0002);
    Send(0, 0x0004);
    Run(500);
  }
  Expect(SDL_GetKeyboardFocus() == window, "the test window has the focus");
  blox7::window::SetMouseLockQueryCallback(&GameLock, &context);
  Run(500);
  Expect(SDL_GetWindowRelativeMouseMode(window), "the game's centre lock holds the mouse");

  std::vector<pthread_t> running;
  const auto start = [&running](void* (*entry)(void*), void* argument) {
    pthread_t thread;
    if (pthread_create(&thread, nullptr, entry, argument) == 0) running.push_back(thread);
  };
  sem_init(&g_quiet, 0, 0);
  for (long i = 0; i < g_processors; ++i) start(StayAwake, reinterpret_cast<void*>(i));
  for (int i = 0; i < threads; ++i) sem_init(&g_turns[i], 0, i + 2 < threads ? 1 : 0);
  for (long i = 0; i < threads; ++i) start(jobs ? Job : Worker, reinterpret_cast<void*>(i));
  start(Mouse, nullptr);
  StayOn(0, g_game_processors);
  std::printf("%d busy threads on %ld of %ld processors\n", threads, g_game_processors, g_processors);

  const Result idle = Measure(1000, false);
  Expect(idle.delay < 12 && idle.sent - idle.got < 3, "an idle pc: " + Text(idle));
  const Result idle_fast = Measure(fast_rate, false);
  Expect(idle_fast.delay < 12, "an idle pc and a fast mouse: " + Text(idle_fast));
  g_still.store(true);
  const Result still = Measure(1000, true);
  g_still.store(false);
  const Result busy = Measure(1000, true);
  Expect(busy.delay < 12 && busy.sent - busy.got < 3, "a busy pc: " + Text(busy));
  Result fast = Measure(fast_rate, true);
  Expect(fast.delay < 12, "a busy pc and a fast mouse: " + Text(fast));
  const bool late = g_level(g_this_thread()) == 1;
  std::printf("      input %s\n", late ? "was late, so its thread goes first" : "was never late, so its thread stays like the others");
  Expect(!late || !jobs, "threads that pause now and then leave input its turn");
  if (!late) {
    pthread_t holder;
    pthread_create(&holder, nullptr, HoldUpInput, nullptr);
    Run(600);
    pthread_join(holder, nullptr);
    Expect(g_level(g_this_thread()) == 1, "input that was held up three times goes first");
    const Result first = Measure(1000, true);
    Expect(first.delay < 12 && first.sent - first.got < 3, "then on a busy pc: " + Text(first));
    fast = Measure(fast_rate, true);
    Expect(fast.delay < 12, "then on a busy pc with a fast mouse: " + Text(fast));
  }
  Expect(fast.cpu < 10, "a fast mouse can't keep a core busy");
  SDL_MinimizeWindow(window);
  Run(500);
  Expect(g_level(g_this_thread()) == 0, "not while the window is minimized");
  SDL_RestoreWindow(window);
  SDL_RaiseWindow(window);
  Run(500);
  Expect(SDL_GetKeyboardFocus() != window || g_level(g_this_thread()) == 1, "and again once it is back in front");
  std::printf("      the busy threads get %.1f%% of their work done while the mouse moves, %.1f%% with the fast mouse\n",
              100.0 * static_cast<double>(busy.work) / static_cast<double>(still.work),
              100.0 * static_cast<double>(fast.work) / static_cast<double>(still.work));

  g_stop.store(true);
  for (int i = 0; i < threads; ++i) sem_post(&g_turns[i]);
  for (long i = 0; i < g_processors; ++i) sem_post(&g_quiet);
  for (const pthread_t thread : running) pthread_join(thread, nullptr);
  blox7::window::ClearMouseLockQueryCallback();
  blox7::window::ClearPlatformEventObserver();
  blox7::window::Shutdown();
  std::printf("%s\n", g_failures == 0 ? "ok" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
