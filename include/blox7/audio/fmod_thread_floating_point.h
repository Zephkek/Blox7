#ifndef BLOX7_AUDIO_FMOD_THREAD_FLOATING_POINT_H_
#define BLOX7_AUDIO_FMOD_THREAD_FLOATING_POINT_H_

#include <string_view>

#include <xmmintrin.h>

namespace blox7::audio {

class FmodThreadFloatingPointMode final {
 public:
  FmodThreadFloatingPointMode() = default;
  ~FmodThreadFloatingPointMode() { Restore(); }
  FmodThreadFloatingPointMode(const FmodThreadFloatingPointMode&) = delete;
  FmodThreadFloatingPointMode& operator=(const FmodThreadFloatingPointMode&) =
      delete;

  bool Enable(const char* thread_name) noexcept {
    if (active_ || thread_name == nullptr) return false;
    const std::string_view name(thread_name);
    if (name != "FMOD mixer thread" && name != "FMOD feeder thread" &&
        name != "FMOD Convolution thread" && name != "FMOD Worker Thread") {
      return false;
    }
    const unsigned int control = _mm_getcsr();
    original_mode_ = control & kModeMask;
    _mm_setcsr(control | kModeMask);
    active_ = true;
    return true;
  }

  void Restore() noexcept {
    if (active_) {
      _mm_setcsr((_mm_getcsr() & ~kModeMask) | original_mode_);
      active_ = false;
    }
  }

 private:
  static constexpr unsigned int kModeMask = (1U << 15) | (1U << 6);
  unsigned int original_mode_ = 0;
  bool active_ = false;
};

}  // namespace blox7::audio

#endif  // BLOX7_AUDIO_FMOD_THREAD_FLOATING_POINT_H_
