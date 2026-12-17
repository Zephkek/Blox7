#include <GLES3/gl3.h>
#include <SDL3/SDL.h>
#include <dlfcn.h>
#include <time.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "angle_window.h"
#include "blox7/media/encoder_surface.h"
#include "window/gl_capture_feed.h"

namespace {

constexpr int kWindowWidth = 1270;
constexpr int kWindowHeight = 714;
constexpr int kCells = 8;

int g_failures = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

double NowMs() {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return static_cast<double>(now.tv_sec) * 1e3 + static_cast<double>(now.tv_nsec) / 1e6;
}

void SleepMs(int ms) {
  timespec wait{ms / 1000, (ms % 1000) * 1000000L};
  nanosleep(&wait, nullptr);
}

void SpinUntil(double end_ms) {
  while (NowMs() < end_ms) {
  }
}

struct Recorder {
  std::mutex mutex;
  std::atomic<std::uint64_t> state{0};
  std::atomic<int> slow_ms{0};
  std::uint64_t generation = 0;
  bool active = false;
  Blox7EncoderPlanes planes{};
  int frame_rate = 30;
  int acquired = 0;
  int released = 0;
  std::vector<std::int64_t> queued;
  std::vector<std::int64_t> submitted;
  int dropped = 0;
  std::vector<std::uint8_t> last;
};

Recorder g_recorder;
const char kWindowTag = 0;

std::size_t FrameBytes(const Blox7EncoderPlanes& planes) {
  const std::size_t luma = static_cast<std::size_t>(planes.luma_stride) * planes.height;
  const std::size_t chroma = static_cast<std::size_t>(planes.chroma_stride) * (planes.height / 2);
  return luma + (planes.interleaved != 0 ? 1 : 2) * chroma;
}

void StartRecording(int width, int height, bool interleaved, int frame_rate) {
  std::lock_guard<std::mutex> lock(g_recorder.mutex);
  Blox7EncoderPlanes planes{};
  planes.width = width & ~1;
  planes.height = height & ~1;
  planes.luma_stride = (planes.width + 15) & ~15;
  planes.chroma_stride = interleaved ? planes.luma_stride : ((planes.width / 2 + 15) & ~15);
  planes.interleaved = interleaved ? 1 : 0;
  g_recorder.planes = planes;
  g_recorder.frame_rate = frame_rate;
  g_recorder.active = true;
  g_recorder.acquired = g_recorder.released = g_recorder.dropped = 0;
  g_recorder.queued.clear();
  g_recorder.submitted.clear();
  g_recorder.last.clear();
  ++g_recorder.generation;
  g_recorder.state.store((g_recorder.generation << 1) | 1);
}

void StopRecording() {
  std::lock_guard<std::mutex> lock(g_recorder.mutex);
  g_recorder.active = false;
  ++g_recorder.generation;
  g_recorder.state.store(g_recorder.generation << 1);
}

void OpsSize(const void*, std::int32_t* width, std::int32_t* height) {
  std::lock_guard<std::mutex> lock(g_recorder.mutex);
  *width = g_recorder.planes.width;
  *height = g_recorder.planes.height;
}
void OpsAcquire(const void*) {
  std::lock_guard<std::mutex> lock(g_recorder.mutex);
  g_recorder.acquired += 1000;
}
void OpsRelease(const void*) {
  std::lock_guard<std::mutex> lock(g_recorder.mutex);
  ++g_recorder.released;
}
void OpsQueue(const void*, std::int64_t time_us) {
  std::lock_guard<std::mutex> lock(g_recorder.mutex);
  g_recorder.queued.push_back(time_us);
}
void OpsSubmit(const void*, const void*, std::int32_t, std::int32_t, std::int64_t) {}
void OpsPlanes(const void*, Blox7EncoderPlanes* planes) {
  std::lock_guard<std::mutex> lock(g_recorder.mutex);
  *planes = g_recorder.planes;
}
void OpsSubmitPlanes(const void*, const void* data, std::int64_t time_us) {
  const int slow = g_recorder.slow_ms.load();
  if (slow > 0 && data != nullptr) SleepMs(slow);
  std::lock_guard<std::mutex> lock(g_recorder.mutex);
  g_recorder.submitted.push_back(time_us);
  if (data == nullptr) {
    ++g_recorder.dropped;
    return;
  }
  const auto* bytes = static_cast<const std::uint8_t*>(data);
  g_recorder.last.assign(bytes, bytes + FrameBytes(g_recorder.planes));
}

const Blox7EncoderSurface kOps = {OpsSize, OpsAcquire, OpsRelease, OpsQueue, OpsSubmit, OpsPlanes, OpsSubmitPlanes};

std::uint8_t CellChannel(int cell, int channel) {
  static const std::uint8_t kLevels[] = {0, 37, 91, 128, 166, 203, 240, 255};
  return kLevels[(cell * (3 + channel * 2) + channel * 5) % 8];
}

void DrawPattern(int width, int height) {
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glViewport(0, 0, width, height);
  glDisable(GL_SCISSOR_TEST);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
  glClear(GL_COLOR_BUFFER_BIT);
  glEnable(GL_SCISSOR_TEST);
  for (int row = 0; row < kCells; ++row) {
    for (int column = 0; column < kCells; ++column) {
      const int cell = row * kCells + column;
      const int x0 = column * width / kCells, x1 = (column + 1) * width / kCells;
      const int y0 = row * height / kCells, y1 = (row + 1) * height / kCells;
      glScissor(x0, y0, x1 - x0, y1 - y0);
      glClearColor(CellChannel(cell, 0) / 255.0f, CellChannel(cell, 1) / 255.0f, CellChannel(cell, 2) / 255.0f, 1.0f);
      glClear(GL_COLOR_BUFFER_BIT);
    }
  }
  glDisable(GL_SCISSOR_TEST);
}

std::vector<std::uint8_t> PatternTopDown(int width, int height) {
  std::vector<std::uint8_t> rgba(static_cast<std::size_t>(width) * height * 4);
  for (int y = 0; y < height; ++y) {
    const int from_bottom = height - 1 - y;
    int row = 0;
    while ((row + 1) * height / kCells <= from_bottom) ++row;
    for (int x = 0; x < width; ++x) {
      int column = 0;
      while ((column + 1) * width / kCells <= x) ++column;
      std::uint8_t* p = &rgba[(static_cast<std::size_t>(y) * width + x) * 4];
      for (int channel = 0; channel < 3; ++channel) p[channel] = CellChannel(row * kCells + column, channel);
      p[3] = 255;
    }
  }
  return rgba;
}

int WindowDifference(const std::vector<std::uint8_t>& pattern, int width, int height) {
  std::vector<std::uint8_t> bottom_up(static_cast<std::size_t>(width) * height * 4);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
  glPixelStorei(GL_PACK_ALIGNMENT, 4);
  glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, bottom_up.data());
  int worst = 0;
  const std::size_t row = static_cast<std::size_t>(width) * 4;
  for (int y = 0; y < height; ++y)
    for (std::size_t i = 0; i < row; ++i)
      worst = std::max(worst, std::abs(int{bottom_up[(height - 1 - y) * row + i]} - int{pattern[y * row + i]}));
  return worst;
}

