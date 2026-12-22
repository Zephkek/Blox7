#ifndef BLOX7_WINDOW_HARDWARE_CURSOR_H_
#define BLOX7_WINDOW_HARDWARE_CURSOR_H_

#include <cstdint>
#include <vector>

namespace blox7 {
namespace window {

struct HardwareCursorPicture {
  int width = 0;
  int height = 0;
  std::vector<std::uint8_t> rgba;
};

struct HardwareCursorCut {
  HardwareCursorPicture picture;
  int hot_x = 0;
  int hot_y = 0;
};

void MarkHardwareCursorHooked();
bool HardwareCursorHooked();
void AllowHardwareCursor(bool allowed);
void RefuseHardwareCursor();
bool HardwareCursorAllowed();
void PostHardwareCursor(HardwareCursorPicture picture);
bool TakeHardwareCursor(std::uint64_t* seen, HardwareCursorPicture* picture);
HardwareCursorPicture ScaleHardwareCursor(const HardwareCursorPicture& picture,
                                          float scale);
HardwareCursorCut CutHardwareCursor(HardwareCursorPicture picture);
void LimitHardwareCursor(int pixels);
bool HardwareCursorFits(const HardwareCursorPicture& picture);

}  // namespace window
}  // namespace blox7

#endif  // BLOX7_WINDOW_HARDWARE_CURSOR_H_
