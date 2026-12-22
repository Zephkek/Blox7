#ifndef BLOX7_WINDOW_DIRECT3D9_CAPTURE_FEED_H_
#define BLOX7_WINDOW_DIRECT3D9_CAPTURE_FEED_H_

#include <cstdint>

#include "direct3d9/host.h"

namespace blox7::window {

void* OpenDirect3D9Capture(const Blox7D3D9Recorder* recorder, void* self, std::int32_t slots);
bool Direct3D9CaptureIdle(void* feed);
void StepDirect3D9Capture(void* feed);
void StopDirect3D9Capture(void* feed);

}  // namespace blox7::window

#endif
