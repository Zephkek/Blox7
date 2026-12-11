#ifndef BLOX7_RUNTIME_GAME_ACTIVITY_H_
#define BLOX7_RUNTIME_GAME_ACTIVITY_H_

namespace blox7 {
namespace runtime {

class GameRunning final {
 public:
  GameRunning();
  ~GameRunning();

  GameRunning(const GameRunning&) = delete;
  GameRunning& operator=(const GameRunning&) = delete;
};

void NoteGameLoaded();

}  // namespace runtime
}  // namespace blox7

#endif  // BLOX7_RUNTIME_GAME_ACTIVITY_H_
