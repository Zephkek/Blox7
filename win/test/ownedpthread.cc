#include <pthread.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "runtime/owned_pthread.h"

namespace {

using blox7::runtime::OwnedPthread;
using blox7::runtime::OwnedPthreadWaitStatus;

int g_failures = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

std::int64_t NowNs() {
  timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  return now.tv_sec * 1000000000LL + now.tv_nsec;
}

struct Worker {
  int run_ms = 0;
  bool asks = false;
  bool exits = false;
  std::atomic<std::int64_t> asked_ns{0};
  std::atomic<std::int64_t> answered_ns{0};
  std::atomic<std::int64_t> done_ns{0};
};

void* Work(void* context) {
  auto* worker = static_cast<Worker*>(context);
  usleep(static_cast<useconds_t>(worker->run_ms) * 500);
  if (worker->asks) {
    worker->asked_ns.store(NowNs());
    OwnedPthread::WakeWaiters();
    while (worker->answered_ns.load() == 0) usleep(1000);
  }
  usleep(static_cast<useconds_t>(worker->run_ms) * 500);
  worker->done_ns.store(NowNs());
  if (worker->exits) pthread_exit(nullptr);
  return nullptr;
}

struct Farewell {
  Worker* worker = nullptr;
  ~Farewell() {
    if (worker == nullptr) return;
    worker->asked_ns.store(NowNs());
    const std::int64_t give_up = NowNs() + 500000000;
    while (worker->answered_ns.load() == 0 && NowNs() < give_up) usleep(1000);
    worker->done_ns.store(NowNs());
  }
};

thread_local Farewell t_farewell;

void* Leave(void* context) {
  t_farewell.worker = static_cast<Worker*>(context);
  return nullptr;
}

void Answer(void* context) {
  auto* worker = static_cast<Worker*>(context);
  if (worker->asked_ns.load() != 0 && worker->answered_ns.load() == 0) {
    worker->answered_ns.store(NowNs());
  }
}

double Median(std::vector<double> values) {
  std::sort(values.begin(), values.end());
  return values[values.size() / 2];
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::vector<double> joined, answered;
  bool all_joined = true;
  for (int i = 0; i < 25; ++i) {
    Worker worker;
    worker.run_ms = 20 + i % 7;
    worker.asks = true;
    OwnedPthread thread;
    all_joined &= thread.Start(&Work, &worker, 0) == 0;
    const auto result = thread.WaitFor(-1, 10, &Answer, &worker);
    const std::int64_t back = NowNs();
    all_joined &= result.joined();
    answered.push_back((worker.answered_ns.load() - worker.asked_ns.load()) /
                       1e6);
    joined.push_back((back - worker.done_ns.load()) / 1e6);
  }
  char line[160];
  Expect(all_joined, "25 threads that ask the owner for help all join");
  std::snprintf(line, sizeof line,
                "a request reaches the waiting owner at once (median %.2f ms "
                "with a 10 ms poll)",
                Median(answered));
  Expect(Median(answered) < 2.0, line);
  std::snprintf(line, sizeof line,
                "the owner joins a finished thread within 2 ms (median %.2f "
                "ms with a 10 ms poll)",
                Median(joined));
  Expect(Median(joined) < 2.0, line);

  Worker exiting;
  exiting.run_ms = 20;
  exiting.exits = true;
  OwnedPthread leaver;
  leaver.Start(&Work, &exiting, 0);
  Expect(leaver.WaitFor(1000, 10).joined(),
         "a thread that leaves through pthread_exit still joins");

  Worker slow;
  slow.run_ms = 300;
  OwnedPthread sleeper;
  sleeper.Start(&Work, &slow, 0);
  const std::int64_t started = NowNs();
  const auto timed_out = sleeper.WaitFor(50, 10);
  const double waited_ms = (NowNs() - started) / 1e6;
  std::snprintf(line, sizeof line,
                "a wait still times out on time (%.1f ms for 50 ms)",
                waited_ms);
  Expect(timed_out.status == OwnedPthreadWaitStatus::kTimedOut &&
             waited_ms >= 45 && waited_ms < 200,
         line);
  Expect(sleeper.WaitFor(-1, 10).joined(), "and joins after it");

  Worker helped;
  OwnedPthread leaving;
  leaving.Start(&Leave, &helped, 0);
  Expect(leaving.WaitFor(5000, 10, &Answer, &helped).joined() &&
             helped.answered_ns.load() != 0,
         "a thread that still needs its owner while it exits gets the help");

  Worker stuck;
  OwnedPthread lingering;
  lingering.Start(&Leave, &stuck, 0);
  const std::int64_t asked = NowNs();
  const auto cut = lingering.WaitFor(100, 10);
  const double cut_ms = (NowNs() - asked) / 1e6;
  std::snprintf(line, sizeof line,
                "a thread stuck in its exit still times out on time (%.1f ms "
                "for 100 ms)",
                cut_ms);
  Expect(cut.status == OwnedPthreadWaitStatus::kTimedOut && cut_ms < 300, line);
  Expect(lingering.WaitFor(-1, 10).joined(), "and joins once it lets go");

  std::printf("%s\n", g_failures == 0 ? "ok" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
