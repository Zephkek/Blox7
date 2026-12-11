#ifndef BLOX7_WINDOW_PRESENT_OBSERVER_H_
#define BLOX7_WINDOW_PRESENT_OBSERVER_H_

#include <cstdint>
#include <mutex>
#include <utility>

namespace blox7 {
namespace window {

using PresentObserver = void (*)(void* context, uint64_t frame_serial);

class PresentObserverRegistry final {
 public:
  PresentObserverRegistry() = default;
  PresentObserverRegistry(const PresentObserverRegistry&) = delete;
  PresentObserverRegistry& operator=(const PresentObserverRegistry&) = delete;

  bool Register(PresentObserver observer, void* context) {
    if (observer == nullptr || context == nullptr) {
      return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (!open_ || observer_ != nullptr) {
      return false;
    }
    observer_ = observer;
    context_ = context;
    return true;
  }

  void Clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    observer_ = nullptr;
    context_ = nullptr;
  }

  void Reset(bool open) {
    std::lock_guard<std::mutex> lock(mutex_);
    open_ = open;
    observer_ = nullptr;
    context_ = nullptr;
  }

  void Notify(uint64_t frame_serial) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (observer_ != nullptr) {
      observer_(context_, frame_serial);
    }
  }

 private:
  std::mutex mutex_;
  PresentObserver observer_ = nullptr;
  void* context_ = nullptr;
  bool open_ = false;
};

class PresentLifecycleGate final {
 public:
  class PresentScope final {
   public:
    PresentScope(PresentScope&&) noexcept = default;
    PresentScope& operator=(PresentScope&&) noexcept = delete;

    PresentScope(const PresentScope&) = delete;
    PresentScope& operator=(const PresentScope&) = delete;

    explicit operator bool() const {
      return lifecycle_lock_.owns_lock() && observers_ != nullptr;
    }

    void NotifyObserver(uint64_t frame_serial) {
      if (*this) {
        observers_->Notify(frame_serial);
      }
    }

   private:
    friend class PresentLifecycleGate;

    PresentScope() = default;
    PresentScope(std::unique_lock<std::mutex> lifecycle_lock,
                 PresentObserverRegistry* observers)
        : lifecycle_lock_(std::move(lifecycle_lock)), observers_(observers) {}

    std::unique_lock<std::mutex> lifecycle_lock_;
    PresentObserverRegistry* observers_ = nullptr;
  };

  PresentLifecycleGate() = default;
  PresentLifecycleGate(const PresentLifecycleGate&) = delete;
  PresentLifecycleGate& operator=(const PresentLifecycleGate&) = delete;

  bool Activate() {
    std::lock_guard<std::mutex> lock(lifecycle_mutex_);
    if (active_) {
      return false;
    }
    observers_.Reset(true);
    active_ = true;
    return true;
  }

  void Deactivate() {
    std::lock_guard<std::mutex> lock(lifecycle_mutex_);
    active_ = false;
    observers_.Reset(false);
  }

  bool Register(PresentObserver observer, void* context) {
    return observers_.Register(observer, context);
  }

  void Clear() { observers_.Clear(); }

  PresentScope EnterPresent() {
    std::unique_lock<std::mutex> lock(lifecycle_mutex_);
    if (!active_) {
      lock.unlock();
      return PresentScope();
    }
    return PresentScope(std::move(lock), &observers_);
  }

 private:
  std::mutex lifecycle_mutex_;
  PresentObserverRegistry observers_;
  bool active_ = false;
};

}  // namespace window
}  // namespace blox7

#endif  // BLOX7_WINDOW_PRESENT_OBSERVER_H_
