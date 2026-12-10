#include "window/window_pointer_capture_owner.h"

#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_mouse.h>
#include <SDL3/SDL_video.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace blox7 {
namespace window {

namespace {

thread_local WindowPointerCaptureOwner* t_pointer_query_owner = nullptr;

bool WindowCenter(SDL_Window* window, float* x, float* y) {
  int width = 0;
  int height = 0;
  if (!SDL_GetWindowSize(window, &width, &height) || width <= 0 || height <= 0) {
    return false;
  }
  *x = std::floor(static_cast<float>(width) * 0.5f);
  *y = std::floor(static_cast<float>(height) * 0.5f);
  return true;
}

// sdl only puts the pointer back when it thinks it has focus, so we check
void RestoreAnchor(SDL_Window* window, float anchor_x, float anchor_y) {
  int width = 0;
  int height = 0;
  int window_x = 0;
  int window_y = 0;
  if (!SDL_GetWindowSize(window, &width, &height) || width <= 0 ||
      height <= 0 || !SDL_GetWindowPosition(window, &window_x, &window_y)) {
    return;
  }
  const float target_x =
      static_cast<float>(window_x) +
      std::clamp(anchor_x, 0.0f, static_cast<float>(width - 1));
  const float target_y =
      static_cast<float>(window_y) +
      std::clamp(anchor_y, 0.0f, static_cast<float>(height - 1));
  float pointer_x = 0.0f;
  float pointer_y = 0.0f;
  SDL_GetGlobalMouseState(&pointer_x, &pointer_y);
  if (std::fabs(pointer_x - target_x) <= 2.0f &&
      std::fabs(pointer_y - target_y) <= 2.0f) {
    return;
  }
  SDL_WarpMouseGlobal(target_x, target_y);
  std::fprintf(stderr,
               "  [input] pointer was left at %.0f,%.0f after capture "
               "(keyboard focus %s); moved back to %.0f,%.0f\n",
               pointer_x, pointer_y,
               SDL_GetKeyboardFocus() == window ? "ours" : "elsewhere",
               target_x, target_y);
}

}  // namespace

WindowPointerCaptureOwner::WindowPointerCaptureOwner(
    PointerCaptureBackend* backend)
    : backend_(backend) {}

WindowPointerCaptureOwner::~WindowPointerCaptureOwner() { Shutdown(); }

bool WindowPointerCaptureOwner::RegisterQuery(MouseLockQueryCallback callback,
                                              void* context) {
  if (callback == nullptr || context == nullptr) {
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (clearing_ || callback_ != nullptr) {
    return false;
  }
  callback_ = callback;
  context_ = context;
  return true;
}

void WindowPointerCaptureOwner::ClearQuery() {
  std::unique_lock<std::mutex> lock(mutex_);
  condition_.wait(lock, [this] { return !clearing_; });
  clearing_ = true;
  callback_ = nullptr;
  context_ = nullptr;
  condition_.wait(lock, [this] {
    return in_flight_ == 0 || t_pointer_query_owner == this;
  });
  clearing_ = false;
  lock.unlock();
  condition_.notify_all();
}

bool WindowPointerCaptureOwner::Pump(bool text_input_active) {
  if (!focused_) {
    return Apply(false, true, false);
  }
  MouseLockQueryCallback callback = nullptr;
  void* context = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!clearing_ && callback_ != nullptr) {
      callback = callback_;
      context = context_;
      ++in_flight_;
    }
  }

  MouseLockState lock;
  const bool query_ok =
      callback != nullptr &&
      [&] {
        WindowPointerCaptureOwner* previous_query_owner =
            t_pointer_query_owner;
        t_pointer_query_owner = this;
        struct ResetCallbackMarker {
          WindowPointerCaptureOwner* previous_query_owner;
          ~ResetCallbackMarker() {
            t_pointer_query_owner = previous_query_owner;
          }
        } reset_callback_marker{previous_query_owner};
        return callback(context, &lock);
      }();
  if (callback != nullptr) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      --in_flight_;
    }
    condition_.notify_all();
  }
  const bool native_lock_active = query_ok && lock.center;
  native_lock_observed_ = native_lock_active;
  if (wait_for_native_unlock_after_right_drag_ && !native_lock_active) {
    wait_for_native_unlock_after_right_drag_ = false;
  }
  const bool client_active = query_ok;
  const bool native_capture_active = client_active && native_lock_active;
  const bool right_drag_active =
      right_button_held_ &&
      (!query_ok || !lock.in_place_known || lock.in_place);
  const bool capture_requested =
      native_capture_active || (right_drag_active && !text_input_active);
  const bool pinned = capture_requested && !native_capture_active && query_ok &&
                      lock.in_place_known && lock.in_place && hardware_cursor_ &&
                      (!captured_ || pin_requested_);
  const bool cursor_visible =
      pinned || ((!client_active || hardware_cursor_) && !capture_requested);
  return Apply(capture_requested, cursor_visible, true, native_capture_active, pinned);
}

