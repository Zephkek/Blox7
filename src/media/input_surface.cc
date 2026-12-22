#include "media/input_surface.h"

#include <dlfcn.h>

#include <cstdio>
#include <cstring>
#include <new>
#include <unordered_map>
#include <utility>

#include "blox7/graphics/text_overlay_frame.h"
#include "blox7/media/encoder_surface.h"
#include "media/picture_overlay.h"

extern "C" {
#include <libavutil/pixfmt.h>
#include <libswscale/swscale.h>
}

namespace blox7::media {
namespace {

struct Entry {
  std::shared_ptr<InputSurface> surface;
  int refs = 0;
};

std::mutex& RegistryMutex() {
  static std::mutex mutex;
  return mutex;
}

std::unordered_map<const void*, Entry>& Registry() {
  static std::unordered_map<const void*, Entry> registry;
  return registry;
}

std::shared_ptr<InputSurface> Find(const void* window) {
  std::lock_guard<std::mutex> lock(RegistryMutex());
  const auto found = Registry().find(window);
  return found != Registry().end() ? found->second.surface : nullptr;
}

void SurfaceSize(const void* window, std::int32_t* width,
                 std::int32_t* height) {
  const std::shared_ptr<InputSurface> surface = Find(window);
  if (width != nullptr) {
    *width = surface != nullptr ? surface->width() : 0;
  }
  if (height != nullptr) {
    *height = surface != nullptr ? surface->height() : 0;
  }
}

void SurfaceAcquire(const void* window) {
  std::lock_guard<std::mutex> lock(RegistryMutex());
  const auto found = Registry().find(window);
  if (found != Registry().end()) {
    ++found->second.refs;
  }
}

void SurfaceRelease(const void* window) { InputSurface::Release(window); }

void SurfaceQueue(const void* window, std::int64_t time_us) {
  if (const std::shared_ptr<InputSurface> surface = Find(window)) {
    surface->Queue(time_us);
  }
}

void SurfaceSubmit(const void* window, const void* pixels, std::int32_t stride,
                   std::int32_t format, std::int64_t time_us) {
  if (const std::shared_ptr<InputSurface> surface = Find(window)) {
    surface->Submit(pixels, stride, format, time_us);
  }
}

void SurfacePlanes(const void* window, Blox7EncoderPlanes* planes) {
  if (planes == nullptr) {
    return;
  }
  *planes = Blox7EncoderPlanes{};
  if (const std::shared_ptr<InputSurface> surface = Find(window)) {
    const PictureLayout& layout = surface->layout();
    planes->width = layout.width;
    planes->height = layout.height;
    planes->luma_stride = layout.luma_stride;
    planes->chroma_stride = layout.chroma_stride;
    planes->interleaved = layout.interleaved ? 1 : 0;
  }
}

void SurfaceSubmitPlanes(const void* window, const void* data,
                         std::int64_t time_us) {
  if (const std::shared_ptr<InputSurface> surface = Find(window)) {
    surface->SubmitPlanes(data, time_us);
  }
}

struct ActiveTarget {
  std::mutex mutex;
  const void* window = nullptr;
  std::uint64_t generation = 0;
  std::atomic<std::uint64_t> state{0};

