#ifndef BLOX7_WINDOW_SWAP_PACING_WATCH_H_
#define BLOX7_WINDOW_SWAP_PACING_WATCH_H_

#include <cstdint>

namespace blox7 {
namespace window {

enum class SwapPacing { kDriver, kCompositor };

class SwapPacingWatch final {
 public:
  enum class Verdict { kKeep, kToCompositor, kToDriver };

  static constexpr uint32_t kWindowFrames = 64;
  static constexpr uint32_t kMissedFramesLimit = 4;
  static constexpr uint32_t kSteadyWindows = 4;
  static constexpr uint32_t kMaxBackoff = 6;

  Verdict Observe(SwapPacing pacing, uint64_t period_ns, uint64_t now_ns) {
    if (!started_ || pacing != pacing_ || period_ns != period_ns_) {
      const bool own = started_ && pacing != pacing_ && pacing == asked_ &&
                       period_ns == period_ns_;
      if (!own) {
        backoff_ = 0;
      }
      steady_ = 0;
      started_ = true;
      pacing_ = pacing;
      asked_ = pacing;
      period_ns_ = period_ns;
      last_ns_ = now_ns;
      StartWindow(now_ns);
      return Verdict::kKeep;
    }
    asked_ = pacing_;
    const uint64_t gap_ns = now_ns - last_ns_;
    last_ns_ = now_ns;
    if (period_ns_ == 0) {
      return Verdict::kKeep;
    }
    ++frames_;
    if (pacing_ == SwapPacing::kDriver) {
      if (frames_ < (kWindowFrames << backoff_)) {
        return Verdict::kKeep;
      }
      const uint64_t mean_ns = (now_ns - first_ns_) / frames_;
      StartWindow(now_ns);
      if (mean_ns * 100 > period_ns_ * 102) {
        return Verdict::kKeep;
      }
      mean_ns_ = mean_ns;
      asked_ = SwapPacing::kCompositor;
      return Verdict::kToCompositor;
    }
    if (gap_ns * 2 > period_ns_ * 3) {
      ++missed_;
    }
    if (missed_ >= kMissedFramesLimit) {
      missed_seen_ = missed_;
      frames_seen_ = frames_;
      if (steady_ < kSteadyWindows && backoff_ < kMaxBackoff) {
        ++backoff_;
      }
      StartWindow(now_ns);
      asked_ = SwapPacing::kDriver;
      return Verdict::kToDriver;
    }
    if (frames_ >= kWindowFrames) {
      if (steady_ < kSteadyWindows && ++steady_ == kSteadyWindows) {
        backoff_ = 0;
      }
      StartWindow(now_ns);
    }
    return Verdict::kKeep;
  }

  uint64_t period_ns() const { return period_ns_; }
  uint64_t mean_interval_ns() const { return mean_ns_; }
  uint32_t missed_frames() const { return missed_seen_; }
  uint32_t watched_frames() const { return frames_seen_; }
  uint32_t backoff() const { return backoff_; }

 private:
  void StartWindow(uint64_t now_ns) {
    first_ns_ = now_ns;
    frames_ = 0;
    missed_ = 0;
  }

  bool started_ = false;
  SwapPacing pacing_ = SwapPacing::kDriver;
  SwapPacing asked_ = SwapPacing::kDriver;
  uint64_t period_ns_ = 0;
  uint64_t first_ns_ = 0;
  uint64_t last_ns_ = 0;
  uint64_t mean_ns_ = 0;
  uint32_t frames_ = 0;
  uint32_t missed_ = 0;
  uint32_t missed_seen_ = 0;
  uint32_t frames_seen_ = 0;
  uint32_t steady_ = 0;
  uint32_t backoff_ = 0;
};

}  // namespace window
}  // namespace blox7

#endif  // BLOX7_WINDOW_SWAP_PACING_WATCH_H_
