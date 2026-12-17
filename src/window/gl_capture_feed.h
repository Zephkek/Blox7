#ifndef BLOX7_WINDOW_GL_CAPTURE_FEED_H_
#define BLOX7_WINDOW_GL_CAPTURE_FEED_H_

struct SDL_Window;

namespace blox7::window {

void FeedGlCapture(const void* context, SDL_Window* window);
void StopGlCapture();

}  // namespace blox7::window

#endif
