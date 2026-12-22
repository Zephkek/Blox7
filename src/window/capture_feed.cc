#include "window/capture_feed.h"

#include <dlfcn.h>
#include <time.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace blox7::window {
namespace {

std::int64_t MonotonicUs() {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return static_cast<std::int64_t>(now.tv_sec) * 1000000 + now.tv_nsec / 1000;
}

Blox7EncoderState StateFunction() {
  static std::atomic<Blox7EncoderState> state{nullptr};
  static std::atomic<unsigned> tries{0};
  Blox7EncoderState found = state.load(std::memory_order_acquire);
  if (found == nullptr && (tries.fetch_add(1, std::memory_order_relaxed) & 255) == 0) {
    found = reinterpret_cast<Blox7EncoderState>(dlsym(RTLD_DEFAULT, BLOX7_ENCODER_STATE_SYMBOL));
    if (found != nullptr) state.store(found, std::memory_order_release);
  }
  return found;
}

}  // namespace

void CaptureCopier::Push(const Blox7EncoderSurface* ops, const void* window, const void* data, std::int64_t time_us,
                         int slot) {
  std::unique_lock<std::mutex> lock(mutex_);
  if (!started_ && !Start()) {
    space_.wait(lock, [this] { return count_ == 0 && !busy_; });
    lock.unlock();
    ops->submit_planes(window, data, time_us);
    if (slot >= 0) done_.fetch_or(1u << slot, std::memory_order_release);
    return;
  }
  space_.wait(lock, [this] { return count_ < kQueue; });
  jobs_[(head_ + count_) % kQueue] = {ops, window, data, time_us, slot};
  ++count_;
  lock.unlock();
  wake_.notify_one();
}

void CaptureCopier::Drain() {
  std::unique_lock<std::mutex> lock(mutex_);
  space_.wait(lock, [this] { return count_ == 0 && !busy_; });
}

void CaptureCopier::Quit() {
  std::unique_lock<std::mutex> lock(mutex_);
  if (!started_) return;
  quit_ = true;
  lock.unlock();
  wake_.notify_one();
  pthread_join(thread_, nullptr);
  lock.lock();
  started_ = false;
  quit_ = false;
}

bool CaptureCopier::Start() {
  started_ = pthread_create(&thread_, nullptr, &CaptureCopier::Entry, this) == 0;
  return started_;
}

void* CaptureCopier::Entry(void* copier) {
  static_cast<CaptureCopier*>(copier)->Loop();
  return nullptr;
}

void CaptureCopier::Loop() {
  std::unique_lock<std::mutex> lock(mutex_);
  for (;;) {
    wake_.wait(lock, [this] { return count_ > 0 || quit_; });
    if (count_ == 0) return;
    const Job job = jobs_[head_];
    head_ = (head_ + 1) % kQueue;
    --count_;
    busy_ = true;
    lock.unlock();
    job.ops->submit_planes(job.window, job.data, job.time_us);
    if (job.slot >= 0) done_.fetch_or(1u << job.slot, std::memory_order_release);
    lock.lock();
    busy_ = false;
    space_.notify_all();
  }
}

bool CaptureFeed::Idle() const {
  const Blox7EncoderState state = StateFunction();
  return state == nullptr ||
         (!recording_.load(std::memory_order_relaxed) && state() == seen_.load(std::memory_order_relaxed));
}

void CaptureFeed::Warn(const char* problem) {
  if (warned_) return;
  warned_ = true;
  std::fprintf(stderr, "  [window] cannot record from the %s window: %s\n", renderer_->Name(), problem);
}

void CaptureFeed::LetGo(const void* window) {
  if (const Blox7EncoderSurface* ops = surfaces_(window)) ops->release(window);
}

void CaptureFeed::DropWaiting() {
  if (waiting_.window == nullptr) return;
  LetGo(waiting_.window);
  waiting_ = {};
}

int CaptureFeed::FreeSlot() const {
  for (int i = 0; i < slots_; ++i)
    if (ring_[i].state == SlotState::kFree) return i;
  return -1;
}

