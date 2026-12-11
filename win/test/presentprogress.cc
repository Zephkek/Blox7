#include <pthread.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "window/present_progress_gate.h"

extern "C" void* __w32_pe_open(const char* utf8_path);
extern "C" void* __w32_pe_symbol(void* module, const char* name);
extern "C" void* __w32_attach_thread();

namespace {

using blox7::window::PresentProgressEvent;
using blox7::window::PresentProgressGate;
using blox7::window::PresentStallReport;
using blox7::window::PresentStallStage;

constexpr uint64_t kMs = 1000000ULL;
constexpr uint64_t kRender = 101;
constexpr uint64_t kLoader = 202;

int g_failures = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

bool Named(const char* name, const char* expected) {
  return name != nullptr && std::strcmp(name, expected) == 0;
}

struct Clock {
  uint64_t now = 1000 * kMs;
  void Advance(uint64_t ms) { now += ms * kMs; }
};

PresentProgressEvent PollFor(PresentProgressGate& gate, Clock& clock, uint64_t ms, bool visible,
                             PresentStallReport* report) {
  PresentProgressEvent last = PresentProgressEvent::kNone;
  for (uint64_t t = 0; t < ms; t += 4) {
    clock.Advance(4);
    const PresentProgressEvent event = gate.Poll(clock.now, visible, report);
    if (event != PresentProgressEvent::kNone) last = event;
  }
  return last;
}

void Frame(PresentProgressGate& gate) {
  const uint64_t token = gate.NotifyCallBegin("vkQueueSubmit", kRender);
  gate.NotifyCallEnd(token, 0);
  gate.NotifyHostPresentBegin();
  gate.NotifyHostPresentEnd();
  gate.NotifyFramePresented(kRender);
}

double NanosecondsPerCall(PresentProgressGate& gate, int threads) {
  constexpr int kCalls = 2000000;
  std::atomic<int> ready{0};
  std::atomic<bool> go{false};
  std::vector<std::thread> workers;
  std::atomic<int64_t> total_ns{0};
  for (int t = 0; t < threads; ++t) {
    workers.emplace_back([&, t] {
      ready.fetch_add(1);
      while (!go.load()) std::this_thread::yield();
      const auto start = std::chrono::steady_clock::now();
      for (int i = 0; i < kCalls; ++i) {
        const uint64_t token = gate.NotifyCallBegin("vkBeginCommandBuffer", 500 + t);
        gate.NotifyCallEnd(token, 0);
      }
      total_ns.fetch_add(
          std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count());
    });
  }
  while (ready.load() != threads) std::this_thread::yield();
  go.store(true);
  for (std::thread& worker : workers) worker.join();
  return static_cast<double>(total_ns.load()) / threads / kCalls;
}

constexpr uint64_t kWorker = 300;

void WaitFor(const std::atomic<int>& value, int expected) {
  while (value.load() != expected) std::this_thread::yield();
}

uint64_t BeginWhenASlotFrees(PresentProgressGate& gate, const char* name, uint64_t thread_id) {
  for (int tries = 0; tries < 2000; ++tries) {
    if (const uint64_t token = gate.NotifyCallBegin(name, thread_id)) return token;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return 0;
}

int ThreadsThatGetASlot(PresentProgressGate& gate, int threads) {
  std::atomic<int> got{0};
  std::atomic<int> done{0};
  std::atomic<int> release{0};
  std::vector<std::thread> probes;
  for (int i = 0; i < threads; ++i) {
    probes.emplace_back([&, i] {
      const uint64_t token = BeginWhenASlotFrees(gate, "vkQueueSubmit", 700 + static_cast<uint64_t>(i));
      gate.NotifyCallEnd(token, 0);
      if (token != 0) got.fetch_add(1);
      done.fetch_add(1);
      WaitFor(release, 1);
    });
  }
  WaitFor(done, threads);
  release.store(1);
  for (std::thread& probe : probes) probe.join();
  return got.load();
}

PresentProgressGate g_missed_gate;

void AThreadThatMissedASlotGetsOneLater() {
  Clock clock;
  PresentStallReport report;
  g_missed_gate.Activate();
  std::atomic<int> held{0};
  std::atomic<int> done{0};
  std::atomic<int> release{0};
  std::vector<std::thread> holders;
  for (int i = 0; i < 32; ++i) {
    holders.emplace_back([&, i] {
      const uint64_t token = g_missed_gate.NotifyCallBegin("vkAllocateCommandBuffers", 500 + static_cast<uint64_t>(i));
      g_missed_gate.NotifyCallEnd(token, 0);
      if (token != 0) held.fetch_add(1);
      done.fetch_add(1);
      WaitFor(release, 1);
    });
  }
  WaitFor(done, 32);
  const uint64_t missed = g_missed_gate.NotifyCallBegin("vkQueueSubmit", kRender);
  g_missed_gate.NotifyCallEnd(missed, 0);
  Expect(held.load() == 32 && missed == 0, "a thread gets no slot while 32 other threads hold them all");
  release.store(1);
  for (std::thread& holder : holders) holder.join();
  const uint64_t token = BeginWhenASlotFrees(g_missed_gate, "vkQueueSubmit", kRender);
  g_missed_gate.NotifyCallEnd(token, 0);
  Expect(token != 0, "it gets one once they exit");
  for (int i = 0; i < 10; ++i) {
    Frame(g_missed_gate);
    PollFor(g_missed_gate, clock, 16, true, &report);
  }
  const uint64_t stuck = g_missed_gate.NotifyCallBegin("vkWaitForFences", kRender);
  Expect(PollFor(g_missed_gate, clock, 5200, true, &report) == PresentProgressEvent::kStalled &&
             report.stage == PresentStallStage::kInsideVulkanCall && Named(report.call_name, "vkWaitForFences"),
         "so its stuck vkWaitForFences is named");
  g_missed_gate.NotifyCallEnd(stuck, 0);
}

PresentProgressGate g_teardown_gate;
std::atomic<int> g_teardown_step{0};

struct TeardownPool {
  ~TeardownPool() {
    const uint64_t token = g_teardown_gate.NotifyCallBegin("vkDestroyCommandPool", kWorker);
    g_teardown_step.store(1);
    WaitFor(g_teardown_step, 2);
    g_teardown_gate.NotifyCallEnd(token, 0);
  }
};

void ACallMadeWhileAThreadExitsKeepsItsOwnSlot() {
  Clock clock;
  PresentStallReport report;
  g_teardown_gate.Activate();
  std::thread worker([] {
    static thread_local TeardownPool pool;
    (void)&pool;
    const uint64_t token = g_teardown_gate.NotifyCallBegin("vkAllocateCommandBuffers", kWorker);
    g_teardown_gate.NotifyCallEnd(token, 0);
  });
  WaitFor(g_teardown_step, 1);
  std::atomic<int> render_step{0};
  std::thread render([&] {
    for (int i = 0; i < 10; ++i) Frame(g_teardown_gate);
    render_step.store(1);
    WaitFor(render_step, 2);
  });
  WaitFor(render_step, 1);
  Expect(PollFor(g_teardown_gate, clock, 5200, true, &report) == PresentProgressEvent::kStalled &&
             report.stage == PresentStallStage::kBeforeHostPresent && Named(report.last_call_name, "vkQueueSubmit"),
         "a call made while another thread exits leaves the render thread's slot alone");
  Expect(Named(report.other_call_name, "vkDestroyCommandPool") && report.other_thread_id == kWorker,
         "and is named on the exiting thread");
  render_step.store(2);
  render.join();
  g_teardown_step.store(2);
  worker.join();
}

PresentProgressGate g_handover_gate;

void ASlotLeftInsideACallComesBackOutsideOne() {
  Clock clock;
  PresentStallReport report;
  g_handover_gate.Activate();
  std::atomic<int> done{0};
  std::atomic<int> release{0};
  std::vector<std::thread> holders;
  for (int i = 0; i < 31; ++i) {
    holders.emplace_back([&, i] {
      const uint64_t token = g_handover_gate.NotifyCallBegin("vkAllocateCommandBuffers", 500 + static_cast<uint64_t>(i));
      g_handover_gate.NotifyCallEnd(token, 0);
      done.fetch_add(1);
      WaitFor(release, 1);
    });
  }
  WaitFor(done, 31);
  std::thread([] { g_handover_gate.NotifyCallBegin("vkQueueSubmit", kWorker); }).join();
  std::atomic<int> render_step{0};
  std::thread render([&] {
    g_handover_gate.NotifyCallEnd(BeginWhenASlotFrees(g_handover_gate, "vkQueueSubmit", kRender), 0);
    for (int i = 0; i < 10; ++i) Frame(g_handover_gate);
    render_step.store(1);
    WaitFor(render_step, 2);
  });
  WaitFor(render_step, 1);
  Expect(PollFor(g_handover_gate, clock, 5200, true, &report) == PresentProgressEvent::kStalled &&
             report.stage == PresentStallStage::kBeforeHostPresent && Named(report.last_call_name, "vkQueueSubmit"),
         "a slot whose thread ended inside a call goes to the next thread outside one");
  render_step.store(2);
  render.join();
  release.store(1);
  for (std::thread& holder : holders) holder.join();
}

PresentProgressGate g_late_gate;
pthread_key_t g_late_key;
std::atomic<int> g_late_round{0};
std::atomic<uint64_t> g_late_token{0};

void LateKeyDestructor(void*) {
  if (g_late_round.fetch_add(1) + 1 < 3) {
    pthread_setspecific(g_late_key, &g_late_round);
    return;
  }
  const uint64_t token = g_late_gate.NotifyCallBegin("vkDestroyCommandPool", kWorker);
  g_late_gate.NotifyCallEnd(token, 0);
  g_late_token.store(token);
}

void ALateKeyDestructorLeavesNoSlotBehind() {
  pthread_key_create(&g_late_key, LateKeyDestructor);
  std::thread worker([] {
    const uint64_t token = g_late_gate.NotifyCallBegin("vkAllocateCommandBuffers", kWorker);
    g_late_gate.NotifyCallEnd(token, 0);
    pthread_setspecific(g_late_key, &g_late_round);
  });
  worker.join();
  Expect(g_late_round.load() == 3 && g_late_token.load() != 0,
         "a key destructor in the third round makes a watched call");
  const int got = ThreadsThatGetASlot(g_late_gate, 32);
  Expect(got == 32, "and every slot comes back after the thread exits (" + std::to_string(got) + " of 32)");
}

PresentProgressGate g_adopted_gate;

__attribute__((ms_abi, no_stack_protector)) uint32_t AdoptedThread(void*) {
  __w32_attach_thread();
  const uint64_t token = g_adopted_gate.NotifyCallBegin("vkQueueSubmit", kWorker);
  g_adopted_gate.NotifyCallEnd(token, 0);
  return token != 0 ? 0 : 1;
}

void AWindowsThreadGivesItsSlotBack() {
  using ThreadProc = uint32_t(__attribute__((ms_abi)) *)(void*);
  using CreateThreadFn =
      void*(__attribute__((ms_abi)) *)(void*, size_t, ThreadProc, void*, uint32_t, uint32_t*);
  using WaitFn = uint32_t(__attribute__((ms_abi)) *)(void*, uint32_t);
  using ExitCodeFn = int32_t(__attribute__((ms_abi)) *)(void*, uint32_t*);
  using CloseFn = int32_t(__attribute__((ms_abi)) *)(void*);
  void* const kernel32 = __w32_pe_open("kernel32.dll");
  const auto create = reinterpret_cast<CreateThreadFn>(__w32_pe_symbol(kernel32, "CreateThread"));
  const auto wait = reinterpret_cast<WaitFn>(__w32_pe_symbol(kernel32, "WaitForSingleObject"));
  const auto exit_code = reinterpret_cast<ExitCodeFn>(__w32_pe_symbol(kernel32, "GetExitCodeThread"));
  const auto close = reinterpret_cast<CloseFn>(__w32_pe_symbol(kernel32, "CloseHandle"));
  void* const thread = create(nullptr, 0, AdoptedThread, nullptr, 0, nullptr);
  uint32_t code = 1;
  if (thread != nullptr) {
    wait(thread, 0xffffffffU);
    exit_code(thread, &code);
    close(thread);
  }
  Expect(code == 0, "a Windows thread that never runs pthread_exit makes a watched call");
  const int got = ThreadsThatGetASlot(g_adopted_gate, 32);
  Expect(got == 32, "and its slot comes back when it ends (" + std::to_string(got) + " of 32)");
}

}  // namespace

int main() {
  static PresentProgressGate gate;
  Clock clock;
  PresentStallReport report;

  Expect(gate.Poll(clock.now, true, &report) == PresentProgressEvent::kNone, "nothing before activate");
  Expect(gate.Activate(), "activate");
  Expect(!gate.Activate(), "a second activate is refused");
  Expect(PollFor(gate, clock, 6000, true, &report) == PresentProgressEvent::kNone,
         "no report before the first frame");

  for (int i = 0; i < 10; ++i) {
    Frame(gate);
    PollFor(gate, clock, 16, true, &report);
  }
  Expect(PollFor(gate, clock, 4900, true, &report) == PresentProgressEvent::kNone, "4.9 s without a frame is quiet");
  Expect(PollFor(gate, clock, 200, true, &report) == PresentProgressEvent::kStalled, "5 s without a frame reports");
  Expect(report.stage == PresentStallStage::kBeforeHostPresent, "the render thread is not in a watched call");
  Expect(report.stalled_ns >= 5000 * kMs && report.stalled_ns < 5100 * kMs,
         "stalled for about 5 s (" + std::to_string(report.stalled_ns / kMs) + " ms)");
  Expect(Named(report.last_call_name, "vkQueueSubmit") && report.last_call_ago_ns >= 5000 * kMs,
         "last call and how long ago it ended (" + std::to_string(report.last_call_ago_ns / kMs) + " ms)");
  Expect(PollFor(gate, clock, 3000, true, &report) == PresentProgressEvent::kNone, "one report per stall");
  Frame(gate);
  Expect(PollFor(gate, clock, 4, true, &report) == PresentProgressEvent::kResumed, "frames coming back are reported");
  Expect(report.stalled_ns >= 8000 * kMs && report.stalled_ns < 8300 * kMs,
         "resumed after the whole stall (" + std::to_string(report.stalled_ns / kMs) + " ms)");

  const uint64_t stuck = gate.NotifyCallBegin("vkWaitForFences", kRender);
  Expect(PollFor(gate, clock, 5200, true, &report) == PresentProgressEvent::kStalled, "a stuck call reports");
  Expect(report.stage == PresentStallStage::kInsideVulkanCall && Named(report.call_name, "vkWaitForFences") &&
             report.call_ns >= 4900 * kMs,
         "inside vkWaitForFences for " + std::to_string(report.call_ns / kMs) + " ms");
  gate.NotifyCallEnd(stuck, 0);
  Frame(gate);
  Expect(PollFor(gate, clock, 4, true, &report) == PresentProgressEvent::kResumed, "resumed after the call");

  gate.NotifyHostPresentBegin();
  Expect(PollFor(gate, clock, 5200, true, &report) == PresentProgressEvent::kStalled, "a stuck present reports");
  Expect(report.stage == PresentStallStage::kInsideHostPresent && report.call_ns >= 4900 * kMs,
         "inside the driver's present for " + std::to_string(report.call_ns / kMs) + " ms");
  gate.NotifyHostPresentEnd();
  gate.NotifyFramePresented(kRender);
  PollFor(gate, clock, 4, true, &report);

  std::atomic<int> loader_step{0};
  std::thread loader_thread([&] {
    const uint64_t token = gate.NotifyCallBegin("vkAllocateMemory", kLoader);
    loader_step.store(1);
    while (loader_step.load() != 2) std::this_thread::yield();
    gate.NotifyCallEnd(token, 0);
  });
  while (loader_step.load() != 1) std::this_thread::yield();
  int events = 0;
  for (int i = 0; i < 400; ++i) {
    Frame(gate);
    clock.Advance(16);
    if (gate.Poll(clock.now, true, &report) != PresentProgressEvent::kNone) ++events;
  }
  Expect(events == 0, "a call stuck on another thread is quiet while frames keep coming");
  Expect(PollFor(gate, clock, 5200, true, &report) == PresentProgressEvent::kStalled &&
             Named(report.other_call_name, "vkAllocateMemory") && report.other_thread_id == kLoader &&
             report.other_call_ns >= 10000 * kMs,
         "a call stuck on another thread is named when frames stop (" +
             std::to_string(report.other_call_ns / kMs) + " ms)");
  Expect(report.stage == PresentStallStage::kBeforeHostPresent,
         "and the render thread is still not in a watched call");
  loader_step.store(2);
  loader_thread.join();
  Frame(gate);
  PollFor(gate, clock, 4, true, &report);

  Expect(PollFor(gate, clock, 20000, false, &report) == PresentProgressEvent::kNone,
         "a minimized window never reports");
  Expect(PollFor(gate, clock, 4000, true, &report) == PresentProgressEvent::kNone,
         "restoring starts the clock again");
  Frame(gate);
  PollFor(gate, clock, 4, true, &report);

  PollFor(gate, clock, 1000, true, &report);
  Expect(gate.QuietNs(clock.now) >= 1000 * kMs && gate.QuietNs(clock.now) < 1100 * kMs,
         "quiet time counts from the last frame (" + std::to_string(gate.QuietNs(clock.now) / kMs) + " ms)");
  PollFor(gate, clock, 3960, true, &report);
  const uint64_t late = gate.NotifyCallBegin("vkQueueSubmit", kRender);
  Expect(PollFor(gate, clock, 100, true, &report) == PresentProgressEvent::kStalled &&
             report.stage == PresentStallStage::kInsideVulkanCall && Named(report.call_name, "vkQueueSubmit") &&
             report.call_ns < 100 * kMs,
         "a call that began just before the report is named with its own time (" +
             std::to_string(report.call_ns / kMs) + " ms)");
  gate.NotifyCallEnd(late, 0);
  Frame(gate);
  PollFor(gate, clock, 4, true, &report);
  PollFor(gate, clock, 4960, true, &report);
  gate.NotifyHostPresentBegin();
  Expect(PollFor(gate, clock, 100, true, &report) == PresentProgressEvent::kStalled &&
             report.stage == PresentStallStage::kInsideHostPresent && report.call_ns < 100 * kMs,
         "a present that began just before the report is named with its own time (" +
             std::to_string(report.call_ns / kMs) + " ms)");
  gate.NotifyHostPresentEnd();
  gate.NotifyFramePresented(kRender);
  PollFor(gate, clock, 4, true, &report);
  PollFor(gate, clock, 2000, false, &report);
  Expect(gate.QuietNs(clock.now) < 10 * kMs, "minimized time is not quiet time");

  int observed = 0;
  for (int i = 0; i < 100; ++i) {
    std::thread short_lived([&] {
      const uint64_t token = gate.NotifyCallBegin("vkResetFences", 1000 + static_cast<uint64_t>(i));
      if (token != 0) ++observed;
      gate.NotifyCallEnd(token, 0);
    });
    short_lived.join();
  }
  Expect(observed == 100, "slots come back when threads exit (" + std::to_string(observed) + " of 100 observed)");

  const double one = NanosecondsPerCall(gate, 1);
  const double four = NanosecondsPerCall(gate, 4);
  Expect(one < 100.0, "begin and end cost " + std::to_string(one) + " ns on one thread");
  std::printf("info  begin and end cost %.1f ns on four threads\n", four);

  gate.Deactivate();
  Expect(PollFor(gate, clock, 6000, true, &report) == PresentProgressEvent::kNone, "nothing after deactivate");

  AThreadThatMissedASlotGetsOneLater();
  ACallMadeWhileAThreadExitsKeepsItsOwnSlot();
  ASlotLeftInsideACallComesBackOutsideOne();
  ALateKeyDestructorLeavesNoSlotBehind();
  AWindowsThreadGivesItsSlotBack();

  std::printf("%s: %d failure(s)\n", g_failures == 0 ? "PASS" : "FAIL", g_failures);
  return g_failures == 0 ? 0 : 1;
}
