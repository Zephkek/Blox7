#ifndef BLOX7_WINDOW_KEY_RELEASE_GATE_H_
#define BLOX7_WINDOW_KEY_RELEASE_GATE_H_

#include <algorithm>
#include <array>
#include <cstdint>
#include <variant>
#include <vector>

#include "blox7/platform/platform_runtime.h"

namespace blox7 {
namespace window {

class KeyReleaseGate {
 public:
  static constexpr int kMinimumFrames = 2;
  static constexpr std::uint64_t kLongestHoldNs = 250'000'000;

  std::vector<platform::PlatformEvent> Admit(const platform::PlatformEvent& event, int frames, std::uint64_t now_ns) {
    std::vector<platform::PlatformEvent> out;
    if (const auto* focus = std::get_if<platform::WindowFocusEvent>(&event.payload); focus && !focus->focused) {
      ReleaseAll(&out);
      out.push_back(event);
      return out;
    }
    const auto* key = std::get_if<platform::KeyEvent>(&event.payload);
    if (key == nullptr || key->scancode >= kSlots) {
      out.push_back(event);
      return out;
    }
    Slot& slot = slots_[key->scancode];
    if (key->pressed) {
      if (slot.held) Release(&slot, &out);
      if (!key->repeat || !slot.down) {
        slot.down = true;
        slot.frames = frames;
        slot.time_ns = now_ns;
      }
      out.push_back(event);
      return out;
    }
    if (slot.held) Release(&slot, &out);
    const bool young = slot.down && frames - slot.frames < kMinimumFrames && now_ns - slot.time_ns < kLongestHoldNs;
    if (young && !IsModifier(key->scancode)) {
      slot.held = true;
      slot.order = ++next_order_;
      slot.release = event;
      ++held_now_;
      ++held_total_;
      return out;
    }
    slot.down = false;
    out.push_back(event);
    return out;
  }

  std::vector<platform::PlatformEvent> Due(int frames, std::uint64_t now_ns) {
    std::vector<Slot*> due;
    for (Slot& slot : slots_) {
      if (slot.held && (frames - slot.frames >= kMinimumFrames || now_ns - slot.time_ns >= kLongestHoldNs))
        due.push_back(&slot);
    }
    return Drain(due);
  }

  std::vector<platform::PlatformEvent> ReleaseAll() {
    std::vector<platform::PlatformEvent> out;
    ReleaseAll(&out);
    return out;
  }

  bool holding() const { return held_now_ > 0; }
  std::uint64_t held_total() const { return held_total_; }

 private:
  static constexpr std::uint32_t kSlots = 512;

  struct Slot {
    bool down = false;
    bool held = false;
    int frames = 0;
    std::uint64_t time_ns = 0;
    std::uint64_t order = 0;
    platform::PlatformEvent release;
  };

  static bool IsModifier(std::uint32_t scancode) { return scancode == 57 || (scancode >= 224 && scancode <= 231); }

  void Release(Slot* slot, std::vector<platform::PlatformEvent>* out) {
    out->push_back(slot->release);
    slot->held = false;
    slot->down = false;
    --held_now_;
  }

  std::vector<platform::PlatformEvent> Drain(std::vector<Slot*>& slots) {
    std::vector<platform::PlatformEvent> out;
    std::sort(slots.begin(), slots.end(), [](const Slot* a, const Slot* b) { return a->order < b->order; });
    for (Slot* slot : slots) Release(slot, &out);
    return out;
  }

  void ReleaseAll(std::vector<platform::PlatformEvent>* out) {
    std::vector<Slot*> held;
    for (Slot& slot : slots_)
      if (slot.held) held.push_back(&slot);
    for (platform::PlatformEvent& event : Drain(held)) out->push_back(std::move(event));
    for (Slot& slot : slots_) slot.down = false;
  }

  std::array<Slot, kSlots> slots_{};
  std::uint64_t next_order_ = 0;
  int held_now_ = 0;
  std::uint64_t held_total_ = 0;
};

}  // namespace window
}  // namespace blox7

#endif
