#include "update/game_pace.h"

#include <time.h>

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

extern "C" void* __w32_pe_open(const char* utf8_path);
extern "C" void* __w32_pe_symbol(void* module, const char* name);

namespace blox7::update {
namespace {

constexpr std::int64_t kNanosecondsPerSecond = 1000000000;
constexpr std::int64_t kInGameDownloadBytesPerSecond = 1024 * 1024;
constexpr std::int64_t kWorkSliceNanoseconds = 8000000;
constexpr std::int64_t kLongestSliceNanoseconds = 100000000;
constexpr std::int64_t kRestPerWork = 3;
constexpr std::uint32_t kSynchronize = 0x00100000U;
constexpr std::uint32_t kWaitObject0 = 0;
constexpr std::uint32_t kInfinite = 0xFFFFFFFFU;

using OpenEventWFn = void*(__attribute__((ms_abi)) *)(std::uint32_t, int,
                                                      const char16_t*);
using OpenProcessFn = void*(__attribute__((ms_abi)) *)(std::uint32_t, int,
                                                       std::uint32_t);
using WaitForMultipleObjectsFn = std::uint32_t(__attribute__((ms_abi)) *)(
    std::uint32_t, void* const*, int, std::uint32_t);
using GetLastErrorFn = std::uint32_t(__attribute__((ms_abi)) *)();
using TerminateProcessFn = int(__attribute__((ms_abi)) *)(void*, std::uint32_t);

struct GameSignal {
  void* handles[2] = {nullptr, nullptr};
  WaitForMultipleObjectsFn wait = nullptr;
  TerminateProcessFn terminate = nullptr;
};

GameSignal OpenGameSignal() {
  GameSignal signal;
  const char* name = std::getenv("BLOX7_GAME_EVENT");
  if (name == nullptr || name[0] == '\0') return signal;
  const char* runtime_pid = std::getenv("BLOX7_RUNTIME_PID");
  const auto pid = static_cast<std::uint32_t>(
      std::strtoul(runtime_pid != nullptr ? runtime_pid : "", nullptr, 10));
  void* kernel32 = __w32_pe_open("kernel32.dll");
  const auto symbol = [&](const char* function) {
    return kernel32 != nullptr ? __w32_pe_symbol(kernel32, function) : nullptr;
  };
  const auto open_event = reinterpret_cast<OpenEventWFn>(symbol("OpenEventW"));
  const auto open_process =
      reinterpret_cast<OpenProcessFn>(symbol("OpenProcess"));
  const auto wait = reinterpret_cast<WaitForMultipleObjectsFn>(
      symbol("WaitForMultipleObjects"));
  const auto last_error =
      reinterpret_cast<GetLastErrorFn>(symbol("GetLastError"));
  const auto terminate =
      reinterpret_cast<TerminateProcessFn>(symbol("TerminateProcess"));
  const std::string_view text(name);
  const std::u16string wide(text.begin(), text.end());
  const bool resolved = open_event != nullptr && open_process != nullptr &&
                        wait != nullptr && terminate != nullptr;
  void* event = resolved ? open_event(kSynchronize, 0, wide.c_str()) : nullptr;
  void* runtime =
      event != nullptr ? open_process(kSynchronize, 0, pid) : nullptr;
  if (runtime == nullptr) {
    std::fprintf(stderr,
                 "[native-updater] warning: cannot see when Blox7 runs a game "
                 "(error %u), updates run at full speed during games\n",
                 last_error != nullptr ? last_error() : 0U);
    return signal;
  }
  signal.handles[0] = runtime;
  signal.handles[1] = event;
  signal.wait = wait;
  signal.terminate = terminate;
  return signal;
}

const GameSignal& Signal() {
  static const GameSignal signal = OpenGameSignal();
  return signal;
}

std::mutex g_work_mutex;
std::int64_t g_work_due = 0;

std::int64_t Now() {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return now.tv_sec * kNanosecondsPerSecond + now.tv_nsec;
}

void SleepFor(std::int64_t nanoseconds) {
  timespec delay{static_cast<time_t>(nanoseconds / kNanosecondsPerSecond),
                 static_cast<long>(nanoseconds % kNanosecondsPerSecond)};
  while (nanosleep(&delay, &delay) != 0 && errno == EINTR) {
  }
}

}  // namespace

bool InGame() {
  const GameSignal& signal = Signal();
  return signal.wait != nullptr &&
         signal.wait(2, signal.handles, 0, 0) == kWaitObject0 + 1;
}

void ExitWithRuntime() {
  const GameSignal& signal = Signal();
  if (signal.wait == nullptr) return;
  std::thread([&signal] {
    if (signal.wait(1, signal.handles, 0, kInfinite) == kWaitObject0) {
      signal.terminate(reinterpret_cast<void*>(static_cast<std::intptr_t>(-1)),
                       128 + SIGTERM);
    }
  }).detach();
}

void PaceDownload(std::size_t bytes) {
  thread_local std::int64_t due = 0;
  if (!InGame()) {
    due = 0;
    return;
  }
  const std::int64_t now = Now();
  due = std::max(due, now) + static_cast<std::int64_t>(bytes) *
                                 kNanosecondsPerSecond /
                                 kInGameDownloadBytesPerSecond;
  if (due > now) SleepFor(due - now);
}

void PaceWork() {
  thread_local std::int64_t last = 0;
  const std::int64_t now = Now();
  if (last == 0 || !InGame()) {
    last = now;
    return;
  }
  const std::int64_t worked = std::min(now - last, kLongestSliceNanoseconds);
  std::int64_t due = 0;
  {
    const std::lock_guard<std::mutex> lock(g_work_mutex);
    g_work_due =
        std::max(g_work_due, now - worked) + worked * (kRestPerWork + 1);
    due = g_work_due;
  }
  if (due - now > kWorkSliceNanoseconds * kRestPerWork) SleepFor(due - now);
  last = Now();
}

}  // namespace blox7::update