double LumaOf(double r, double g, double b) { return 16.0 + (0.2126 * r + 0.7152 * g + 0.0722 * b) * 219.0 / 255.0; }

void ChromaOf(double r, double g, double b, double* u, double* v) {
  *u = 128.0 + (-0.1145721 * r - 0.3854279 * g + 0.5 * b) * 224.0 / 255.0;
  *v = 128.0 + (0.5 * r - 0.4541529 * g - 0.0458471 * b) * 224.0 / 255.0;
}

int Round(double value) { return static_cast<int>(std::lround(value)); }

std::size_t LumaBytes(const Blox7EncoderPlanes& planes) {
  return static_cast<std::size_t>(planes.luma_stride) * planes.height;
}

int SampleY(const std::vector<std::uint8_t>& frame, const Blox7EncoderPlanes& planes, int x, int y) {
  return frame[static_cast<std::size_t>(y) * planes.luma_stride + x];
}

void SampleUV(const std::vector<std::uint8_t>& frame, const Blox7EncoderPlanes& planes, int cx, int cy, int* u,
              int* v) {
  const std::size_t row = LumaBytes(planes) + static_cast<std::size_t>(cy) * planes.chroma_stride;
  if (planes.interleaved != 0) {
    *u = frame[row + cx * 2];
    *v = frame[row + cx * 2 + 1];
  } else {
    *u = frame[row + cx];
    *v = frame[row + static_cast<std::size_t>(planes.chroma_stride) * (planes.height / 2) + cx];
  }
}

