#ifndef BLOX7_WINDOW_PRESENT_PROGRESS_GATE_H_
#define BLOX7_WINDOW_PRESENT_PROGRESS_GATE_H_

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace blox7 {
namespace window {

enum class PresentStallStage {
  kBeforeHostPresent,
  kInsideVulkanCall,
  kInsideHostPresent,
};

enum class PresentProgressEvent { kNone, kStalled, kResumed };

struct PresentStallReport {
  PresentStallStage stage = PresentStallStage::kBeforeHostPresent;
  uint64_t stalled_ns = 0;
  uint64_t frame_count = 0;
  uint64_t render_thread_id = 0;
  const char* call_name = nullptr;
  uint64_t call_ns = 0;
  const char* last_call_name = nullptr;
  int32_t last_call_result = 0;
  uint64_t last_call_ago_ns = 0;
  const char* other_call_name = nullptr;
  uint64_t other_thread_id = 0;
  uint64_t other_call_ns = 0;
};

class PresentProgressGate final {
 public:
  static constexpr uint64_t kStallThresholdNs = 5000000000ULL;

  PresentProgressGate() = default;
  PresentProgressGate(const PresentProgressGate&) = delete;
  PresentProgressGate& operator=(const PresentProgressGate&) = delete;

  bool Activate() {
    if (active_.load(std::memory_order_acquire)) {
      return false;
    }
    seen_frames_ = frames_.load(std::memory_order_acquire);
    last_progress_ns_ = 0;
    seen_host_ = host_presents_.load(std::memory_order_acquire);
    host_since_ns_ = 0;
    for (std::size_t i = 0; i < kSlotCount; ++i) {
      seen_state_[i] = slots_[i].state.load(std::memory_order_acquire);
      seen_since_ns_[i] = 0;
    }
    stalled_ = false;
    active_.store(true, std::memory_order_release);
    return true;
  }

  void Deactivate() { active_.store(false, std::memory_order_release); }

  void NotifyFramePresented(uint64_t thread_id) {
    render_thread_id_.store(thread_id, std::memory_order_relaxed);
    frames_.fetch_add(1, std::memory_order_release);
  }

  void NotifyHostPresentBegin() {
    host_presents_.fetch_add(1, std::memory_order_relaxed);
    host_in_flight_.fetch_add(1, std::memory_order_release);
  }

  void NotifyHostPresentEnd() {
    host_in_flight_.fetch_sub(1, std::memory_order_release);
  }

  uint64_t NotifyCallBegin(const char* call_name, uint64_t thread_id) {
    CallSlot* slot = ThreadSlot(thread_id);
    if (slot == nullptr || call_name == nullptr) {
      return 0;
    }
    slot->name.store(call_name, std::memory_order_relaxed);
    slot->state.store(slot->state.load(std::memory_order_relaxed) + 1,
                      std::memory_order_release);
    return static_cast<uint64_t>(slot - slots_.data()) + 1;
  }

  void NotifyCallEnd(uint64_t token, int32_t result) {
    if (token == 0 || token > kSlotCount) {
      return;
    }
    CallSlot& slot = slots_[token - 1];
    slot.result.store(result, std::memory_order_relaxed);
    slot.state.store(slot.state.load(std::memory_order_relaxed) + 1,
                     std::memory_order_release);
  }

  uint64_t QuietNs(uint64_t now_ns) const {
    return active_.load(std::memory_order_acquire) && last_progress_ns_ != 0 &&
                   now_ns > last_progress_ns_
               ? now_ns - last_progress_ns_
               : 0;
  }

  PresentProgressEvent Poll(uint64_t now_ns, bool window_can_present,
                            PresentStallReport* report) {
    if (report == nullptr || !active_.load(std::memory_order_acquire)) {
      return PresentProgressEvent::kNone;
    }
    const uint64_t frames = frames_.load(std::memory_order_acquire);
    const uint64_t host = host_presents_.load(std::memory_order_acquire);
    const bool host_busy = host_in_flight_.load(std::memory_order_acquire) > 0;
    if (host != seen_host_ || !host_busy) {
      seen_host_ = host;
      host_since_ns_ = now_ns;
    }
    for (std::size_t i = 0; i < kSlotCount; ++i) {
      const uint64_t state = slots_[i].state.load(std::memory_order_acquire);
      if (state != seen_state_[i] || seen_since_ns_[i] == 0) {
        seen_state_[i] = state;
        seen_since_ns_[i] = now_ns;
      }
    }
    if (frames != seen_frames_ || last_progress_ns_ == 0 ||
        !window_can_present) {
      const bool resumed = stalled_ && frames != seen_frames_;
      const uint64_t stalled_ns =
          last_progress_ns_ != 0 ? now_ns - last_progress_ns_ : 0;
      seen_frames_ = frames;
      last_progress_ns_ = now_ns;
      stalled_ = false;
      if (resumed) {
        *report = PresentStallReport{};
        report->stalled_ns = stalled_ns;
        report->frame_count = frames;
        return PresentProgressEvent::kResumed;
      }
      return PresentProgressEvent::kNone;
    }
    if (stalled_ || frames == 0 || now_ns - last_progress_ns_ < kStallThresholdNs) {
      return PresentProgressEvent::kNone;
    }
    stalled_ = true;
    *report = PresentStallReport{};
    report->stalled_ns = now_ns - last_progress_ns_;
    report->frame_count = frames;
    const uint64_t render = render_thread_id_.load(std::memory_order_relaxed);
    report->render_thread_id = render;
    if (host_busy) {
      report->stage = PresentStallStage::kInsideHostPresent;
      report->call_ns = now_ns - host_since_ns_;
    }
    for (std::size_t i = 0; i < kSlotCount; ++i) {
      const CallSlot& slot = slots_[i];
      const uint64_t owner = slot.owner.load(std::memory_order_acquire);
      if (owner == 0) {
        continue;
      }
      const bool inside = (seen_state_[i] & 1U) != 0;
      const uint64_t for_ns = now_ns - seen_since_ns_[i];
      const char* name = slot.name.load(std::memory_order_relaxed);
      if (owner == render) {
        if (inside && report->stage == PresentStallStage::kBeforeHostPresent) {
          report->stage = PresentStallStage::kInsideVulkanCall;
          report->call_name = name;
          report->call_ns = for_ns;
        } else if (!inside) {
          report->last_call_name = name;
          report->last_call_result = slot.result.load(std::memory_order_relaxed);
          report->last_call_ago_ns = for_ns;
        }
      } else if (inside && for_ns >= kStallThresholdNs &&
                 for_ns > report->other_call_ns) {
        report->other_call_name = name;
        report->other_thread_id = owner;
        report->other_call_ns = for_ns;
      }
    }
    return PresentProgressEvent::kStalled;
  }

 private:
  static constexpr std::size_t kSlotCount = 32;

  struct alignas(64) CallSlot {
    std::atomic<uint64_t> owner{0};
    std::atomic<uint64_t> state{0};
    std::atomic<const char*> name{nullptr};
    std::atomic<int32_t> result{0};
  };

  struct Lease {
    const PresentProgressGate* gate = nullptr;
    CallSlot* slot = nullptr;

    ~Lease() {
      if (slot != nullptr) {
        slot->owner.store(0, std::memory_order_release);
      }
    }
  };

  CallSlot* ThreadSlot(uint64_t thread_id) {
    static thread_local Lease lease;
    if (lease.gate == this) {
      return lease.slot;
    }
    if (lease.slot != nullptr) {
      lease.slot->owner.store(0, std::memory_order_release);
    }
    lease.gate = this;
    lease.slot = nullptr;
    for (CallSlot& slot : slots_) {
      uint64_t expected = 0;
      if (thread_id != 0 &&
          slot.owner.compare_exchange_strong(expected, thread_id,
                                             std::memory_order_acq_rel)) {
        lease.slot = &slot;
        break;
      }
    }
    return lease.slot;
  }

  std::atomic<bool> active_{false};
  std::atomic<uint64_t> frames_{0};
  std::atomic<uint64_t> render_thread_id_{0};
  std::atomic<uint64_t> host_presents_{0};
  std::atomic<int32_t> host_in_flight_{0};
  std::array<CallSlot, kSlotCount> slots_{};
  uint64_t seen_frames_ = 0;
  uint64_t last_progress_ns_ = 0;
  uint64_t seen_host_ = 0;
  uint64_t host_since_ns_ = 0;
  std::array<uint64_t, kSlotCount> seen_state_{};
  std::array<uint64_t, kSlotCount> seen_since_ns_{};
  bool stalled_ = false;
};

}  // namespace window
}  // namespace blox7

#endif  // BLOX7_WINDOW_PRESENT_PROGRESS_GATE_H_
