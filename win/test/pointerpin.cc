#include <cstdio>
#include <optional>
#include <string>
#include <vector>

#include "window/window_pointer_capture_owner.h"

namespace {

using blox7::window::MouseLockState;
using blox7::window::PointerCaptureBackend;
using blox7::window::PointerCaptureRequest;
using blox7::window::PointerPosition;
using blox7::window::WindowPointerCaptureOwner;

int g_failures = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

class FakeBackend final : public PointerCaptureBackend {
 public:
  bool Apply(const PointerCaptureRequest& request) override {
    requests.push_back(request);
    if (!request.relative_mode || !request.pinned) {
      pinned_ = false;
    } else if (!relative_) {
      pinned_ = allow_pin;
    }
    relative_ = request.relative_mode;
    return true;
  }
  bool pinned() const override { return pinned_; }

  std::vector<PointerCaptureRequest> requests;
  bool allow_pin = true;

 private:
  bool relative_ = false;
  bool pinned_ = false;
};

struct Game {
  MouseLockState lock;
  bool answers = true;

  static bool Query(void* context, MouseLockState* lock) {
    const auto* game = static_cast<const Game*>(context);
    *lock = game->lock;
    return game->answers;
  }
};

struct Session {
  FakeBackend backend;
  Game game;
  WindowPointerCaptureOwner owner{&backend};