  void Publish() {
    ++generation;
    state.store((generation << 1) | (window != nullptr ? 1 : 0),
                std::memory_order_release);
  }
};

ActiveTarget& Active() {
  static ActiveTarget active;
  return active;
}

void ForgetActive(const void* window) {
  std::lock_guard<std::mutex> lock(Active().mutex);
  if (Active().window == window) {
    Active().window = nullptr;
    Active().Publish();
  }
}

const Blox7EncoderSurface kOps = {SurfaceSize,   SurfaceAcquire,
                                  SurfaceRelease, SurfaceQueue,
                                  SurfaceSubmit, SurfacePlanes,
                                  SurfaceSubmitPlanes};

struct FocusedText {
  bool (*may_present)() = nullptr;
  bool (*query)(Blox7TextOverlayFrameInfo*) = nullptr;
  bool (*copy)(std::uint64_t, void*, std::size_t) = nullptr;
};

const FocusedText& FocusedTextSource() {
  static const FocusedText source = [] {
    FocusedText found;
    found.may_present = reinterpret_cast<bool (*)()>(
        dlsym(RTLD_DEFAULT, "blox7_text_overlay_may_present"));
    found.query = reinterpret_cast<bool (*)(Blox7TextOverlayFrameInfo*)>(
        dlsym(RTLD_DEFAULT, "blox7_text_overlay_query"));
    found.copy = reinterpret_cast<bool (*)(std::uint64_t, void*, std::size_t)>(
        dlsym(RTLD_DEFAULT, "blox7_text_overlay_copy"));
    return found;
  }();
  return source;
}

void Wipe(std::vector<std::uint8_t>* bytes) {
  volatile std::uint8_t* at = bytes->data();
  for (std::size_t i = 0; i < bytes->size(); ++i) {
    at[i] = 0;
  }
}

}  // namespace

InputSurface::InputSurface(std::int32_t width, std::int32_t height,
                           const PictureLayout& layout)
    : width_(width), height_(height), layout_(layout) {}

InputSurface::~InputSurface() {
  ForgetActive(this);
  sws_freeContext(scaler_);
}

std::shared_ptr<InputSurface> InputSurface::Create(
    std::int32_t width, std::int32_t height, const PictureLayout& layout) {
  InputSurface* created =
      new (std::nothrow) InputSurface(width, height, layout);
  if (created == nullptr) {
    return nullptr;
  }
  std::shared_ptr<InputSurface> surface(created);
  std::lock_guard<std::mutex> lock(RegistryMutex());
  Registry()[created] = Entry{surface, 2};
  return surface;
}

void InputSurface::Release(const void* window) {
  std::shared_ptr<InputSurface> last;
  {
    std::lock_guard<std::mutex> lock(RegistryMutex());
    const auto found = Registry().find(window);
    if (found == Registry().end() || --found->second.refs > 0) {
      return;
    }
    last = std::move(found->second.surface);
    Registry().erase(found);
  }
}

void InputSurface::Attach(FrameSink* sink) {
  {
    std::lock_guard<std::mutex> lock(sink_mutex_);
    sink_ = sink;
  }
  std::lock_guard<std::mutex> lock(Active().mutex);
  Active().window = this;
  Active().Publish();
}

void InputSurface::Detach(FrameSink* sink) {
  bool detached = false;
  {
    std::lock_guard<std::mutex> lock(sink_mutex_);
    if (sink_ == sink) {
      sink_ = nullptr;
      detached = true;
    }
  }
  if (detached) {
    ForgetActive(this);
  }
}

void InputSurface::Queue(std::int64_t time_us) {
  std::lock_guard<std::mutex> lock(sink_mutex_);
  if (sink_ != nullptr) {
    sink_->QueueFrame(time_us);
  }
}

std::vector<std::uint8_t> InputSurface::TakeFrame(std::int64_t time_us) {
  std::lock_guard<std::mutex> lock(sink_mutex_);
  if (sink_ == nullptr) {
    return {};
  }
  std::vector<std::uint8_t> frame = sink_->TakeFrameBuffer(layout_.Size());
  if (frame.size() < layout_.Size()) {
    sink_->DropFrame(time_us);
    return {};
  }
  return frame;
}

void InputSurface::PutFocusedText(std::uint8_t* picture) {
  const FocusedText& source = FocusedTextSource();
  Blox7TextOverlayFrameInfo frame{};
  if (source.may_present == nullptr || source.query == nullptr ||
      source.copy == nullptr || !source.may_present() || !source.query(&frame) ||
      frame.visible == 0 || frame.coordinate_width == 0 ||
      frame.coordinate_height == 0 || frame.width == 0 || frame.height == 0 ||
      frame.pixel_width == 0 || frame.pixel_height == 0 ||
      frame.rgba_bytes != std::uint64_t{frame.pixel_width} * frame.pixel_height * 4) {
    return;
  }
  std::lock_guard<std::mutex> lock(text_mutex_);
  text_.resize(static_cast<std::size_t>(frame.rgba_bytes));
  if (source.copy(frame.revision, text_.data(), text_.size())) {
    const double across = static_cast<double>(width_) / frame.coordinate_width;
    const double down = static_cast<double>(height_) / frame.coordinate_height;
    BlendOverPicture({text_.data(), static_cast<std::int32_t>(frame.pixel_width),
                      static_cast<std::int32_t>(frame.pixel_height)},
                     {frame.x * across, frame.y * down, frame.width * across,
                      frame.height * down},
                     layout_, picture);
  }
  Wipe(&text_);
}

void InputSurface::DeliverFrame(std::vector<std::uint8_t> frame,
                                std::int64_t time_us) {
  std::lock_guard<std::mutex> lock(sink_mutex_);
  if (sink_ != nullptr) {
    sink_->PushFrame(std::move(frame), time_us);
  }
}

void InputSurface::DropFrame(std::int64_t time_us) {
  std::lock_guard<std::mutex> lock(sink_mutex_);
  if (sink_ != nullptr) {
    sink_->DropFrame(time_us);
  }
}

void InputSurface::SubmitPlanes(const void* data, std::int64_t time_us) {
  if (data == nullptr) {
    DropFrame(time_us);
    return;
  }
  std::vector<std::uint8_t> frame = TakeFrame(time_us);
  if (frame.empty()) {
    return;
  }
  std::memcpy(frame.data(), data, layout_.Size());
  PutFocusedText(frame.data());
  DeliverFrame(std::move(frame), time_us);
}

void InputSurface::Submit(const void* pixels, std::int32_t stride,
                          std::int32_t format, std::int64_t time_us) {
  std::lock_guard<std::mutex> convert(convert_mutex_);
  if (pixels == nullptr || stride < layout_.width * 4) {
    DropFrame(time_us);
    return;
  }
  const AVPixelFormat source =
      format == BLOX7_ENCODER_PIXELS_BGRA ? AV_PIX_FMT_BGRA : AV_PIX_FMT_RGBA;
  if (scaler_ == nullptr || scaler_format_ != source) {
    sws_freeContext(scaler_);
    scaler_ = sws_getContext(
        layout_.width, layout_.height, source, layout_.width, layout_.height,
        layout_.interleaved ? AV_PIX_FMT_NV12 : AV_PIX_FMT_YUV420P,
        SWS_BILINEAR, nullptr, nullptr, nullptr);
    scaler_format_ = source;
    if (scaler_ == nullptr) {
      DropFrame(time_us);
      if (!warned_) {
        warned_ = true;
        std::fprintf(stderr,
                     "  [mediacodec] cannot convert %dx%d frames for the "
                     "encoder\n",
                     layout_.width, layout_.height);
      }
      return;
    }
    const int* bt709 = sws_getCoefficients(SWS_CS_ITU709);
    sws_setColorspaceDetails(scaler_, bt709, 1, bt709, 0, 0, 1 << 16,
                             1 << 16);
  }
  std::vector<std::uint8_t> frame = TakeFrame(time_us);
  if (frame.empty()) {
    return;
  }
  std::uint8_t* const planes[4] = {
      frame.data(), frame.data() + layout_.LumaSize(),
      layout_.interleaved
          ? nullptr
          : frame.data() + layout_.LumaSize() + layout_.ChromaSize(),
      nullptr};
  const int strides[4] = {layout_.luma_stride, layout_.chroma_stride,
                          layout_.interleaved ? 0 : layout_.chroma_stride, 0};
  const std::uint8_t* const source_planes[4] = {
      static_cast<const std::uint8_t*>(pixels), nullptr, nullptr, nullptr};
  const int source_strides[4] = {stride, 0, 0, 0};
  sws_scale(scaler_, source_planes, source_strides, 0, layout_.height, planes,
            strides);
  PutFocusedText(frame.data());
  DeliverFrame(std::move(frame), time_us);
}

}  // namespace blox7::media

