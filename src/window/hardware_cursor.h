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

void MarkHardwareCursorHooked();
bool HardwareCursorHooked();
void AllowHardwareCursor(bool allowed);
void RefuseHardwareCursor();
bool HardwareCursorAllowed();
void PostHardwareCursor(HardwareCursorPicture picture);
bool TakeHardwareCursor(std::uint64_t* seen, HardwareCursorPicture* picture);
HardwareCursorPicture ScaleHardwareCursor(const HardwareCursorPicture& picture,
                                          float scale);

}  // namespace window
}  // namespace blox7

#endif  // BLOX7_WINDOW_HARDWARE_CURSOR_H_
