#include "window/direct3d9_capture_feed.h"

#include <algorithm>

#include "window/capture_feed.h"

namespace blox7::window {
namespace {

static_assert(static_cast<int>(CaptureBuild::kBuilding) == BLOX7_D3D9_CAPTURE_BUILDING &&
              static_cast<int>(CaptureBuild::kReady) == BLOX7_D3D9_CAPTURE_READY &&
              static_cast<int>(CaptureBuild::kFailed) == BLOX7_D3D9_CAPTURE_FAILED);
static_assert(static_cast<int>(CaptureShot::kQueued) == BLOX7_D3D9_SHOT_QUEUED &&
              static_cast<int>(CaptureShot::kBusy) == BLOX7_D3D9_SHOT_BUSY &&
              static_cast<int>(CaptureShot::kFailed) == BLOX7_D3D9_SHOT_FAILED &&
              static_cast<int>(CaptureShot::kBroken) == BLOX7_D3D9_SHOT_BROKEN);
static_assert(static_cast<int>(CaptureFetch::kLater) == BLOX7_D3D9_PICTURE_LATER &&
              static_cast<int>(CaptureFetch::kHere) == BLOX7_D3D9_PICTURE_HERE &&
              static_cast<int>(CaptureFetch::kLost) == BLOX7_D3D9_PICTURE_LOST);

class TableRenderer final : public CaptureRenderer {
 public:
  TableRenderer(const Blox7D3D9Recorder* recorder, void* self) : recorder_(*recorder), self_(self) {}

  const char* Name() const override { return recorder_.name(self_); }

  CaptureBuild Build() override { return static_cast<CaptureBuild>(recorder_.build(self_)); }

  const char* Open(const Blox7EncoderPlanes& planes) override { return recorder_.open(self_, &planes); }

  bool Size(int* width, int* height) override { return recorder_.size(self_, width, height); }

  CaptureShot Take(int slot, int width, int height, const CaptureArea& area, const char** problem) override {
    const Blox7D3D9Area part{area.left, area.top, area.width, area.height};
    return static_cast<CaptureShot>(recorder_.take(self_, slot, width, height, &part, problem));
  }

  CaptureFetch Fetch(int slot, const void** data) override {
    return static_cast<CaptureFetch>(recorder_.fetch(self_, slot, data));
  }

  void Done(int slot) override { recorder_.done(self_, slot); }

  void Close(bool alive) override { recorder_.close(self_, alive); }

 private:
  const Blox7D3D9Recorder recorder_;
  void* const self_;
};

struct Capture {
  Capture(const Blox7D3D9Recorder* recorder, void* self, int slots) : renderer(recorder, self), feed(&renderer, slots) {}

  TableRenderer renderer;
  CaptureFeed feed;
};

CaptureFeed& FeedOf(void* feed) { return static_cast<Capture*>(feed)->feed; }

}  // namespace

void* OpenDirect3D9Capture(const Blox7D3D9Recorder* recorder, void* self, std::int32_t slots) {
  return new Capture(recorder, self, std::min<int>(slots, kMostCaptureSlots));
}

bool Direct3D9CaptureIdle(void* feed) { return FeedOf(feed).Idle(); }

void StepDirect3D9Capture(void* feed) { FeedOf(feed).Step(); }

void StopDirect3D9Capture(void* feed) { FeedOf(feed).Stop(); }

}  // namespace blox7::window
