#include "runtime/game_activity.h"

#include <mutex>

extern "C" void __w32_game_loaded(int on);

namespace blox7 {
namespace runtime {
namespace {

std::mutex g_mutex;
int g_games = 0;
bool g_loaded = false;

void PublishLocked() { __w32_game_loaded(g_loaded ? 1 : 0); }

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

}  // namespace runtime
}  // namespace blox7