  explicit Session(bool hardware_cursor) {
    game.lock.in_place_known = true;
    owner.RegisterQuery(&Game::Query, &game);
    owner.ShowHardwareCursor(hardware_cursor);
    owner.Pump(false);
  }
  const PointerCaptureRequest& last() const { return backend.requests.back(); }
  void Press(bool text = false) { owner.OnRightButton(true, text, PointerPosition{100.0f, 200.0f}); }
  void Release() { owner.OnRightButton(false, false); }
};

void PinnedDrag() {
  Session s(true);
  Expect(!s.owner.captured() && s.owner.cursor_visible(), "pinned drag: free pointer before the press");
  s.Press();
  Expect(!s.owner.captured(), "pinned drag: no capture while the game has not locked the mouse");
  s.game.lock.in_place = true;
  s.owner.Pump(false);
  Expect(s.owner.captured() && s.owner.pinned(), "pinned drag: captured and pinned once the game locks in place");
  Expect(s.last().relative_mode && s.last().pinned && s.last().cursor_visible && !s.last().center,
         "pinned drag: relative, pinned, Windows cursor shown, not centred");
  Expect(!s.last().anchor, "pinned drag: pinned where the pointer is, not at the press point");
  const std::size_t count = s.backend.requests.size();
  s.owner.Pump(false);
  Expect(s.backend.requests.size() == count, "pinned drag: steady frames send nothing new");
  s.game.lock.in_place = false;
  s.Release();
  Expect(!s.owner.captured() && !s.owner.pinned() && s.owner.cursor_visible(),
         "pinned drag: released, unpinned, cursor shown");
  Expect(!s.last().relative_mode && !s.last().pinned, "pinned drag: release request is plain");
}

void NoWindowsCursor() {
  Session s(false);
  s.Press();
  s.game.lock.in_place = true;
  s.owner.Pump(false);
  Expect(s.owner.captured() && !s.owner.pinned(), "no Windows cursor: captured, not pinned");
  Expect(!s.last().cursor_visible && !s.last().pinned, "no Windows cursor: system cursor hidden, Roblox draws");
  Expect(s.last().anchor && s.last().anchor->x == 100.0f && s.last().anchor->y == 200.0f,
         "no Windows cursor: anchor is the press point");
  s.Release();
  Expect(!s.owner.captured(), "no Windows cursor: released");
}

void UnknownLock() {
  Session s(true);
  s.game.lock.in_place_known = false;
  s.Press();
  Expect(s.owner.captured() && !s.owner.pinned(), "unknown lock state: captured on the press, not pinned");
  Expect(!s.last().cursor_visible, "unknown lock state: system cursor hidden");
  s.Release();
  s.game.answers = false;
  s.Press();
  Expect(s.owner.captured() && !s.owner.pinned(), "game not answering: captured, not pinned");
  s.Release();
}

void ShiftLockDuringDrag() {
  Session s(true);
  s.Press();
  s.game.lock.in_place = true;
  s.owner.Pump(false);
  Expect(s.owner.pinned(), "shift lock mid drag: pinned first");
  s.game.lock.in_place = false;
  s.game.lock.center = true;
  s.owner.Pump(false);
  Expect(s.owner.captured() && !s.owner.pinned(), "shift lock mid drag: still captured, unpinned");
  Expect(s.last().center && !s.last().pinned && !s.last().cursor_visible,
         "shift lock mid drag: centred and hidden");
  s.game.lock.center = false;
  s.game.lock.in_place = true;
  s.owner.Pump(false);
  Expect(s.owner.captured() && !s.owner.pinned(), "shift lock off mid drag: no pin until the button is let go");
  s.game.lock.in_place = false;
  s.Release();
  Expect(!s.owner.captured() && s.owner.cursor_visible(), "shift lock mid drag: released");
  s.Press();
  s.game.lock.in_place = true;
  s.owner.Pump(false);
  Expect(s.owner.pinned(), "next drag pins again");
  s.Release();
}

void RefusedPin() {
  Session s(true);
  s.backend.allow_pin = false;
  s.Press();
  s.game.lock.in_place = true;
  s.owner.Pump(false);
  Expect(s.owner.captured() && !s.owner.pinned(), "pin refused: captured, owner knows it is not pinned");
  const std::size_t count = s.backend.requests.size();
  s.owner.Pump(false);
  Expect(s.backend.requests.size() == count, "pin refused: not asked again every frame");
  s.Release();
}

void TextBox() {
  Session s(true);
  s.Press(true);
  Expect(!s.owner.captured(), "typing: no capture while the game has not locked the mouse");
  s.game.lock.in_place = true;
  s.owner.Pump(true);
  Expect(s.owner.captured() && s.owner.pinned(), "typing: a right drag locks the mouse like any other time");
  s.game.lock.in_place = false;
  s.owner.OnRightButton(false, true);
  Expect(!s.owner.captured() && s.owner.cursor_visible(), "typing: released with the button");
  s.game.lock.center = true;
  s.owner.Pump(true);
  Expect(s.owner.captured() && s.last().center, "typing in shift lock or first person: still centred");
  s.game.lock.center = false;
  s.owner.Pump(true);
  s.game.lock.in_place_known = false;
  s.Press(true);
  Expect(!s.owner.captured(), "typing with an unknown lock state: no capture");
  s.Release();
}

void FirstPerson() {
  Session s(true);
  s.game.lock.center = true;
  s.owner.Pump(false);
  Expect(s.owner.captured() && !s.owner.pinned() && !s.owner.cursor_visible(), "first person: centred, hidden");
  s.Press();
  s.game.lock.in_place = true;
  s.owner.Pump(false);
  Expect(s.owner.captured() && !s.owner.pinned(), "first person with the right button: still centred, no pin");
  s.Release();
  s.game.lock = {};
  s.game.lock.in_place_known = true;
  s.owner.Pump(false);
  Expect(!s.owner.captured() && s.owner.cursor_visible(), "first person left: free pointer");
}

void Away() {
  Session s(true);
  s.owner.OnFocusLost();
  Expect(!s.owner.held_away(), "away with a free pointer: nothing is held");
  s.owner.OnFocusGained(false);
  s.game.lock.center = true;
  s.owner.Pump(false);
  Expect(s.owner.captured() && !s.owner.held_away(), "shift lock in front: captured, not held from away");
  s.owner.OnFocusLost();
  Expect(!s.owner.captured() && s.owner.cursor_visible(), "away in shift lock: the pointer is free");
  Expect(s.owner.held_away(), "away in shift lock: the game still holds its lock");
  const std::size_t count = s.backend.requests.size();
  s.owner.Pump(false);
  Expect(s.owner.held_away() && !s.owner.captured() && s.backend.requests.size() == count,
         "away in shift lock: later frames keep it that way and send nothing");
  s.game.lock.center = false;
  s.owner.Pump(false);
  Expect(!s.owner.held_away(), "the game lets go while away: not held anymore");
  s.game.lock.center = true;
  s.owner.Pump(false);
  Expect(s.owner.held_away() && !s.owner.captured(), "the game locks while away: held, pointer still free");
  s.owner.OnFocusGained(false);
  Expect(s.owner.captured() && s.last().center && !s.owner.held_away(), "back: captured and centred again");
  s.owner.OnFocusLost();
  s.game.answers = false;
  s.owner.Pump(false);
  Expect(!s.owner.held_away(), "the game stops answering while away: not held");
  s.game.answers = true;
  s.game.lock.center = false;
  s.owner.OnFocusGained(false);
  s.Press();
  s.game.lock.in_place = true;
  s.owner.Pump(false);
  s.owner.OnFocusLost();
  Expect(!s.owner.captured() && !s.owner.held_away(), "away in the middle of a right drag: released, not held");
}

}  // namespace

int main() {
  PinnedDrag();
  NoWindowsCursor();
  UnknownLock();
  ShiftLockDuringDrag();
  RefusedPin();
  TextBox();
  FirstPerson();
  Away();
  std::printf("%s\n", g_failures == 0 ? "all passed" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