bool CaptureFeed::Begin(const Blox7EncoderTarget& target) {
  const char* problem = nullptr;
  const Blox7EncoderSurface* ops = surfaces_(target.window);
  Blox7EncoderPlanes planes{};
  if (ops != nullptr) ops->planes(target.window, &planes);
  const bool interleaved = planes.interleaved != 0;
  if (ops == nullptr) {
    problem = "the encoder has no surface";
  } else if (planes.width < 2 || planes.height < 2 || planes.luma_stride < planes.width ||
             planes.luma_stride % 16 != 0 || planes.chroma_stride % 4 != 0 ||
             (interleaved ? planes.chroma_stride != planes.luma_stride : planes.chroma_stride < planes.width / 2)) {
    problem = "the encoder layout does not fit";
  } else {
    problem = renderer_->Open(planes);
  }
  if (problem != nullptr) {
    Warn(problem);
    return false;
  }
  ops_ = ops;
  window_ = target.window;
  planes_ = planes;
  frame_rate_ = std::clamp(target.frame_rate, 1, 240);
  next_due_us_ = spent_us_ = longest_us_ = 0;
  frames_ = dropped_ = skipped_ = 0;
  pending_count_ = 0;
  std::fprintf(stderr, "  [window] recording %dx%d %s at %d fps from the %s window\n", planes.width, planes.height,
               interleaved ? "nv12" : "i420", frame_rate_, renderer_->Name());
  return true;
}

void CaptureFeed::Start() {
  const CaptureBuild build = renderer_->Build();
  if (build == CaptureBuild::kBuilding) return;
  if (build == CaptureBuild::kFailed) {
    Warn("the converter could not be built");
    DropWaiting();
    return;
  }
  const Blox7EncoderTarget target = waiting_;
  waiting_ = {};
  if (!Begin(target)) LetGo(target.window);
}

void CaptureFeed::Drop(std::int64_t time_us) {
  copier_.Push(ops_, window_, nullptr, time_us, -1);
  ++dropped_;
}

void CaptureFeed::Collect() {
  while (pending_count_ > 0) {
    const int index = pending_[0];
    Slot& slot = ring_[index];
    const void* data = nullptr;
    const CaptureFetch fetched = renderer_->Fetch(index, &data);
    if (fetched == CaptureFetch::kLater) return;
    if (fetched == CaptureFetch::kHere) {
      slot.state = SlotState::kCopying;
      copier_.Push(ops_, window_, data, slot.time_us, index);
    } else {
      slot.state = SlotState::kFree;
      Drop(slot.time_us);
    }
    for (int i = 1; i < pending_count_; ++i) pending_[i - 1] = pending_[i];
    --pending_count_;
  }
}

CaptureShot CaptureFeed::Capture(int width, int height, std::int64_t now_us) {
  const int index = FreeSlot();
  if (index < 0) {
    ++skipped_;
    return CaptureShot::kBusy;
  }
  const double scale =
      std::min(static_cast<double>(planes_.width) / width, static_cast<double>(planes_.height) / height);
  CaptureArea area{};
  area.width = std::clamp(static_cast<int>(std::lround(width * scale)), 2, planes_.width) & ~1;
  area.height = std::clamp(static_cast<int>(std::lround(height * scale)), 2, planes_.height) & ~1;
  area.left = ((planes_.width - area.width) / 2) & ~1;
  area.top = ((planes_.height - area.height) / 2) & ~1;
  const char* problem = nullptr;
  const CaptureShot shot = renderer_->Take(index, width, height, area, &problem);
  if (problem != nullptr) Warn(problem);
  if (shot == CaptureShot::kBusy) ++skipped_;
  if (shot == CaptureShot::kFailed && !warned_) {
    warned_ = true;
    std::fprintf(stderr, "  [window] a %dx%d frame could not be recorded\n", width, height);
  }
  if (shot != CaptureShot::kQueued) return shot;
  ring_[index] = {now_us, SlotState::kPending};
  pending_[pending_count_++] = index;
  ops_->queue(window_, now_us);
  ++frames_;
  return shot;
}

