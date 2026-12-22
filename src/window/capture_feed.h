#ifndef BLOX7_WINDOW_CAPTURE_FEED_H_
#define BLOX7_WINDOW_CAPTURE_FEED_H_

#include <pthread.h>

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>

#include "blox7/media/encoder_surface.h"

namespace blox7::window {

constexpr int kMostCaptureSlots = 6;

enum class CaptureBuild { kBuilding, kReady, kFailed };

enum class CaptureShot { kQueued, kBusy, kFailed, kBroken };

enum class CaptureFetch { kLater, kHere, kLost };

struct CaptureArea {
  int left;
  int top;
  int width;
  int height;
};

class CaptureRenderer {
 public:
  virtual const char* Name() const = 0;
  virtual CaptureBuild Build() = 0;
  virtual const char* Open(const Blox7EncoderPlanes& planes) = 0;
  virtual bool Size(int* width, int* height) = 0;
  virtual CaptureShot Take(int slot, int width, int height, const CaptureArea& area, const char** problem) = 0;
  virtual CaptureFetch Fetch(int slot, const void** data) = 0;
  virtual void Done(int slot) = 0;
  virtual void Close(bool alive) = 0;

 protected:
  ~CaptureRenderer() = default;
};

class CaptureCopier {
 public:
  void Push(const Blox7EncoderSurface* ops, const void* window, const void* data, std::int64_t time_us, int slot);
  unsigned TakeDone() { return done_.exchange(0, std::memory_order_acquire); }
  void Drain();
  void Quit();

 private:
  static constexpr int kQueue = 16;

  struct Job {
    const Blox7EncoderSurface* ops;
    const void* window;
    const void* data;
    std::int64_t time_us;
    int slot;
  };

  bool Start();
  static void* Entry(void* copier);
  void Loop();

  std::mutex mutex_;
  std::condition_variable wake_;
  std::condition_variable space_;
  std::array<Job, kQueue> jobs_{};
  int head_ = 0;
  int count_ = 0;
  bool busy_ = false;
  bool quit_ = false;
  std::atomic<unsigned> done_{0};
  pthread_t thread_{};
  bool started_ = false;
};

class CaptureFeed {
 public:
  CaptureFeed(CaptureRenderer* renderer, int slots) : renderer_(renderer), slots_(slots) {}
  CaptureFeed(const CaptureFeed&) = delete;
  CaptureFeed& operator=(const CaptureFeed&) = delete;

  bool Idle() const;
  bool Busy() const { return window_ != nullptr || waiting_.window != nullptr; }
  void Step();
  void Lose();
  void Stop();

 private:
  enum class SlotState { kFree, kPending, kCopying };

  struct Slot {
    std::int64_t time_us = 0;
    SlotState state = SlotState::kFree;
  };

  void Warn(const char* problem);
  void LetGo(const void* window);
  void DropWaiting();
  void Start();
  bool Begin(const Blox7EncoderTarget& target);
  void Drop(std::int64_t time_us);
  void Collect();
  CaptureShot Capture(int width, int height, std::int64_t now_us);
  void Finish(bool alive);
  int FreeSlot() const;

  CaptureRenderer* const renderer_;
  const int slots_;
  std::atomic<std::uint64_t> seen_{0};
  std::atomic<bool> recording_{false};
  bool resolved_ = false;
  Blox7EncoderTargetAcquire target_ = nullptr;
  Blox7EncoderSurfaceLookup surfaces_ = nullptr;
  CaptureCopier copier_;
  Blox7EncoderTarget waiting_{};
  const Blox7EncoderSurface* ops_ = nullptr;
  const void* window_ = nullptr;
  Blox7EncoderPlanes planes_{};
  std::array<Slot, kMostCaptureSlots> ring_{};
  std::array<int, kMostCaptureSlots> pending_{};
  int pending_count_ = 0;
  int frame_rate_ = 30;
  std::int64_t next_due_us_ = 0;
  std::int64_t spent_us_ = 0;
  std::int64_t longest_us_ = 0;
  std::uint64_t frames_ = 0;
  std::uint64_t dropped_ = 0;
  std::uint64_t skipped_ = 0;
  bool warned_ = false;
};

}  // namespace blox7::window

#endif
