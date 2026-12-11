#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>

#include "window/present_observer.h"

namespace {

using blox7::window::PresentLifecycleGate;
using Clock = std::chrono::steady_clock;

int g_failures = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

double MillisecondsSince(Clock::time_point start) {
  return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

struct Watcher {
  std::atomic<bool> alive{true};
  std::atomic<int> calls{0};
  std::atomic<int> late_calls{0};
  std::atomic<uint64_t> last_serial{0};

  static void Observe(void* context, uint64_t serial) {
    auto* watcher = static_cast<Watcher*>(context);
    if (!watcher->alive.load()) watcher->late_calls.fetch_add(1);
    watcher->calls.fetch_add(1);
    watcher->last_serial.store(serial);
  }
};

void SlowSwap(PresentLifecycleGate* gate, uint64_t serial, int swap_ms, std::atomic<bool>* inside) {
  auto scope = gate->EnterPresent();
  if (!scope) return;
  inside->store(true);
  std::this_thread::sleep_for(std::chrono::milliseconds(swap_ms));
  scope.NotifyObserver(serial);
  inside->store(false);
}

void WaitInside(const std::atomic<bool>& inside) {
  while (!inside.load()) std::this_thread::yield();
}

}  // namespace

int main() {
  PresentLifecycleGate gate;
  Watcher watcher;

  Expect(!gate.Register(&Watcher::Observe, &watcher), "register is refused before the window is active");
  Expect(!gate.EnterPresent(), "no present scope before the window is active");
  Expect(gate.Activate(), "activate");
  Expect(!gate.Activate(), "a second activate is refused");
  Expect(gate.Register(&Watcher::Observe, &watcher), "register once active");
  Expect(!gate.Register(&Watcher::Observe, &watcher), "a second observer is refused");

  {
    std::atomic<bool> inside{false};
    std::thread render(SlowSwap, &gate, 1, 50, &inside);
    WaitInside(inside);
    const Clock::time_point start = Clock::now();
    gate.Clear();
    const double waited = MillisecondsSince(start);
    render.join();
    Expect(waited < 10.0, "clear does not wait for a 50 ms swap (" + std::to_string(waited) + " ms)");
    Expect(watcher.calls.load() == 0, "a swap that ends after the clear does not reach the observer");
  }

  {
    std::atomic<bool> inside{false};
    std::thread render(SlowSwap, &gate, 2, 50, &inside);
    WaitInside(inside);
    const Clock::time_point start = Clock::now();
    const bool registered = gate.Register(&Watcher::Observe, &watcher);
    const double waited = MillisecondsSince(start);
    render.join();
    Expect(registered, "register during a swap");
    Expect(waited < 10.0, "register does not wait for a 50 ms swap (" + std::to_string(waited) + " ms)");
    Expect(watcher.calls.load() == 1 && watcher.last_serial.load() == 2,
           "the swap that ends after the register reaches the observer");
  }

  {
    std::atomic<bool> inside{false};
    std::thread render(SlowSwap, &gate, 3, 50, &inside);
    WaitInside(inside);
    const Clock::time_point start = Clock::now();
    gate.Deactivate();
    const double waited = MillisecondsSince(start);
    const bool in_swap = inside.load();
    render.join();
    Expect(waited >= 30.0 && !in_swap,
           "deactivate waits for the swap in flight (" + std::to_string(waited) + " ms)");
    Expect(watcher.calls.load() == 2 && watcher.last_serial.load() == 3,
           "the swap in flight still reaches the observer before deactivate returns");
    Expect(!gate.Register(&Watcher::Observe, &watcher), "register is refused after deactivate");
    Expect(!gate.EnterPresent(), "no present scope after deactivate");
  }

  {
    Expect(gate.Activate(), "activate again");
    Watcher churn;
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> frames{0};
    std::thread render([&] {
      uint64_t serial = 0;
      while (!stop.load()) {
        auto scope = gate.EnterPresent();
        scope.NotifyObserver(++serial);
        frames.store(serial);
      }
    });
    int rounds = 0;
    const Clock::time_point start = Clock::now();
    while (MillisecondsSince(start) < 500.0) {
      churn.alive.store(true);
      if (gate.Register(&Watcher::Observe, &churn)) {
        std::this_thread::yield();
        gate.Clear();
      }
      churn.alive.store(false);
      ++rounds;
    }
    stop.store(true);
    render.join();
    Expect(rounds > 100 && frames.load() > 100,
           "register and clear race the presents (" + std::to_string(rounds) + " rounds, " +
               std::to_string(frames.load()) + " frames, " + std::to_string(churn.calls.load()) + " calls)");
    Expect(churn.late_calls.load() == 0, "no observer call after clear returned");
    gate.Deactivate();
  }

  std::printf("%s: %d failure(s)\n", g_failures == 0 ? "PASS" : "FAIL", g_failures);
  return g_failures == 0 ? 0 : 1;
}