int CompareExact(const std::vector<std::uint8_t>& frame, const Blox7EncoderPlanes& planes,
                 const std::vector<std::uint8_t>& rgba, int width) {
  int worst = 0;
  for (int y = 0; y < planes.height; ++y) {
    for (int x = 0; x < planes.width; ++x) {
      const std::uint8_t* p = &rgba[(static_cast<std::size_t>(y) * width + x) * 4];
      worst = std::max(worst, std::abs(Round(LumaOf(p[0], p[1], p[2])) - SampleY(frame, planes, x, y)));
    }
  }
  for (int cy = 0; cy < planes.height / 2; ++cy) {
    for (int cx = 0; cx < planes.width / 2; ++cx) {
      double r = 0, g = 0, b = 0;
      for (int dy = 0; dy < 2; ++dy) {
        for (int dx = 0; dx < 2; ++dx) {
          const std::uint8_t* p = &rgba[(static_cast<std::size_t>(2 * cy + dy) * width + 2 * cx + dx) * 4];
          r += p[0] / 4.0;
          g += p[1] / 4.0;
          b += p[2] / 4.0;
        }
      }
      double u = 0, v = 0;
      ChromaOf(r, g, b, &u, &v);
      int got_u = 0, got_v = 0;
      SampleUV(frame, planes, cx, cy, &got_u, &got_v);
      worst = std::max(worst, std::abs(Round(u) - got_u));
      worst = std::max(worst, std::abs(Round(v) - got_v));
    }
  }
  return worst;
}

struct Placement {
  int left, top, width, height;
};

Placement PlaceIn(const Blox7EncoderPlanes& planes) {
  const double scale = std::min(static_cast<double>(planes.width) / kWindowWidth,
                                static_cast<double>(planes.height) / kWindowHeight);
  const int width = std::clamp(Round(kWindowWidth * scale), 2, planes.width) & ~1;
  const int height = std::clamp(Round(kWindowHeight * scale), 2, planes.height) & ~1;
  return {((planes.width - width) / 2) & ~1, ((planes.height - height) / 2) & ~1, width, height};
}

int CompareCells(const std::vector<std::uint8_t>& frame, const Blox7EncoderPlanes& planes,
                 const std::vector<std::uint8_t>& rgba) {
  const Placement place = PlaceIn(planes);
  int worst = 0;
  for (int row = 0; row < kCells; ++row) {
    for (int column = 0; column < kCells; ++column) {
      const int sx = (2 * column + 1) * kWindowWidth / (2 * kCells);
      const int sy = (2 * row + 1) * kWindowHeight / (2 * kCells);
      const std::uint8_t* p = &rgba[(static_cast<std::size_t>(sy) * kWindowWidth + sx) * 4];
      const int x = place.left + (2 * column + 1) * place.width / (2 * kCells);
      const int y = place.top + (2 * row + 1) * place.height / (2 * kCells);
      double u = 0, v = 0;
      ChromaOf(p[0], p[1], p[2], &u, &v);
      int got_u = 0, got_v = 0;
      SampleUV(frame, planes, x / 2, y / 2, &got_u, &got_v);
      worst = std::max(worst, std::abs(Round(LumaOf(p[0], p[1], p[2])) - SampleY(frame, planes, x, y)));
      worst = std::max(worst, std::abs(Round(u) - got_u));
      worst = std::max(worst, std::abs(Round(v) - got_v));
    }
  }
  return worst;
}

bool WaitForFrames(SDL_GLContext context, SDL_Window* window, std::size_t frames) {
  for (int i = 0; i < 400; ++i) {
    {
      std::lock_guard<std::mutex> lock(g_recorder.mutex);
      if (g_recorder.submitted.size() >= frames) return true;
    }
    glFinish();
    SleepMs(5);
    blox7::window::FeedGlCapture(context, window);
  }
  return false;
}

std::vector<std::uint8_t> RecordOne(SDL_GLContext context, SDL_Window* window, int width, int height,
                                    bool interleaved, Blox7EncoderPlanes* planes) {
  StartRecording(width, height, interleaved, 30);
  DrawPattern(kWindowWidth, kWindowHeight);
  blox7::window::FeedGlCapture(context, window);
  const bool got = WaitForFrames(context, window, 1);
  StopRecording();
  blox7::window::FeedGlCapture(context, window);
  std::lock_guard<std::mutex> lock(g_recorder.mutex);
  *planes = g_recorder.planes;
  if (!got) return {};
  return g_recorder.last;
}

struct Snapshot {
  GLint ints[16] = {};
  GLint viewport[4] = {};
  GLboolean mask[4] = {};
  GLboolean enabled[9] = {};
};

