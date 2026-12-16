#include <cstdint>
#include <cstdio>
#include <string>
#include <variant>
#include <vector>

#include "window/key_release_gate.h"

namespace {

using blox7::platform::KeyEvent;
using blox7::platform::MouseButtonEvent;
using blox7::platform::PlatformEvent;
using blox7::platform::WindowFocusEvent;
using blox7::window::KeyReleaseGate;

constexpr std::uint32_t kA = 4, kS = 22, kD = 7, kLShift = 225, kCapsLock = 57;
constexpr std::uint64_t kMs = 1'000'000;

int g_failures = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

PlatformEvent Key(std::uint32_t scancode, bool pressed, bool repeat = false) {
  PlatformEvent event;
  event.payload = KeyEvent{pressed, repeat, scancode, scancode, 0};
  return event;
}

PlatformEvent Focus(bool focused) {
  PlatformEvent event;
  event.payload = WindowFocusEvent{focused};
  return event;
}

std::string Describe(const std::vector<PlatformEvent>& events) {
  std::string out;
  for (const PlatformEvent& event : events) {
    if (!out.empty()) out += ' ';
    if (const auto* key = std::get_if<KeyEvent>(&event.payload)) {
      out += (key->pressed ? '+' : '-') + std::to_string(key->scancode);
    } else if (const auto* focus = std::get_if<WindowFocusEvent>(&event.payload)) {
      out += focus->focused ? "focus" : "blur";
    } else {
      out += "other";
    }
  }
  return out;
}

void Feed(KeyReleaseGate* gate, std::vector<PlatformEvent>* out, const PlatformEvent& event, int frames,
          std::uint64_t now) {
  for (const PlatformEvent& delivered : gate->Admit(event, frames, now)) out->push_back(delivered);
}

}  // namespace