extern "C" __attribute__((visibility("default"))) std::uint64_t
blox7_media_encoder_state() {
  return blox7::media::Active().state.load(std::memory_order_acquire);
}

extern "C" __attribute__((visibility("default"))) int
blox7_media_encoder_acquire_target(Blox7EncoderTarget* target) {
  if (target == nullptr) {
    return 0;
  }
  *target = Blox7EncoderTarget{};
  std::shared_ptr<blox7::media::InputSurface> surface;
  {
    std::lock_guard<std::mutex> active(blox7::media::Active().mutex);
    target->generation = blox7::media::Active().generation;
    if (blox7::media::Active().window == nullptr) {
      return 0;
    }
    std::lock_guard<std::mutex> registry(blox7::media::RegistryMutex());
    const auto found =
        blox7::media::Registry().find(blox7::media::Active().window);
    if (found == blox7::media::Registry().end() ||
        found->second.surface == nullptr || found->second.surface->ended()) {
      return 0;
    }
    ++found->second.refs;
    surface = found->second.surface;
  }
  target->window = surface->window();
  target->width = surface->width();
  target->height = surface->height();
  target->frame_rate = surface->frame_rate();
  return 1;
}

extern "C" __attribute__((visibility("default"))) const Blox7EncoderSurface*
blox7_media_encoder_surface(const void* window) {
  if (window == nullptr) {
    return nullptr;
  }
  std::lock_guard<std::mutex> lock(blox7::media::RegistryMutex());
  return blox7::media::Registry().count(window) != 0 ? &blox7::media::kOps
                                                       : nullptr;
}