bool g_srgb_control = false;

Snapshot Take() {
  Snapshot s;
  const GLenum queries[] = {GL_READ_FRAMEBUFFER_BINDING, GL_DRAW_FRAMEBUFFER_BINDING, GL_PIXEL_PACK_BUFFER_BINDING,
                            GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_ROWS, GL_PACK_SKIP_PIXELS,
                            GL_CURRENT_PROGRAM, GL_VERTEX_ARRAY_BINDING, GL_ACTIVE_TEXTURE, GL_ARRAY_BUFFER_BINDING,
                            GL_TEXTURE_BINDING_2D};
  for (std::size_t i = 0; i < sizeof(queries) / sizeof(queries[0]); ++i) glGetIntegerv(queries[i], &s.ints[i]);
  GLint active = 0;
  glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
  glActiveTexture(GL_TEXTURE0);
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &s.ints[12]);
  glGetIntegerv(GL_SAMPLER_BINDING, &s.ints[13]);
  glActiveTexture(static_cast<GLenum>(active));
  glGetIntegerv(GL_VIEWPORT, s.viewport);
  glGetBooleanv(GL_COLOR_WRITEMASK, s.mask);
  const GLenum caps[] = {GL_SCISSOR_TEST, GL_BLEND, GL_DEPTH_TEST, GL_STENCIL_TEST, GL_CULL_FACE, GL_RASTERIZER_DISCARD,
                         GL_DITHER};
  for (std::size_t i = 0; i < sizeof(caps) / sizeof(caps[0]); ++i) s.enabled[i] = glIsEnabled(caps[i]);
  if (g_srgb_control) s.enabled[7] = glIsEnabled(0x8DB9);
  return s;
}

bool Same(const Snapshot& a, const Snapshot& b) {
  return std::memcmp(a.ints, b.ints, sizeof(a.ints)) == 0 &&
         std::memcmp(a.viewport, b.viewport, sizeof(a.viewport)) == 0 &&
         std::memcmp(a.mask, b.mask, sizeof(a.mask)) == 0 && std::memcmp(a.enabled, b.enabled, sizeof(a.enabled)) == 0;
}

GLuint TrivialProgram() {
  const char* vs = "#version 300 es\nvoid main() { gl_Position = vec4(0.0); }\n";
  const char* fs = "#version 300 es\nprecision mediump float;\nout vec4 c;\nvoid main() { c = vec4(1.0); }\n";
  const GLuint v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER);
  glShaderSource(v, 1, &vs, nullptr);
  glShaderSource(f, 1, &fs, nullptr);
  glCompileShader(v);
  glCompileShader(f);
  const GLuint p = glCreateProgram();
  glAttachShader(p, v);
  glAttachShader(p, f);
  glLinkProgram(p);
  return p;
}

SDL_EGLAttrib* SDLCALL TestPlatformAttributes(void*) {
  const bool warp = getenv("BLOX7_TEST_ANGLE_WARP") != nullptr;
  const bool level_10_0 = getenv("BLOX7_TEST_ANGLE_FL10_0") != nullptr;
  auto* a = static_cast<SDL_EGLAttrib*>(SDL_malloc(sizeof(SDL_EGLAttrib) * 15));
  if (a == nullptr) return nullptr;
  int n = 0;
  a[n++] = kAnglePresentPath;
  a[n++] = kAnglePresentFast;
  a[n++] = kAnglePlatformType;
  a[n++] = kAngleTypeD3D11;
  a[n++] = kAngleDeviceType;
  a[n++] = warp ? 0x320B : kAngleDeviceHardware;
  if (level_10_0) {
    a[n++] = 0x3204;
    a[n++] = 10;
    a[n++] = 0x3205;
    a[n++] = 0;
  }
  a[n++] = kAngleFeaturesEnabled;
  a[n++] = reinterpret_cast<SDL_EGLAttrib>(g_angle_features);
  a[n++] = kAngleNone;
  return a;
}

}  // namespace

#ifdef GLCAPTUREFEED_FORCE_SRGB
extern "C" __attribute__((visibility("default"))) int blox7_gl_window_srgb() { return 1; }
#endif

bool FeedSeesForcedSrgb() {
#ifdef GLCAPTUREFEED_FORCE_SRGB
  return dlsym(RTLD_DEFAULT, "blox7_gl_window_srgb") == reinterpret_cast<void*>(&blox7_gl_window_srgb);
#else
  return false;
#endif
}

