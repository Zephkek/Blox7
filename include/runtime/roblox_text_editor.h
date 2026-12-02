#ifndef BLOX7_RUNTIME_ROBLOX_TEXT_EDITOR_H_
#define BLOX7_RUNTIME_ROBLOX_TEXT_EDITOR_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>

#include "blox7/platform/platform_runtime.h"
#include "blox7/platform/text_clipboard.h"
#include "blox7/status.h"

namespace blox7 {
namespace runtime {

struct RobloxTextFocusSession {
  int64_t textbox_handle = 0;
  uint64_t generation = 0;
  std::string initial_text;
  bool manual_focus_release = false;
  bool multiline = false;
  int32_t area_x = 0;
  int32_t area_y = 0;
  int32_t area_width = 0;
  int32_t area_height = 0;
  float font_size = 0.0F;
  int32_t x_alignment = 0;
  int32_t y_alignment = 1;
  int32_t text_color = 0;
  int32_t font = 0;
  int32_t text_input_type = 0;
  int32_t return_key_type = 0;
  bool text_wrapped = false;
  int32_t padding_left = 0;
  int32_t padding_top = 0;
  int32_t padding_right = 0;
  int32_t padding_bottom = 0;
};

struct RobloxTextFocusProperties {
  bool manual_focus_release = false;
  bool multiline = false;
  int32_t area_x = 0;
  int32_t area_y = 0;
  int32_t area_width = 0;
  int32_t area_height = 0;
  float font_size = 0.0F;
  int32_t x_alignment = 0;
  int32_t y_alignment = 1;
  int32_t text_color = 0;
  int32_t font = 0;
  int32_t text_input_type = 0;
  int32_t return_key_type = 0;
  bool text_wrapped = false;
  int32_t padding_left = 0;
  int32_t padding_top = 0;
  int32_t padding_right = 0;
  int32_t padding_bottom = 0;
};

enum class RobloxTextDisplayEvent { kShow, kUpdate, kHide };

struct RobloxTextDisplayUpdate {
  RobloxTextDisplayEvent event = RobloxTextDisplayEvent::kHide;
  uint64_t generation = 0;
  int32_t area_x = 0;
  int32_t area_y = 0;
  int32_t area_width = 0;
  int32_t area_height = 0;
  float font_size = 0.0F;
  bool multiline = false;
  int32_t x_alignment = 0;
  int32_t y_alignment = 1;
  int32_t text_color = 0;
  int32_t font = 0;
  int32_t text_input_type = 0;
  bool text_wrapped = false;
  int32_t padding_left = 0;
  int32_t padding_top = 0;
  int32_t padding_right = 0;
  int32_t padding_bottom = 0;
  const char* utf8 = nullptr;
  std::size_t utf8_size = 0;
  int32_t cursor_utf16 = 0;
  int32_t selection_begin_utf16 = 0;
  int32_t selection_end_utf16 = 0;
};

struct RobloxTextDisplaySink {
  using UpdateFn = void (*)(void* context,
                            const RobloxTextDisplayUpdate& update);
  using HitTestFn = bool (*)(void* context, float x, float y, bool clamp,
                             std::size_t* code_points);

  void* context = nullptr;
  UpdateFn update = nullptr;
  HitTestFn hit_test = nullptr;
};

struct RobloxTextSink {
  using SyncFn = Status (*)(void* context, const char* utf8, std::size_t size,
                            int32_t cursor_utf16);
  using PassTextFn = Status (*)(void* context, int64_t textbox_handle,
                                const char* utf8, std::size_t size,
                                bool finished, int32_t cursor_utf16);
  using HandleFn = Status (*)(void* context, int64_t textbox_handle);

