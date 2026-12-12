#include "runtime/game_activity.h"

#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>

extern "C" void* __w32_pe_open(const char* utf8_path);
extern "C" void* __w32_pe_symbol(void* module, const char* name);
extern "C" void __w32_game_loaded(int on);
extern "C" void __w32_perf_in_game(int on);

namespace blox7 {
namespace runtime {
namespace {

using CreateEventWFn = void*(__attribute__((ms_abi)) *)(void*, int, int,
                                                        const char16_t*);
using EventFn = int(__attribute__((ms_abi)) *)(void*);
using GetLastErrorFn = std::uint32_t(__attribute__((ms_abi)) *)();

std::mutex g_mutex;
int g_games = 0;
bool g_loaded = false;
bool g_event_created = false;
void* g_event = nullptr;
EventFn g_set_event = nullptr;
EventFn g_reset_event = nullptr;

std::string EventName() {
  return "Local\\Blox7GameRunning-" + std::to_string(getpid());
}

void PublishEventLocked() {
  if (g_event != nullptr) {
    (g_games > 0 ? g_set_event : g_reset_event)(g_event);
  }
}

void CreateEventLocked() {
  g_event_created = true;
  void* kernel32 = __w32_pe_open("kernel32.dll");
  const auto symbol = [&](const char* name) {
    return kernel32 != nullptr ? __w32_pe_symbol(kernel32, name) : nullptr;
  };
  const auto create = reinterpret_cast<CreateEventWFn>(symbol("CreateEventW"));
  const auto last_error =
      reinterpret_cast<GetLastErrorFn>(symbol("GetLastError"));
  g_set_event = reinterpret_cast<EventFn>(symbol("SetEvent"));
  g_reset_event = reinterpret_cast<EventFn>(symbol("ResetEvent"));
  const std::string name = EventName();
  const std::u16string wide(name.begin(), name.end());
  if (create != nullptr && g_set_event != nullptr && g_reset_event != nullptr) {
    g_event = create(nullptr, 1, 0, wide.c_str());
  }
  if (g_event == nullptr) {
    std::fprintf(stderr,
                 "  [game] the background updater cannot be told about "
                 "games (error %u), it runs at full speed during them\n",
                 last_error != nullptr ? last_error() : 0U);
  }
  PublishEventLocked();
}

void PublishLocked() {
  __w32_game_loaded(g_loaded ? 1 : 0);
  __w32_perf_in_game(g_games > 0 ? 1 : 0);
  PublishEventLocked();
}

}  // namespace

GameRunning::GameRunning() {
  std::lock_guard<std::mutex> lock(g_mutex);
  ++g_games;
  g_loaded = false;
  PublishLocked();
}

GameRunning::~GameRunning() {
  std::lock_guard<std::mutex> lock(g_mutex);
  --g_games;
  g_loaded = g_loaded && g_games > 0;
  PublishLocked();
}

void NoteGameLoaded() {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_loaded = g_games > 0;
  PublishLocked();
}

std::string GameRunningEventName() {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (!g_event_created) CreateEventLocked();
  return g_event != nullptr ? EventName() : std::string();
}

}  // namespace runtime
}  // namespace blox7