int main() {
  {
    KeyReleaseGate gate;
    std::vector<PlatformEvent> out;
    Feed(&gate, &out, Key(kA, true), 10, 0);
    Feed(&gate, &out, Key(kA, false), 10, 5 * kMs);
    Expect(Describe(out) == "+4", "a tap inside one frame delivers the press and holds the release");
    Expect(gate.holding() && gate.held_total() == 1, "the gate counts the held release");
    Expect(gate.Due(11, 20 * kMs).empty(), "one frame later the release is still held");
    Expect(Describe(gate.Due(12, 30 * kMs)) == "-4", "two frames after the press the release goes out");
    Expect(!gate.holding(), "nothing is held afterwards");
  }
  {
    KeyReleaseGate gate;
    std::vector<PlatformEvent> out;
    Feed(&gate, &out, Key(kA, true), 10, 0);
    Feed(&gate, &out, Key(kA, false), 12, 40 * kMs);
    Expect(Describe(out) == "+4 -4" && !gate.holding(), "a press seen for two frames releases at once");
  }
  {
    KeyReleaseGate gate;
    std::vector<PlatformEvent> out;
    Feed(&gate, &out, Key(kLShift, true), 10, 0);
    Feed(&gate, &out, Key(kLShift, false), 10, 1 * kMs);
    Feed(&gate, &out, Key(kCapsLock, true), 10, 2 * kMs);
    Feed(&gate, &out, Key(kCapsLock, false), 10, 3 * kMs);
    Expect(Describe(out) == "+225 -225 +57 -57" && !gate.holding(), "shift and caps lock are never held");
  }
  {
    KeyReleaseGate gate;
    std::vector<PlatformEvent> out;
    Feed(&gate, &out, Key(kA, true), 10, 0);
    Feed(&gate, &out, Key(kS, true), 10, 1 * kMs);
    Feed(&gate, &out, Key(kD, true), 10, 2 * kMs);
    Feed(&gate, &out, Key(kD, false), 10, 3 * kMs);
    Feed(&gate, &out, Key(kA, false), 10, 4 * kMs);
    Feed(&gate, &out, Key(kS, false), 10, 5 * kMs);
    Expect(Describe(out) == "+4 +22 +7", "three short taps hold all three releases");
    Expect(Describe(gate.Due(12, 30 * kMs)) == "-7 -4 -22", "held releases go out in the order they came");
  }
  {
    KeyReleaseGate gate;
    std::vector<PlatformEvent> out;
    Feed(&gate, &out, Key(kA, true), 10, 0);
    Feed(&gate, &out, Key(kA, false), 10, 1 * kMs);
    Feed(&gate, &out, Key(kA, true), 10, 2 * kMs);
    Expect(Describe(out) == "+4 -4 +4", "a new press of the same key sends its held release first");
    Expect(!gate.holding(), "the earlier release is no longer held");
    Feed(&gate, &out, Key(kA, false), 10, 3 * kMs);
    Expect(gate.holding(), "the second short tap is held again");
  }
  {
    KeyReleaseGate gate;
    std::vector<PlatformEvent> out;
    Feed(&gate, &out, Key(kA, true), 10, 0);
    Feed(&gate, &out, Key(kA, false), 10, 1 * kMs);
    Expect(gate.Due(10, 249 * kMs).empty(), "with no frames the release waits up to 250 ms");
    Expect(Describe(gate.Due(10, 250 * kMs)) == "-4", "with no frames the release goes out after 250 ms");
  }
  {
    KeyReleaseGate gate;
    std::vector<PlatformEvent> out;
    Feed(&gate, &out, Key(kA, true), 10, 0);
    Feed(&gate, &out, Key(kA, false), 10, 400 * kMs);
    Expect(Describe(out) == "+4 -4", "a release 400 ms after the press is not held even without frames");
  }
  {
    KeyReleaseGate gate;
    std::vector<PlatformEvent> out;
    Feed(&gate, &out, Key(kA, true), 10, 0);
    Feed(&gate, &out, Key(kS, true), 10, 1 * kMs);
    Feed(&gate, &out, Key(kS, false), 10, 2 * kMs);
    Feed(&gate, &out, Key(kA, false), 10, 3 * kMs);
    Feed(&gate, &out, Focus(false), 10, 4 * kMs);
    Expect(Describe(out) == "+4 +22 -22 -4 blur", "focus loss sends every held release first, in order");
    Expect(!gate.holding(), "nothing is held after focus loss");
    Feed(&gate, &out, Key(kA, false), 10, 5 * kMs);
    Expect(Describe(out) == "+4 +22 -22 -4 blur -4", "a release after focus loss is not held");
  }
  {
    KeyReleaseGate gate;
    std::vector<PlatformEvent> out;
    Feed(&gate, &out, Key(kA, true), 10, 0);
    Feed(&gate, &out, Key(kA, true, true), 11, 10 * kMs);
    Feed(&gate, &out, Key(kA, false), 12, 20 * kMs);
    Expect(Describe(out) == "+4 +4 -4", "a key repeat does not restart the two frames");
  }
  {
    KeyReleaseGate gate;
    std::vector<PlatformEvent> out;
    Feed(&gate, &out, Key(kA, false), 10, 0);
    Expect(Describe(out) == "-4" && !gate.holding(), "a release without a press seen here goes out at once");
  }
  {
    KeyReleaseGate gate;
    std::vector<PlatformEvent> out;
    PlatformEvent click;
    click.payload = MouseButtonEvent{};
    Feed(&gate, &out, Key(kA, true), 10, 0);
    Feed(&gate, &out, Key(kA, false), 10, 1 * kMs);
    Feed(&gate, &out, click, 10, 2 * kMs);
    Feed(&gate, &out, Focus(true), 10, 3 * kMs);
    Expect(Describe(out) == "+4 other focus" && gate.holding(), "clicks and focus gain pass and keep the hold");
    Expect(Describe(gate.ReleaseAll()) == "-4" && !gate.holding(), "ReleaseAll empties the gate");
  }
  {
    KeyReleaseGate gate;
    std::vector<PlatformEvent> out;
    Feed(&gate, &out, Key(1000, true), 10, 0);
    Feed(&gate, &out, Key(1000, false), 10, 1 * kMs);
    Expect(Describe(out) == "+1000 -1000", "scancodes outside the table pass untouched");
  }
  std::printf("%s\n", g_failures == 0 ? "ALL PASS" : "FAILURES");
  return g_failures == 0 ? 0 : 1;
}