extern "C" __attribute__((visibility("default"))) std::uint64_t blox7_media_encoder_state() {
  return g_recorder.state.load();
}

extern "C" __attribute__((visibility("default"))) int blox7_media_encoder_acquire_target(Blox7EncoderTarget* target) {
  std::lock_guard<std::mutex> lock(g_recorder.mutex);
  *target = Blox7EncoderTarget{};
  target->generation = g_recorder.generation;
  if (!g_recorder.active) return 0;
  ++g_recorder.acquired;
  target->window = &kWindowTag;
  target->width = g_recorder.planes.width;
  target->height = g_recorder.planes.height;
  target->frame_rate = g_recorder.frame_rate;
  return 1;
}

extern "C" __attribute__((visibility("default"))) const Blox7EncoderSurface* blox7_media_encoder_surface(
    const void* window) {
  return window == &kWindowTag ? &kOps : nullptr;
}

int main(int argc, char** argv) {
  const char* bin = argc > 1 ? argv[1] : nullptr;
  const char* srgb_choice = getenv("BLOX7_TEST_SRGB_WINDOW");
  const bool srgb_window = srgb_choice != nullptr && std::strcmp(srgb_choice, "1") == 0;
  if (bin != nullptr) angle_before_init(bin);
  if (!SDL_Init(SDL_INIT_VIDEO)) {
    std::printf("SDL_Init failed: %s\n", SDL_GetError());
    return 2;
  }
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
  if (srgb_window) SDL_GL_SetAttribute(SDL_GL_FRAMEBUFFER_SRGB_CAPABLE, 1);
  const char* msaa = getenv("BLOX7_TEST_MSAA_WINDOW");
  if (msaa != nullptr) {
    SDL_GL_SetAttribute(SDL_GL_MULTISAMPLEBUFFERS, 1);
    SDL_GL_SetAttribute(SDL_GL_MULTISAMPLESAMPLES, std::atoi(msaa));
  }
  if (bin != nullptr) {
    angle_after_init();
    SDL_EGL_SetAttributeCallbacks(TestPlatformAttributes, nullptr, nullptr, nullptr);
  }
  SDL_Window* window =
      SDL_CreateWindow("glcapturefeed", kWindowWidth, kWindowHeight, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
  if (window == nullptr) {
    std::printf("SDL_CreateWindow failed: %s\n", SDL_GetError());
    return 2;
  }
  SDL_GLContext context = SDL_GL_CreateContext(window);
  if (context == nullptr) {
    std::printf("no OpenGL ES 3.0 context: %s\n", SDL_GetError());
    return 2;
  }
  SDL_GL_MakeCurrent(window, context);
  SDL_GL_SetSwapInterval(0);
  int pixel_width = 0, pixel_height = 0;
  SDL_GetWindowSizeInPixels(window, &pixel_width, &pixel_height);
  const auto window_srgb = reinterpret_cast<int (*)()>(dlsym(RTLD_DEFAULT, "blox7_gl_window_srgb"));
  GLint window_samples = 0;
  glGetIntegerv(GL_SAMPLES, &window_samples);
  std::printf("%s | %s | window %dx%d, %d samples, sRGB window %s\n",
              reinterpret_cast<const char*>(glGetString(GL_VERSION)),
              reinterpret_cast<const char*>(glGetString(GL_RENDERER)), pixel_width, pixel_height, window_samples,
              window_srgb == nullptr ? "unknown" : window_srgb() != 0 ? "yes" : "no");
  if (msaa != nullptr && window_samples <= 1) {
    std::printf("the driver did not make the window multisampled, nothing to check\n");
    std::printf("ALL PASS\n");
    return 0;
  }
  if (pixel_width != kWindowWidth || pixel_height != kWindowHeight) {
    std::printf("the window is %dx%d, not %dx%d\n", pixel_width, pixel_height, kWindowWidth, kWindowHeight);
    return 2;
  }
  const char* extensions = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
  g_srgb_control = extensions != nullptr && std::strstr(extensions, "GL_EXT_sRGB_write_control") != nullptr;
#ifdef GLCAPTUREFEED_FORCE_SRGB
  std::printf("the feed is told the window is sRGB, sRGB write control %s\n", g_srgb_control ? "listed" : "not listed");
  Expect(FeedSeesForcedSrgb(), "the feed looks up the forced sRGB answer");
  if (!g_srgb_control) {
    std::printf("ALL PASS\n");
    return 0;
  }
#endif
  if (srgb_window && (window_srgb == nullptr || window_srgb() == 0)) {
    std::printf("the driver did not make the window sRGB, nothing to check\n");
    std::printf("ALL PASS\n");
    return 0;
  }

  DrawPattern(kWindowWidth, kWindowHeight);
  const std::vector<std::uint8_t> rgba = PatternTopDown(kWindowWidth, kWindowHeight);
  if (window_samples <= 1)
    Expect(WindowDifference(rgba, kWindowWidth, kWindowHeight) == 0, "the window holds the pattern");
  while (glGetError() != GL_NO_ERROR) {
  }

  Blox7EncoderPlanes planes{};
  std::vector<std::uint8_t> frame = RecordOne(context, window, kWindowWidth, kWindowHeight, true, &planes);
  Expect(!frame.empty(), "an nv12 recording at the window size delivers a frame");
  if (!frame.empty()) {
    const int worst = CompareExact(frame, planes, rgba, kWindowWidth);
    std::printf("      nv12 1270x714 (stride %d): largest difference to the reference %d\n", planes.luma_stride, worst);
    Expect(worst <= 1, "nv12 matches the bt.709 limited range reference within 1 on every sample");
  }
  {
    std::lock_guard<std::mutex> lock(g_recorder.mutex);
    Expect(g_recorder.acquired == 1 && g_recorder.released == 1, "the recording holds its window once and lets it go");
    Expect(g_recorder.queued.size() == g_recorder.submitted.size(), "every queued frame was submitted or dropped");
  }

  frame = RecordOne(context, window, kWindowWidth, kWindowHeight, false, &planes);
  Expect(!frame.empty(), "an i420 recording at the window size delivers a frame");
  if (!frame.empty()) {
    const int worst = CompareExact(frame, planes, rgba, kWindowWidth);
    std::printf("      i420 1270x714 (strides %d/%d): largest difference %d\n", planes.luma_stride,
                planes.chroma_stride, worst);
    Expect(worst <= 1, "i420 matches the reference within 1 on every sample");
  }

  const struct {
    int width, height;
    bool interleaved;
  } sizes[] = {{640, 360, false}, {512, 512, true}, {1000, 562, false}, {1000, 562, true}, {1920, 1080, true}};
  for (const auto& size : sizes) {
    frame = RecordOne(context, window, size.width, size.height, size.interleaved, &planes);
    const std::string name = std::to_string(size.width) + "x" + std::to_string(size.height) +
                             (size.interleaved ? " nv12" : " i420");
    Expect(!frame.empty(), "a " + name + " recording delivers a frame");
    if (frame.empty()) continue;
    const int worst = CompareCells(frame, planes, rgba);
    std::printf("      %s (strides %d/%d): largest cell difference %d\n", name.c_str(), planes.luma_stride,
                planes.chroma_stride, worst);
    Expect(worst <= 2, "every cell of the " + name + " picture has its color in its place");
  }

  frame = RecordOne(context, window, 512, 512, true, &planes);
  if (!frame.empty()) {
    const Placement place = PlaceIn(planes);
    int top_u = 0, top_v = 0, bottom_u = 0, bottom_v = 0;
    SampleUV(frame, planes, 128, place.top / 4, &top_u, &top_v);
    SampleUV(frame, planes, 128, (place.top + place.height + planes.height) / 4, &bottom_u, &bottom_v);
    const bool black = SampleY(frame, planes, 256, place.top / 2) == 16 &&
                       SampleY(frame, planes, 256, (place.top + place.height + planes.height) / 2) == 16 &&
                       top_u == 128 && top_v == 128 && bottom_u == 128 && bottom_v == 128;
    Expect(black, "the bars above and below a letterboxed picture are black");
  }

  StartRecording(kWindowWidth, kWindowHeight, true, 30);
  DrawPattern(kWindowWidth, kWindowHeight);
  blox7::window::FeedGlCapture(context, window);
  GLuint framebuffer = 0, texture = 0, other_texture = 0, pack = 0, vertex_array = 0, sampler = 0;
  glGenTextures(1, &texture);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, texture);
  glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 16, 16);
  glGenFramebuffers(1, &framebuffer);
  glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
  glGenBuffers(1, &pack);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, pack);
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glPixelStorei(GL_PACK_ROW_LENGTH, 3);
  glPixelStorei(GL_PACK_SKIP_ROWS, 1);
  glPixelStorei(GL_PACK_SKIP_PIXELS, 2);
  const GLuint program = TrivialProgram();
  glUseProgram(program);
  glGenVertexArrays(1, &vertex_array);
  glBindVertexArray(vertex_array);
  glGenSamplers(1, &sampler);
  glBindSampler(0, sampler);
  glActiveTexture(GL_TEXTURE3);
  glGenTextures(1, &other_texture);
  glBindTexture(GL_TEXTURE_2D, other_texture);
  glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 4, 4);
  glViewport(1, 2, 3, 4);
  glColorMask(GL_TRUE, GL_FALSE, GL_TRUE, GL_FALSE);
  glEnable(GL_SCISSOR_TEST);
  glEnable(GL_BLEND);
  glEnable(GL_DEPTH_TEST);
  glEnable(GL_STENCIL_TEST);
  glEnable(GL_CULL_FACE);
  glDisable(GL_DITHER);
  if (g_srgb_control) glDisable(0x8DB9);
  while (glGetError() != GL_NO_ERROR) {
  }
  const Snapshot before = Take();
  SleepMs(40);
  glFinish();
  blox7::window::FeedGlCapture(context, window);
  const Snapshot after = Take();
  Expect(Same(before, after), "a capture leaves every binding, pack setting, mask and enable as it found them");
  Expect(glGetError() == GL_NO_ERROR, "a capture leaves no GL error behind for Roblox's frame check");
  {
    std::lock_guard<std::mutex> lock(g_recorder.mutex);
    Expect(g_recorder.queued.size() == 2, "a capture runs with someone else's state bound");
  }
  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_BLEND);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_STENCIL_TEST);
  glDisable(GL_CULL_FACE);
  glEnable(GL_DITHER);
  if (g_srgb_control) glEnable(0x8DB9);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glBindTexture(GL_TEXTURE_2D, 0);
  glActiveTexture(GL_TEXTURE0);
  glBindSampler(0, 0);
  glBindVertexArray(0);
  glUseProgram(0);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
  glPixelStorei(GL_PACK_ALIGNMENT, 4);
  glPixelStorei(GL_PACK_ROW_LENGTH, 0);
  glPixelStorei(GL_PACK_SKIP_ROWS, 0);
  glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);

  std::size_t queued_before = 0;
  {
    std::lock_guard<std::mutex> lock(g_recorder.mutex);
    queued_before = g_recorder.queued.size();
  }
  blox7::window::FeedGlCapture(context, window);
  blox7::window::FeedGlCapture(context, window);
  {
    std::lock_guard<std::mutex> lock(g_recorder.mutex);
    Expect(g_recorder.queued.size() == queued_before, "frames closer than the frame rate are not captured again");
  }

  const GLuint doomed = TrivialProgram();
  glUseProgram(doomed);
  glDeleteProgram(doomed);
  while (glGetError() != GL_NO_ERROR) {
  }
  SleepMs(40);
  blox7::window::FeedGlCapture(context, window);
  GLint current = 0, doomed_deleted = GL_FALSE;
  glGetIntegerv(GL_CURRENT_PROGRAM, &current);
  glGetProgramiv(doomed, GL_DELETE_STATUS, &doomed_deleted);
  {
    std::lock_guard<std::mutex> lock(g_recorder.mutex);
    Expect(g_recorder.queued.size() == queued_before && current == static_cast<GLint>(doomed) &&
               doomed_deleted == GL_TRUE && glGetError() == GL_NO_ERROR,
           "a frame is skipped while the current program waits to be deleted, and that program stays usable");
  }
  glUseProgram(0);
  blox7::window::FeedGlCapture(context, window);
  {
    std::lock_guard<std::mutex> lock(g_recorder.mutex);
    Expect(g_recorder.queued.size() == queued_before + 1 && glGetError() == GL_NO_ERROR,
           "the next frame is recorded once that program is gone");
  }

  double total = 0, worst = 0;
  int captured = 0;
  for (int i = 0; i < 90; ++i) {
    DrawPattern(kWindowWidth, kWindowHeight);
    SDL_GL_SwapWindow(window);
    SleepMs(34);
    const double start = NowMs();
    blox7::window::FeedGlCapture(context, window);
    const double spent = NowMs() - start;
    total += spent;
    worst = std::max(worst, spent);
    ++captured;
  }
  std::printf("      render thread cost per recorded 1270x714 frame: %.3f ms on average, %.3f ms at most\n",
              total / captured, worst);
  Expect(total / captured < 3.0, "a recorded frame costs the render thread under 3 ms on average");
  StopRecording();
  blox7::window::FeedGlCapture(context, window);
  {
    std::lock_guard<std::mutex> lock(g_recorder.mutex);
    Expect(g_recorder.released == 1, "stopping lets the window go once");
    Expect(g_recorder.queued.size() == g_recorder.submitted.size(),
           "every queued frame was submitted or dropped when the recording stopped");
    std::printf("      %zu frames queued, %d dropped\n", g_recorder.queued.size(), g_recorder.dropped);
    Expect(g_recorder.dropped * 10 <= static_cast<int>(g_recorder.queued.size()),
           "at most one frame in ten is dropped");
    bool rising = true;
    for (std::size_t i = 1; i < g_recorder.queued.size(); ++i)
      rising = rising && g_recorder.queued[i] > g_recorder.queued[i - 1];
    Expect(rising && g_recorder.submitted == g_recorder.queued, "frames reach the encoder in order with rising times");
  }

  StartRecording(kWindowWidth, kWindowHeight, true, 60);
  g_recorder.slow_ms.store(45);
  DrawPattern(kWindowWidth, kWindowHeight);
  const double begin_start = NowMs();
  blox7::window::FeedGlCapture(context, window);
  const double begin_ms = NowMs() - begin_start;
  SDL_GL_SwapWindow(window);
  double slow_worst = 0;
  const double slow_start = NowMs();
  while (NowMs() - slow_start < 1000.0) {
    glGetError();
    DrawPattern(kWindowWidth, kWindowHeight);
    const double start = NowMs();
    blox7::window::FeedGlCapture(context, window);
    slow_worst = std::max(slow_worst, NowMs() - start);
    SDL_GL_SwapWindow(window);
    SpinUntil(start + 1000.0 / 120.0);
  }
  StopRecording();
  blox7::window::FeedGlCapture(context, window);
  g_recorder.slow_ms.store(0);
  {
    std::lock_guard<std::mutex> lock(g_recorder.mutex);
    std::printf("      starting a recording: %.3f ms once\n", begin_ms);
    std::printf("      with an encoder taking 45 ms a frame: %zu frames queued, longest render thread call %.3f ms\n",
                g_recorder.queued.size(), slow_worst);
    Expect(slow_worst < 5.0, "a slow encoder never holds up the render thread");
    Expect(g_recorder.queued.size() == g_recorder.submitted.size() && g_recorder.released == 1,
           "a slow encoder still gets every queued frame before the recording ends");
  }

  StartRecording(kWindowWidth, kWindowHeight, true, 30);
  const double pacing_start = NowMs();
  while (NowMs() - pacing_start < 2000.0) {
    glGetError();
    DrawPattern(kWindowWidth, kWindowHeight);
    const double start = NowMs();
    blox7::window::FeedGlCapture(context, window);
    SDL_GL_SwapWindow(window);
    SpinUntil(start + 1000.0 / 144.0);
  }
  StopRecording();
  blox7::window::FeedGlCapture(context, window);
  {
    std::lock_guard<std::mutex> lock(g_recorder.mutex);
    const std::vector<std::int64_t>& times = g_recorder.queued;
    const double span = times.size() > 1 ? static_cast<double>(times.back() - times.front()) : 0;
    const double rate = span > 0 ? (times.size() - 1) * 1e6 / span : 0;
    std::printf("      a 144 fps game recorded at 30 fps: %zu frames, %.2f fps\n", times.size(), rate);
    Expect(rate > 29.4 && rate < 30.6, "a game faster than the recording is recorded at the recording's frame rate");
  }

  while (glGetError() != GL_NO_ERROR) {
  }
  const Snapshot idle_before = Take();
  const double idle_start = NowMs();
  for (int i = 0; i < 1000000; ++i) blox7::window::FeedGlCapture(context, window);
  const double idle_ns = (NowMs() - idle_start) * 1e6 / 1000000.0;
  std::printf("      a frame with nothing recording costs %.1f ns\n", idle_ns);
  Expect(idle_ns < 200.0, "a frame with nothing recording costs under 200 ns");
  Expect(Same(idle_before, Take()) && glGetError() == GL_NO_ERROR,
         "with nothing recording the feed touches no GL state");

  blox7::window::StopGlCapture();
  SDL_GL_DestroyContext(context);
  SDL_DestroyWindow(window);
  SDL_Quit();
  std::printf("%s\n", g_failures == 0 ? "ALL PASS" : "FAILURES");
  return g_failures == 0 ? 0 : 1;
}
