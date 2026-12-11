#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "window/present_progress_gate.h"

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

}  // namespace

int main() {
  PresentProgressGate gate;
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
  Expect(report.render_thread_id == kRender && report.frame_count == 10, "render thread and frame count");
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

  std::printf("%s: %d failure(s)\n", g_failures == 0 ? "PASS" : "FAIL", g_failures);
  return g_failures == 0 ? 0 : 1;
}
