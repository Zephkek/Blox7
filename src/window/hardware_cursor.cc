#include "window/hardware_cursor.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <utility>

namespace blox7 {
namespace window {
namespace {

std::atomic<bool> g_hooked{false};
std::atomic<bool> g_allowed{true};
std::atomic<bool> g_refused{false};
std::atomic<int> g_limit{0};
std::atomic<std::uint64_t> g_posted{0};
std::mutex g_mutex;
std::uint64_t g_generation = 0;
HardwareCursorPicture g_picture;

constexpr int kSystemCursorSize = 32;

struct CursorBox {
  int left;
  int top;
  int right;
  int bottom;
};

CursorBox VisibleBox(const HardwareCursorPicture& picture) {
  const int hot_x = picture.width / 2;
  const int hot_y = picture.height / 2;
  CursorBox box{hot_x, hot_y, hot_x + 1, hot_y + 1};
  const std::uint8_t* alpha = picture.rgba.data() + 3;
  for (int y = 0; y < picture.height; ++y) {
    for (int x = 0; x < picture.width; ++x, alpha += 4) {
      if (*alpha == 0) continue;
      box.left = std::min(box.left, x);
      box.top = std::min(box.top, y);
      box.right = std::max(box.right, x + 1);
      box.bottom = std::max(box.bottom, y + 1);
    }
  }
  return box;
}

void Widen(int* first, int* last, int size) {
  const int wanted = std::min(kSystemCursorSize, size);
  if (*last - *first >= wanted) return;
  *first = std::min(*first, size - wanted);
  *last = *first + wanted;
}

}  // namespace

void MarkHardwareCursorHooked() {
  g_hooked.store(true, std::memory_order_release);
}

bool HardwareCursorHooked() {
  return g_hooked.load(std::memory_order_acquire);
}

void AllowHardwareCursor(bool allowed) {
  g_allowed.store(allowed, std::memory_order_relaxed);
}

void RefuseHardwareCursor() {
  g_refused.store(true, std::memory_order_relaxed);
}

bool HardwareCursorAllowed() {
  return g_allowed.load(std::memory_order_relaxed) &&
         !g_refused.load(std::memory_order_relaxed);
}

void PostHardwareCursor(HardwareCursorPicture picture) {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_picture = std::move(picture);
  g_posted.store(++g_generation, std::memory_order_release);
}

bool TakeHardwareCursor(std::uint64_t* seen, HardwareCursorPicture* picture) {
  if (g_posted.load(std::memory_order_acquire) == *seen) {
    return false;
  }
  std::lock_guard<std::mutex> lock(g_mutex);
  if (*seen == g_generation) {
    return false;
  }
  *seen = g_generation;
  *picture = g_picture;
  return true;
}

HardwareCursorPicture ScaleHardwareCursor(const HardwareCursorPicture& picture,
                                          float scale) {
  if (!(scale > 0.0f) || std::fabs(scale - 1.0f) < 0.01f ||
      picture.rgba.empty()) {
    return picture;
  }
  HardwareCursorPicture out;
  out.width = std::max(1, static_cast<int>(std::lround(picture.width * scale)));
  out.height =
      std::max(1, static_cast<int>(std::lround(picture.height * scale)));
  out.rgba.resize(static_cast<std::size_t>(out.width) * out.height * 4);
  const float step_x = static_cast<float>(picture.width) / out.width;
  const float step_y = static_cast<float>(picture.height) / out.height;
  const auto tap = [&](int x, int y) {
    return picture.rgba.data() +
           (static_cast<std::size_t>(y) * picture.width + x) * 4;
  };
  for (int y = 0; y < out.height; ++y) {
    const float source_y =
        std::clamp((y + 0.5f) * step_y - 0.5f, 0.0f,
                   static_cast<float>(picture.height - 1));
    const int top = static_cast<int>(source_y);
    const int bottom = std::min(top + 1, picture.height - 1);
    const float down = source_y - top;
    for (int x = 0; x < out.width; ++x) {
      const float source_x =
          std::clamp((x + 0.5f) * step_x - 0.5f, 0.0f,
                     static_cast<float>(picture.width - 1));
      const int left = static_cast<int>(source_x);
      const int right = std::min(left + 1, picture.width - 1);
      const float across = source_x - left;
      const std::uint8_t* taps[4] = {tap(left, top), tap(right, top),
                                     tap(left, bottom), tap(right, bottom)};
      const float weights[4] = {(1 - across) * (1 - down), across * (1 - down),
                                (1 - across) * down, across * down};
      float color[3] = {0, 0, 0};
      float alpha = 0;
      for (int i = 0; i < 4; ++i) {
        const float covered = weights[i] * taps[i][3];
        alpha += covered;
        for (int c = 0; c < 3; ++c) color[c] += covered * taps[i][c];
      }
      std::uint8_t* pixel =
          out.rgba.data() + (static_cast<std::size_t>(y) * out.width + x) * 4;
      for (int c = 0; c < 3; ++c) {
        pixel[c] = alpha > 0 ? static_cast<std::uint8_t>(
                                   std::lround(std::clamp(color[c] / alpha, 0.0f, 255.0f)))
                             : 0;
      }
      pixel[3] = static_cast<std::uint8_t>(std::lround(std::clamp(alpha, 0.0f, 255.0f)));
    }
  }
  return out;
}

HardwareCursorCut CutHardwareCursor(HardwareCursorPicture picture) {
  HardwareCursorCut cut;
  cut.hot_x = picture.width / 2;
  cut.hot_y = picture.height / 2;
  if (picture.rgba.empty()) {
    cut.picture = std::move(picture);
    return cut;
  }
  CursorBox box = VisibleBox(picture);
  Widen(&box.left, &box.right, picture.width);
  Widen(&box.top, &box.bottom, picture.height);
  const int width = box.right - box.left;
  const int height = box.bottom - box.top;
  if (width == picture.width && height == picture.height) {
    cut.picture = std::move(picture);
    return cut;
  }
  cut.hot_x -= box.left;
  cut.hot_y -= box.top;
  cut.picture.width = width;
  cut.picture.height = height;
  const std::size_t row = static_cast<std::size_t>(width) * 4;
  cut.picture.rgba.resize(row * height);
  for (int y = 0; y < height; ++y) {
    std::memcpy(cut.picture.rgba.data() + row * y,
                picture.rgba.data() +
                    (static_cast<std::size_t>(box.top + y) * picture.width + box.left) * 4,
                row);
  }
  return cut;
}

void LimitHardwareCursor(int pixels) {
  g_limit.store(pixels, std::memory_order_relaxed);
}

bool HardwareCursorFits(const HardwareCursorPicture& picture) {
  const int limit = g_limit.load(std::memory_order_relaxed);
  if (limit <= 0 || picture.rgba.empty()) {
    return true;
  }
  const CursorBox box = VisibleBox(picture);
  return box.right - box.left <= limit && box.bottom - box.top <= limit;
}

}  // namespace window
}  // namespace blox7