bool WindowPointerCaptureOwner::OnRightButton(
    bool pressed, bool text_input_active,
    std::optional<PointerPosition> position) {
  if (pressed) {
    focused_ = true;
    if (!right_button_held_ && !captured_) right_drag_anchor_ = position;
  }
  right_button_held_ = pressed;
  const bool applied = Pump(text_input_active);
  if (!pressed) right_drag_anchor_.reset();
  return applied;
}

bool WindowPointerCaptureOwner::OnShiftKeyPressed(bool text_input_active) {
  focused_ = true;
  return Pump(text_input_active);
}

bool WindowPointerCaptureOwner::OnFocusGained(bool text_input_active) {
  focused_ = true;
  return Pump(text_input_active);
}

bool WindowPointerCaptureOwner::OnFocusLost() {
  focused_ = false;
  right_button_held_ = false;
  right_drag_anchor_.reset();
  native_lock_observed_ = false;
  native_lock_was_active_before_right_drag_ = false;
  shift_key_pressed_during_right_drag_ = false;
  wait_for_native_unlock_after_right_drag_ = false;
  discard_next_motion_after_right_drag_ = false;
  return Apply(false, true, false);
}

void WindowPointerCaptureOwner::ShowHardwareCursor(bool shown) {
  hardware_cursor_ = shown;
}

bool WindowPointerCaptureOwner::Shutdown() {
  ClearQuery();
  focused_ = false;
  right_button_held_ = false;
  right_drag_anchor_.reset();
  native_lock_observed_ = false;
  native_lock_was_active_before_right_drag_ = false;
  shift_key_pressed_during_right_drag_ = false;
  wait_for_native_unlock_after_right_drag_ = false;
  discard_next_motion_after_right_drag_ = false;
  return Apply(false, true, false);
}

std::optional<PointerPosition> WindowPointerCaptureOwner::TakeWarp() {
  return backend_ != nullptr ? backend_->TakeWarp() : std::nullopt;
}

bool WindowPointerCaptureOwner::Apply(bool capture, bool cursor_visible,
                                      bool restore_position, bool center, bool pinned) {
  const bool recenter = capture && center && !centered_;
  if (state_valid_ && capture == captured_ && cursor_visible == cursor_visible_ &&
      pinned == pin_requested_ && !recenter) {
    return true;
  }
  if (backend_ == nullptr) {
    captured_ = false;
    cursor_visible_ = true;
    pin_requested_ = false;
    pinned_ = false;
    return !capture && cursor_visible;
  }
  if (backend_->Apply({capture, cursor_visible, pinned ? std::nullopt : right_drag_anchor_,
                       restore_position, capture && center, pinned})) {
    state_valid_ = true;
    const bool capture_changed = capture != captured_;
    const bool cursor_changed = cursor_visible != cursor_visible_;
    captured_ = capture;
    centered_ = capture && (center || centered_);
    cursor_visible_ = cursor_visible;
    pin_requested_ = pinned;
    pinned_ = backend_->pinned();
    if (capture_changed && capture) {
      std::fprintf(stderr, "  [input] SDL relative pointer capture enabled\n");
    } else if (capture_changed) {
      std::fprintf(stderr, "  [input] SDL relative pointer capture released\n");
    }
    if (cursor_changed) {
      std::fprintf(stderr, "  [input] SDL system cursor %s\n",
                   cursor_visible ? "shown" : "hidden");
    }
    return true;
  }
  state_valid_ = backend_->Apply({false, true, std::nullopt, false});
  captured_ = false;
  centered_ = false;
  cursor_visible_ = true;
  pin_requested_ = false;
  pinned_ = backend_->pinned();
  return false;
}