  void* context = nullptr;
  SyncFn sync = nullptr;
  PassTextFn pass_text = nullptr;
  HandleFn return_pressed = nullptr;
  HandleFn release_focus = nullptr;
};

struct RobloxTextEditResult {
  bool handled = false;
  bool dispatched = false;
  Status status = Status::Ok();
};

struct RobloxTextEditorSnapshot {
  bool focused = false;
  int64_t textbox_handle = 0;
  uint64_t generation = 0;
  std::size_t text_bytes = 0;
  int32_t cursor_utf16 = 0;
  int32_t selection_begin_utf16 = 0;
  int32_t selection_end_utf16 = 0;
  uint64_t native_errors = 0;
};

class RobloxTextEditor final {
 public:
  explicit RobloxTextEditor(RobloxTextSink sink,
                            RobloxTextDisplaySink display_sink = {},
                            platform::TextClipboard* clipboard = nullptr);

  RobloxTextEditor(const RobloxTextEditor&) = delete;
  RobloxTextEditor& operator=(const RobloxTextEditor&) = delete;

  Status BeginFocusSession(RobloxTextFocusSession session);
  Status EndFocusSession(int64_t textbox_handle, uint64_t generation,
                         bool notify_native);
  Status ReplaceFocusedTextFromEngine(uint64_t generation,
                                      std::string authoritative_utf8);
  Status UpdateFocusProperties(uint64_t generation,
                               const RobloxTextFocusProperties& properties);
  RobloxTextEditResult HandleTextInput(const platform::TextInputEvent& event);
  RobloxTextEditResult HandleTextEditing(
      const platform::TextEditingEvent& event);
  RobloxTextEditResult HandleKey(const platform::KeyEvent& event);
  RobloxTextEditResult HandlePointerButton(float x, float y, bool pressed,
                                           uint8_t clicks, bool extend);
  RobloxTextEditResult HandlePointerMotion(float x, float y);
  RobloxTextEditorSnapshot Snapshot() const;

 private:
  RobloxTextEditResult ReplaceLocked(std::size_t begin, std::size_t end,
                                     const std::string& replacement);
  RobloxTextEditResult ReplaceCompositionLocked(
      const platform::TextEditingEvent& event);
  RobloxTextEditResult MoveCursorLocked(std::size_t byte_offset,
                                        bool extend_selection);
  RobloxTextEditResult SelectAllLocked();
  RobloxTextEditResult SelectRangeLocked(std::size_t anchor_byte,
                                         std::size_t cursor_byte);
  bool PointerByteLocked(float x, float y, bool clamp, std::size_t* byte) const;
  RobloxTextEditResult CopySelectionLocked(bool cut);
  RobloxTextEditResult PasteLocked();
  RobloxTextEditResult FinishLocked();
  RobloxTextEditResult ReleaseLocked();
  Status SyncLocked();
  Status PassLocked(bool finished);
  void RememberPendingNativeEchoLocked();
  bool ConsumePendingNativeEchoLocked(const std::string& text);
  void ClearPendingNativeEchoesLocked();
  void PublishDisplayLocked(RobloxTextDisplayEvent event);
  void UpdateSelectionSnapshotLocked();
  std::size_t SelectionBeginLocked() const;
  std::size_t SelectionEndLocked() const;
  bool HasSelectionLocked() const;
  void ClearLocked();

  const RobloxTextSink sink_;
  const RobloxTextDisplaySink display_sink_;
  platform::TextClipboard* const clipboard_;
  mutable std::mutex mutex_;
  RobloxTextFocusSession session_;
  std::string text_;
  std::size_t cursor_byte_ = 0;
  std::size_t selection_anchor_byte_ = 0;
  std::size_t composition_begin_byte_ = 0;
  std::size_t composition_end_byte_ = 0;
  std::size_t composition_original_cursor_byte_ = 0;
  std::size_t composition_original_anchor_byte_ = 0;
  std::string composition_replaced_text_;
  bool composition_active_ = false;
  uint32_t active_shortcuts_ = 0;
  bool pointer_drag_ = false;
  std::deque<std::string> pending_native_echoes_;
  std::size_t pending_native_echo_bytes_ = 0;
  RobloxTextEditorSnapshot snapshot_;
};

}  // namespace runtime
}  // namespace blox7

#endif  // BLOX7_RUNTIME_ROBLOX_TEXT_EDITOR_H_
