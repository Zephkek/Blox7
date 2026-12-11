#include "update/game_pace.h"

#include <time.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>

extern "C" void* __w32_pe_open(const char* utf8_path);
extern "C" void* __w32_pe_symbol(void* module, const char* name);

namespace blox7::update {
namespace {

constexpr std::int64_t kNanosecondsPerSecond = 1000000000;
constexpr std::int64_t kInGameDownloadBytesPerSecond = 128 * 1024;
constexpr std::int64_t kWorkSliceNanoseconds = 8000000;
constexpr std::int64_t kLongestSliceNanoseconds = 100000000;
constexpr std::int64_t kRestPerWork = 3;
constexpr std::uint32_t kSynchronize = 0x00100000U;
constexpr std::uint32_t kWaitObject0 = 0;

using OpenEventWFn = void*(__attribute__((ms_abi)) *)(std::uint32_t, int,
                                                      const char16_t*);
using WaitForSingleObjectFn =
    std::uint32_t(__attribute__((ms_abi)) *)(void*, std::uint32_t);

struct GameEvent {
  void* handle = nullptr;
  WaitForSingleObjectFn wait = nullptr;
};

GameEvent OpenGameEvent() {
  GameEvent event;
  const char* name = std::getenv("BLOX7_GAME_EVENT");
  void* kernel32 = __w32_pe_open("kernel32.dll");
  if (name == nullptr || name[0] == '\0' || kernel32 == nullptr) return event;
  const auto open =
      reinterpret_cast<OpenEventWFn>(__w32_pe_symbol(kernel32, "OpenEventW"));
  event.wait = reinterpret_cast<WaitForSingleObjectFn>(
      __w32_pe_symbol(kernel32, "WaitForSingleObject"));
  if (open == nullptr || event.wait == nullptr) return event;
  const std::string_view text(name);
  const std::u16string wide(text.begin(), text.end());
  event.handle = open(kSynchronize, 0, wide.c_str());
  return event;
}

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
  static const GameEvent event = OpenGameEvent();
  return event.handle != nullptr && event.wait(event.handle, 0) == kWaitObject0;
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
  thread_local std::int64_t since = 0;
  const std::int64_t now = Now();
  if (since == 0 || !InGame()) {
    since = now;
    return;
  }
  const std::int64_t worked = now - since;
  if (worked < kWorkSliceNanoseconds) return;
  SleepFor(std::min(worked, kLongestSliceNanoseconds) * kRestPerWork);
  since = Now();
}

}  // namespace blox7::update