void CaptureFeed::Finish(bool alive) {
  if (window_ == nullptr) return;
  if (alive) Collect();
  for (int i = 0; i < pending_count_; ++i) Drop(ring_[pending_[i]].time_us);
  pending_count_ = 0;
  copier_.Drain();
  copier_.TakeDone();
  for (int i = 0; i < slots_ && alive; ++i)
    if (ring_[i].state == SlotState::kCopying) renderer_->Done(i);
  ring_ = {};
  std::fprintf(stderr,
               "  [window] recording from the %s window ended: %llu frames, %llu dropped, %llu skipped, %.2f ms each, "
               "%.2f ms at most\n",
               renderer_->Name(), static_cast<unsigned long long>(frames_), static_cast<unsigned long long>(dropped_),
               static_cast<unsigned long long>(skipped_),
               frames_ != 0 ? static_cast<double>(spent_us_) / static_cast<double>(frames_) / 1000.0 : 0.0,
               static_cast<double>(longest_us_) / 1000.0);
  ops_->release(window_);
  ops_ = nullptr;
  window_ = nullptr;
  renderer_->Close(alive);
}

void CaptureFeed::Step() {
  if (!resolved_) {
    target_ = reinterpret_cast<Blox7EncoderTargetAcquire>(dlsym(RTLD_DEFAULT, BLOX7_ENCODER_TARGET_SYMBOL));
    surfaces_ = reinterpret_cast<Blox7EncoderSurfaceLookup>(dlsym(RTLD_DEFAULT, BLOX7_ENCODER_SURFACE_SYMBOL));
    resolved_ = true;
  }
  if (target_ == nullptr || surfaces_ == nullptr) return;
  const std::uint64_t state = StateFunction()();
  if (state != seen_.load(std::memory_order_relaxed)) {
    seen_.store(state, std::memory_order_relaxed);
    Finish(true);
    DropWaiting();
    Blox7EncoderTarget target{};
    if ((state & 1) != 0 && target_(&target) != 0) {
      warned_ = false;
      waiting_ = target;
    }
  }
  if (waiting_.window != nullptr) Start();
  recording_.store(Busy(), std::memory_order_relaxed);
  if (window_ == nullptr) return;
  const std::int64_t now_us = MonotonicUs();
  const std::int64_t interval_us = 1000000 / frame_rate_;
  if (next_due_us_ != 0 && now_us < next_due_us_ - interval_us / 8) return;
  const unsigned copied = copier_.TakeDone();
  for (int i = 0; i < slots_; ++i) {
    if ((copied & (1u << i)) == 0 || ring_[i].state != SlotState::kCopying) continue;
    renderer_->Done(i);
    ring_[i].state = SlotState::kFree;
  }
  Collect();
  int width = 0, height = 0;
  if (!renderer_->Size(&width, &height) || width <= 0 || height <= 0) return;
  const CaptureShot shot = Capture(width, height, now_us);
  if (shot == CaptureShot::kQueued) {
    next_due_us_ = std::max((next_due_us_ != 0 ? next_due_us_ : now_us) + interval_us, now_us + interval_us / 2);
    const std::int64_t spent_us = MonotonicUs() - now_us;
    spent_us_ += spent_us;
    longest_us_ = std::max(longest_us_, spent_us);
  } else if (shot == CaptureShot::kFailed) {
    next_due_us_ = now_us + interval_us;
  } else if (shot == CaptureShot::kBroken) {
    Finish(true);
    recording_.store(false, std::memory_order_relaxed);
  }
}

void CaptureFeed::Lose() {
  Finish(false);
  DropWaiting();
  recording_.store(false, std::memory_order_relaxed);
  seen_.store(~std::uint64_t{0}, std::memory_order_relaxed);
}

void CaptureFeed::Stop() {
  Lose();
  copier_.Quit();
}

}  // namespace blox7::window