bool SdlPointerCaptureBackend::Apply(const PointerCaptureRequest& request) {
  auto* window = static_cast<SDL_Window*>(window_);
  if (window == nullptr) {
    return false;
  }

  if (request.relative_mode && !relative_mode_) {
    if (request.anchor) {
      capture_anchor_x_ = request.anchor->x;
      capture_anchor_y_ = request.anchor->y;
    } else {
      SDL_GetMouseState(&capture_anchor_x_, &capture_anchor_y_);
    }
    capture_anchor_valid_ =
        std::isfinite(capture_anchor_x_) && std::isfinite(capture_anchor_y_);
    if (!SDL_SetWindowMouseGrab(window, true)) {
      capture_anchor_valid_ = false;
      return false;
    }
    if (request.pinned && capture_anchor_valid_) {
      Pin();
    }
  }
  if (request.relative_mode && !request.pinned) {
    Unpin();
  }
  float center_x = 0.0f;
  float center_y = 0.0f;
  if (request.relative_mode && request.center && !capture_centered_ &&
      WindowCenter(window, &center_x, &center_y)) {
    capture_anchor_x_ = center_x;
    capture_anchor_y_ = center_y;
    capture_anchor_valid_ = true;
    capture_centered_ = true;
    SDL_WarpMouseInWindow(window, center_x, center_y);
    warp_ = PointerPosition{center_x, center_y};
  }
  if (!request.relative_mode && relative_mode_ && capture_centered_ &&
      WindowCenter(window, &center_x, &center_y)) {
    capture_anchor_x_ = center_x;
    capture_anchor_y_ = center_y;
  }
  if (!request.relative_mode && relative_mode_ && request.restore_position &&
      capture_anchor_valid_) {
    int width = 0;
    int height = 0;
    if (SDL_GetWindowSize(window, &width, &height) && width > 0 && height > 0) {
      capture_anchor_x_ = std::clamp(capture_anchor_x_, 0.0f, static_cast<float>(width - 1));
      capture_anchor_y_ = std::clamp(capture_anchor_y_, 0.0f, static_cast<float>(height - 1));
      if (SDL_GetKeyboardFocus() == window) {
        SDL_WarpMouseInWindow(window, capture_anchor_x_, capture_anchor_y_);
      }
    }
  }
  const bool restoring = !request.relative_mode && relative_mode_ &&
                         request.restore_position && capture_anchor_valid_;
  if (request.relative_mode != relative_mode_ &&
      !SDL_SetWindowRelativeMouseMode(window, request.relative_mode)) {
    if (request.relative_mode) {
      capture_anchor_valid_ = false;
      capture_centered_ = false;
      Unpin();
      SDL_SetWindowMouseGrab(window, false);
    }
    return false;
  }
  if (request.relative_mode && !relative_mode_ &&
      SDL_GetKeyboardFocus() != window) {
    std::fprintf(stderr,
                 "  [input] pointer capture asked for while SDL keyboard focus "
                 "is elsewhere; the pointer is not confined\n");
  }
  if (restoring) {
    RestoreAnchor(window, capture_anchor_x_, capture_anchor_y_);
    warp_ = PointerPosition{capture_anchor_x_, capture_anchor_y_};
  }
  relative_mode_ = request.relative_mode;
  if (!relative_mode_) {
    capture_anchor_valid_ = false;
    capture_centered_ = false;
    Unpin();
  }
  if (!request.relative_mode && !SDL_SetWindowMouseGrab(window, false)) return false;
  return request.cursor_visible ? SDL_ShowCursor() : SDL_HideCursor();
}

std::optional<PointerPosition> SdlPointerCaptureBackend::TakeWarp() {
  std::optional<PointerPosition> warp = warp_;
  warp_.reset();
  return warp;
}

void SdlPointerCaptureBackend::Pin() {
  auto* window = static_cast<SDL_Window*>(window_);
  int width = 0;
  int height = 0;
  if (!SDL_GetWindowSize(window, &width, &height) || width <= 0 || height <= 0) {
    return;
  }
  capture_anchor_x_ =
      std::clamp(std::floor(capture_anchor_x_), 0.0f, static_cast<float>(width - 1));
  capture_anchor_y_ =
      std::clamp(std::floor(capture_anchor_y_), 0.0f, static_cast<float>(height - 1));
  const SDL_Rect rect = {static_cast<int>(capture_anchor_x_),
                         static_cast<int>(capture_anchor_y_), 1, 1};
  pinned_ = true;
  if (!SDL_SetHint(SDL_HINT_MOUSE_RELATIVE_MODE_CENTER, "0") ||
      !SDL_SetHint(SDL_HINT_MOUSE_RELATIVE_CURSOR_VISIBLE, "1") ||
      !SDL_SetWindowMouseRect(window, &rect)) {
    Unpin();
  }
}

void SdlPointerCaptureBackend::Unpin() {
  if (!pinned_) {
    return;
  }
  pinned_ = false;
  SDL_ResetHint(SDL_HINT_MOUSE_RELATIVE_CURSOR_VISIBLE);
  SDL_ResetHint(SDL_HINT_MOUSE_RELATIVE_MODE_CENTER);
  SDL_SetWindowMouseRect(static_cast<SDL_Window*>(window_), nullptr);
}

}  // namespace window
}  // namespace blox7
