#include "window/gl_capture_feed.h"

#include <GLES3/gl3.h>
#include <SDL3/SDL.h>
#include <dlfcn.h>
#include <pthread.h>
#include <time.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>

#include "blox7/media/encoder_surface.h"

namespace blox7::window {
namespace {

constexpr GLenum kFramebufferSrgb = 0x8DB9;
constexpr GLenum kCompletionStatus = 0x91B1;
constexpr int kRing = 4;
constexpr int kQueue = 16;

constexpr char kVertexShader[] = R"(#version 300 es
void main() {
  vec2 corner = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
  gl_Position = vec4(corner * 2.0 - 1.0, 0.0, 1.0);
}
)";

constexpr char kFragmentShader[] = R"(#version 300 es
precision highp float;
precision highp int;
uniform highp sampler2D image;
uniform ivec4 content;
uniform ivec4 shape;
uniform int pass;
out vec4 color;
const vec3 kLuma = vec3(0.2126, 0.7152, 0.0722) * (219.0 / 255.0);
const vec3 kBlue = vec3(-0.1145721, -0.3854279, 0.5) * (224.0 / 255.0);
const vec3 kRed = vec3(0.5, -0.4541529, -0.0458471) * (224.0 / 255.0);
vec3 Pixel(ivec2 at, ivec4 area) {
  at -= area.xy;
  if (uint(at.x) >= uint(area.z) || uint(at.y) >= uint(area.w)) return vec3(0.0);
  return texelFetch(image, ivec2(at.x, area.w - 1 - at.y), 0).rgb;
}
float Luma(int x, int y) { return 16.0 / 255.0 + dot(kLuma, Pixel(ivec2(x, y), content)); }
vec2 Chroma(int x, int y) {
  vec3 mean = Pixel(ivec2(x, y), content / 2);
  return vec2(dot(kBlue, mean), dot(kRed, mean)) + 128.0 / 255.0;
}
void main() {
  ivec2 at = ivec2(gl_FragCoord.xy);
  if (pass == 0) {
    int x = at.x * 4;
    color = vec4(Luma(x, at.y), Luma(x + 1, at.y), Luma(x + 2, at.y), Luma(x + 3, at.y));
  } else if (pass == 1) {
    int x = at.x * 2;
    int row = at.y - shape.y;
    color = vec4(Chroma(x, row), Chroma(x + 1, row));
  } else {
    int offset = (at.y - shape.y) * shape.z + at.x * 4;
    int plane_bytes = shape.w * (shape.y / 2);
    int plane = offset >= plane_bytes ? 1 : 0;
    offset -= plane * plane_bytes;
    int row = offset / shape.w;
    int column = offset - row * shape.w;
    vec2 a = Chroma(column, row), b = Chroma(column + 1, row), c = Chroma(column + 2, row), d = Chroma(column + 3, row);
    color = plane == 0 ? vec4(a.x, b.x, c.x, d.x) : vec4(a.y, b.y, c.y, d.y);
  }
}
)";

struct Gl {
  decltype(&::glAttachShader) AttachShader = nullptr;
  decltype(&::glBindBuffer) BindBuffer = nullptr;
  decltype(&::glBindFramebuffer) BindFramebuffer = nullptr;
  decltype(&::glBindTexture) BindTexture = nullptr;
  decltype(&::glBindVertexArray) BindVertexArray = nullptr;
  decltype(&::glBlitFramebuffer) BlitFramebuffer = nullptr;
  decltype(&::glBufferData) BufferData = nullptr;
  decltype(&::glCheckFramebufferStatus) CheckFramebufferStatus = nullptr;
  decltype(&::glClientWaitSync) ClientWaitSync = nullptr;
  decltype(&::glColorMask) ColorMask = nullptr;
  decltype(&::glCompileShader) CompileShader = nullptr;
  decltype(&::glCreateProgram) CreateProgram = nullptr;
  decltype(&::glCreateShader) CreateShader = nullptr;
  decltype(&::glDeleteBuffers) DeleteBuffers = nullptr;
  decltype(&::glDeleteFramebuffers) DeleteFramebuffers = nullptr;
  decltype(&::glDeleteProgram) DeleteProgram = nullptr;
  decltype(&::glDeleteShader) DeleteShader = nullptr;
  decltype(&::glDeleteSync) DeleteSync = nullptr;
  decltype(&::glDeleteTextures) DeleteTextures = nullptr;
  decltype(&::glDeleteVertexArrays) DeleteVertexArrays = nullptr;
  decltype(&::glDisable) Disable = nullptr;
  decltype(&::glDrawArrays) DrawArrays = nullptr;
  decltype(&::glEnable) Enable = nullptr;
  decltype(&::glFenceSync) FenceSync = nullptr;
  decltype(&::glFramebufferTexture2D) FramebufferTexture2D = nullptr;
  decltype(&::glGenBuffers) GenBuffers = nullptr;
  decltype(&::glGenFramebuffers) GenFramebuffers = nullptr;
  decltype(&::glGenTextures) GenTextures = nullptr;
  decltype(&::glGenVertexArrays) GenVertexArrays = nullptr;
  decltype(&::glGetBooleanv) GetBooleanv = nullptr;
  decltype(&::glGetBufferParameteriv) GetBufferParameteriv = nullptr;
  decltype(&::glGetIntegerv) GetIntegerv = nullptr;
  decltype(&::glGetProgramiv) GetProgramiv = nullptr;
  decltype(&::glGetString) GetString = nullptr;
  decltype(&::glGetUniformLocation) GetUniformLocation = nullptr;
  decltype(&::glIsEnabled) IsEnabled = nullptr;
  decltype(&::glLinkProgram) LinkProgram = nullptr;
  decltype(&::glMapBufferRange) MapBufferRange = nullptr;
  decltype(&::glPixelStorei) PixelStorei = nullptr;
  decltype(&::glReadPixels) ReadPixels = nullptr;
  decltype(&::glShaderSource) ShaderSource = nullptr;
  decltype(&::glTexParameteri) TexParameteri = nullptr;
  decltype(&::glTexStorage2D) TexStorage2D = nullptr;
  decltype(&::glUniform1i) Uniform1i = nullptr;
  decltype(&::glUniform4i) Uniform4i = nullptr;
  decltype(&::glUnmapBuffer) UnmapBuffer = nullptr;
  decltype(&::glUseProgram) UseProgram = nullptr;
  decltype(&::glViewport) Viewport = nullptr;
};

template <typename T>
bool Bind(T* slot, const char* name) {
  *slot = reinterpret_cast<T>(SDL_GL_GetProcAddress(name));
  return *slot != nullptr;
}

bool LoadGl(Gl* gl) {
  bool ok = Bind(&gl->AttachShader, "glAttachShader");
  ok = Bind(&gl->BindBuffer, "glBindBuffer") && ok;
  ok = Bind(&gl->BindFramebuffer, "glBindFramebuffer") && ok;
  ok = Bind(&gl->BindTexture, "glBindTexture") && ok;
  ok = Bind(&gl->BindVertexArray, "glBindVertexArray") && ok;
  ok = Bind(&gl->BlitFramebuffer, "glBlitFramebuffer") && ok;
  ok = Bind(&gl->BufferData, "glBufferData") && ok;
  ok = Bind(&gl->CheckFramebufferStatus, "glCheckFramebufferStatus") && ok;
  ok = Bind(&gl->ClientWaitSync, "glClientWaitSync") && ok;
  ok = Bind(&gl->ColorMask, "glColorMask") && ok;
  ok = Bind(&gl->CompileShader, "glCompileShader") && ok;
  ok = Bind(&gl->CreateProgram, "glCreateProgram") && ok;
  ok = Bind(&gl->CreateShader, "glCreateShader") && ok;
  ok = Bind(&gl->DeleteBuffers, "glDeleteBuffers") && ok;
  ok = Bind(&gl->DeleteFramebuffers, "glDeleteFramebuffers") && ok;
  ok = Bind(&gl->DeleteProgram, "glDeleteProgram") && ok;
  ok = Bind(&gl->DeleteShader, "glDeleteShader") && ok;
  ok = Bind(&gl->DeleteSync, "glDeleteSync") && ok;
  ok = Bind(&gl->DeleteTextures, "glDeleteTextures") && ok;
  ok = Bind(&gl->DeleteVertexArrays, "glDeleteVertexArrays") && ok;
  ok = Bind(&gl->Disable, "glDisable") && ok;
  ok = Bind(&gl->DrawArrays, "glDrawArrays") && ok;
  ok = Bind(&gl->Enable, "glEnable") && ok;
  ok = Bind(&gl->FenceSync, "glFenceSync") && ok;
  ok = Bind(&gl->FramebufferTexture2D, "glFramebufferTexture2D") && ok;
  ok = Bind(&gl->GenBuffers, "glGenBuffers") && ok;
  ok = Bind(&gl->GenFramebuffers, "glGenFramebuffers") && ok;
  ok = Bind(&gl->GenTextures, "glGenTextures") && ok;
  ok = Bind(&gl->GenVertexArrays, "glGenVertexArrays") && ok;
  ok = Bind(&gl->GetBooleanv, "glGetBooleanv") && ok;
  ok = Bind(&gl->GetBufferParameteriv, "glGetBufferParameteriv") && ok;
  ok = Bind(&gl->GetIntegerv, "glGetIntegerv") && ok;
  ok = Bind(&gl->GetProgramiv, "glGetProgramiv") && ok;
  ok = Bind(&gl->GetString, "glGetString") && ok;
  ok = Bind(&gl->GetUniformLocation, "glGetUniformLocation") && ok;
  ok = Bind(&gl->IsEnabled, "glIsEnabled") && ok;
  ok = Bind(&gl->LinkProgram, "glLinkProgram") && ok;
  ok = Bind(&gl->MapBufferRange, "glMapBufferRange") && ok;
  ok = Bind(&gl->PixelStorei, "glPixelStorei") && ok;
  ok = Bind(&gl->ReadPixels, "glReadPixels") && ok;
  ok = Bind(&gl->ShaderSource, "glShaderSource") && ok;
  ok = Bind(&gl->TexParameteri, "glTexParameteri") && ok;
  ok = Bind(&gl->TexStorage2D, "glTexStorage2D") && ok;
  ok = Bind(&gl->Uniform1i, "glUniform1i") && ok;
  ok = Bind(&gl->Uniform4i, "glUniform4i") && ok;
  ok = Bind(&gl->UnmapBuffer, "glUnmapBuffer") && ok;
  ok = Bind(&gl->UseProgram, "glUseProgram") && ok;
  ok = Bind(&gl->Viewport, "glViewport") && ok;
  return ok;
}

bool HasExtension(const char* list, const char* name) {
  if (list == nullptr) return false;
  const std::size_t length = std::strlen(name);
  for (const char* at = list; (at = std::strstr(at, name)) != nullptr; at += length) {
    if ((at == list || at[-1] == ' ') && (at[length] == ' ' || at[length] == '\0')) return true;
  }
  return false;
}

GLenum ResolveFormat(const int* window) {
  if (window == nullptr) return 0;
  const int red = window[0], green = window[1], blue = window[2], alpha = window[3];
  if (window[4] == GL_SRGB) return red == 8 && green == 8 && blue == 8 && alpha == 8 ? GL_SRGB8_ALPHA8 : 0;
  if (red == 8 && green == 8 && blue == 8) return alpha == 8 ? GL_RGBA8 : alpha == 0 ? GL_RGB8 : 0;
  if (red == 5 && green == 6 && blue == 5 && alpha == 0) return GL_RGB565;
  if (red == 10 && green == 10 && blue == 10 && alpha == 2) return GL_RGB10_A2;
  if (red == 5 && green == 5 && blue == 5 && alpha == 1) return GL_RGB5_A1;
  if (red == 4 && green == 4 && blue == 4 && alpha == 4) return GL_RGBA4;
  return 0;
}

std::int64_t MonotonicUs() {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return static_cast<std::int64_t>(now.tv_sec) * 1000000 + now.tv_nsec / 1000;
}

Blox7EncoderState StateFunction() {
  static std::atomic<Blox7EncoderState> state{nullptr};
  static std::atomic<unsigned> tries{0};
  Blox7EncoderState found = state.load(std::memory_order_acquire);
  if (found == nullptr && (tries.fetch_add(1, std::memory_order_relaxed) & 255) == 0) {
    found = reinterpret_cast<Blox7EncoderState>(dlsym(RTLD_DEFAULT, BLOX7_ENCODER_STATE_SYMBOL));
    if (found != nullptr) state.store(found, std::memory_order_release);
  }
  return found;
}

class Copier {
 public:
  void Push(const Blox7EncoderSurface* ops, const void* window, const void* data, std::int64_t time_us, int slot) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (!started_ && !Start()) {
      space_.wait(lock, [this] { return count_ == 0 && !busy_; });
      lock.unlock();
      ops->submit_planes(window, data, time_us);
      if (slot >= 0) done_.fetch_or(1u << slot, std::memory_order_release);
      return;
    }
    space_.wait(lock, [this] { return count_ < kQueue; });
    jobs_[(head_ + count_) % kQueue] = {ops, window, data, time_us, slot};
    ++count_;
    lock.unlock();
    wake_.notify_one();
  }

  unsigned TakeDone() { return done_.exchange(0, std::memory_order_acquire); }

  void Drain() {
    std::unique_lock<std::mutex> lock(mutex_);
    space_.wait(lock, [this] { return count_ == 0 && !busy_; });
  }

  void Quit() {
    std::unique_lock<std::mutex> lock(mutex_);
    if (!started_) return;
    quit_ = true;
    lock.unlock();
    wake_.notify_one();
    pthread_join(thread_, nullptr);
    lock.lock();
    started_ = false;
    quit_ = false;
  }

 private:
  bool Start() {
    started_ = pthread_create(&thread_, nullptr, &Copier::Entry, this) == 0;
    return started_;
  }

  static void* Entry(void* copier) {
    static_cast<Copier*>(copier)->Loop();
    return nullptr;
  }

  struct Job {
    const Blox7EncoderSurface* ops;
    const void* window;
    const void* data;
    std::int64_t time_us;
    int slot;
  };

  void Loop() {
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
      wake_.wait(lock, [this] { return count_ > 0 || quit_; });
      if (count_ == 0) return;
      const Job job = jobs_[head_];
      head_ = (head_ + 1) % kQueue;
      --count_;
      busy_ = true;
      lock.unlock();
      job.ops->submit_planes(job.window, job.data, job.time_us);
      if (job.slot >= 0) done_.fetch_or(1u << job.slot, std::memory_order_release);
      lock.lock();
      busy_ = false;
      space_.notify_all();
    }
  }

  std::mutex mutex_;
  std::condition_variable wake_;
  std::condition_variable space_;
  std::array<Job, kQueue> jobs_{};
  int head_ = 0;
  int count_ = 0;
  bool busy_ = false;
  bool quit_ = false;
  std::atomic<unsigned> done_{0};
  pthread_t thread_{};
  bool started_ = false;
};

enum class SlotState { kFree, kPending, kCopying };

struct Slot {
  GLuint buffer = 0;
  GLsync fence = nullptr;
  std::int64_t time_us = 0;
  SlotState state = SlotState::kFree;
};

enum class Build { kNone, kBuilding, kReady, kFailed };

enum class Shot { kQueued, kBusy, kFailed, kBroken };

class PackBinding {
 public:
  explicit PackBinding(const Gl& gl) : gl_(gl) {}
  PackBinding(const PackBinding&) = delete;
  PackBinding& operator=(const PackBinding&) = delete;
  ~PackBinding() {
    if (saved_ >= 0) gl_.BindBuffer(GL_PIXEL_PACK_BUFFER, static_cast<GLuint>(saved_));
  }
  void Bind(GLuint buffer) {
    if (saved_ < 0) gl_.GetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &saved_);
    gl_.BindBuffer(GL_PIXEL_PACK_BUFFER, buffer);
  }

 private:
  const Gl& gl_;
  GLint saved_ = -1;
};

struct Saved {
  GLint read_framebuffer = 0, draw_framebuffer = 0;
  GLint row_length = 0, skip_rows = 0, skip_pixels = 0;
  GLint program = 0, vertex_array = 0, active_texture = GL_TEXTURE0, texture = 0;
  GLint viewport[4] = {};
  GLboolean color_mask[4] = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
  GLboolean scissor = GL_FALSE, blend = GL_FALSE, cull = GL_FALSE, discard = GL_FALSE, srgb = GL_FALSE;
};

class Feed {
 public:
  void Run(const void* context, SDL_Window* window);
  void Stop();

  std::atomic<std::uint64_t> seen{0};
  std::atomic<bool> recording{false};
  std::mutex mutex;

 private:
  bool LoadContext(const void* context);
  GLuint Shader(GLenum kind, const char* source);
  void StartBuild();
  bool Built();
  bool Start();
  void DropWaiting();
  bool Begin(const Blox7EncoderTarget& target);
  bool Prepare();
  bool MakeBuffer(Slot* slot, PackBinding* pack);
  void Finish(bool context_alive);
  void Unmap(unsigned copied, PackBinding* pack);
  void Collect(PackBinding* pack);
  Shot Capture(int width, int height, std::int64_t now_us, PackBinding* pack);
  Shot Render(Slot* slot, int width, int height, GLsizei content_width, GLsizei content_height, const Saved& saved,
              PackBinding* pack);
  bool Ready(GLuint* texture, GLuint* framebuffer, GLsizei width, GLsizei height, GLenum format);
  bool Save(Saved* saved);
  void Restore(const Saved& saved);
  void Release(GLuint* texture, GLuint* framebuffer);
  void Forget(bool delete_objects);
  void ForgetContext();
  void Warn(const char* problem);
  int FreeSlot() const;
  bool WindowSrgb() const { return window_srgb_ != nullptr && window_srgb_() != 0; }

  Gl gl_;
  bool gl_loaded_ = false;
  bool gl_ok_ = false;
  bool resolved_ = false;
  Blox7EncoderTargetAcquire target_ = nullptr;
  Blox7EncoderSurfaceLookup surfaces_ = nullptr;
  int (*window_srgb_)() = nullptr;
  const int* (*window_format_)() = nullptr;
  const void* context_ = nullptr;
  Build build_ = Build::kNone;
  bool parallel_ = false;
  GLuint program_ = 0;
  GLuint vertex_array_ = 0;
  GLint image_uniform_ = -1;
  GLint content_uniform_ = -1;
  GLint shape_uniform_ = -1;
  GLint pass_uniform_ = -1;
  GLint image_unit_ = -1;
  Copier copier_;
  Blox7EncoderTarget waiting_{};
  const Blox7EncoderSurface* ops_ = nullptr;
  const void* window_ = nullptr;
  Blox7EncoderPlanes planes_{};
  std::size_t frame_bytes_ = 0;
  GLint largest_ = 0;
  GLsizei target_width_ = 0;
  GLsizei target_height_ = 0;
  bool prepared_ = false;
  bool shape_set_ = false;
  GLuint target_texture_ = 0, target_framebuffer_ = 0;
  GLuint image_texture_ = 0, image_framebuffer_ = 0;
  GLuint half_texture_ = 0, half_framebuffer_ = 0;
  GLsizei image_width_ = 0, image_height_ = 0;
  bool image_ok_ = false;
  GLuint resolve_texture_ = 0, resolve_framebuffer_ = 0;
  GLsizei resolve_width_ = 0, resolve_height_ = 0;
  bool resolve_ok_ = false;
  bool multisampled_ = false;
  GLenum resolve_format_ = 0;
  int chroma_pass_ = 1;
  std::array<GLint, 4> content_{-1, -1, -1, -1};
  std::array<Slot, kRing> ring_{};
  std::array<int, kRing> pending_{};
  int pending_count_ = 0;
  int frame_rate_ = 30;
  std::int64_t next_due_us_ = 0;
  std::uint64_t frames_ = 0;
  std::uint64_t dropped_ = 0;
  std::uint64_t skipped_ = 0;
  bool warned_ = false;
};

Feed& TheFeed() {
  static Feed* feed = new Feed;
  return *feed;
}

void Feed::Warn(const char* problem) {
  if (warned_) return;
  warned_ = true;
  std::fprintf(stderr, "  [window] cannot record from the OpenGL ES window: %s\n", problem);
}

bool Feed::Save(Saved* saved) {
  gl_.GetIntegerv(GL_CURRENT_PROGRAM, &saved->program);
  if (saved->program != 0) {
    GLint deleted = GL_FALSE;
    gl_.GetProgramiv(static_cast<GLuint>(saved->program), GL_DELETE_STATUS, &deleted);
    if (deleted == GL_TRUE) return false;
  }
  gl_.GetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &saved->read_framebuffer);
  gl_.GetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &saved->draw_framebuffer);
  gl_.GetIntegerv(GL_PACK_ROW_LENGTH, &saved->row_length);
  gl_.GetIntegerv(GL_PACK_SKIP_ROWS, &saved->skip_rows);
  gl_.GetIntegerv(GL_PACK_SKIP_PIXELS, &saved->skip_pixels);
  gl_.GetIntegerv(GL_VERTEX_ARRAY_BINDING, &saved->vertex_array);
  gl_.GetIntegerv(GL_ACTIVE_TEXTURE, &saved->active_texture);
  gl_.GetIntegerv(GL_TEXTURE_BINDING_2D, &saved->texture);
  gl_.GetIntegerv(GL_VIEWPORT, saved->viewport);
  gl_.GetBooleanv(GL_COLOR_WRITEMASK, saved->color_mask);
  saved->scissor = gl_.IsEnabled(GL_SCISSOR_TEST);
  saved->blend = gl_.IsEnabled(GL_BLEND);
  saved->cull = gl_.IsEnabled(GL_CULL_FACE);
  saved->discard = gl_.IsEnabled(GL_RASTERIZER_DISCARD);
  saved->srgb = WindowSrgb() ? gl_.IsEnabled(kFramebufferSrgb) : GL_FALSE;
  if (saved->row_length != 0) gl_.PixelStorei(GL_PACK_ROW_LENGTH, 0);
  if (saved->skip_rows != 0) gl_.PixelStorei(GL_PACK_SKIP_ROWS, 0);
  if (saved->skip_pixels != 0) gl_.PixelStorei(GL_PACK_SKIP_PIXELS, 0);
  if (saved->scissor) gl_.Disable(GL_SCISSOR_TEST);
  if (saved->blend) gl_.Disable(GL_BLEND);
  if (saved->cull) gl_.Disable(GL_CULL_FACE);
  if (saved->discard) gl_.Disable(GL_RASTERIZER_DISCARD);
  if (!saved->color_mask[0] || !saved->color_mask[1] || !saved->color_mask[2] || !saved->color_mask[3])
    gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  return true;
}

void Feed::Restore(const Saved& saved) {
  if (saved.row_length != 0) gl_.PixelStorei(GL_PACK_ROW_LENGTH, saved.row_length);
  if (saved.skip_rows != 0) gl_.PixelStorei(GL_PACK_SKIP_ROWS, saved.skip_rows);
  if (saved.skip_pixels != 0) gl_.PixelStorei(GL_PACK_SKIP_PIXELS, saved.skip_pixels);
  gl_.BindTexture(GL_TEXTURE_2D, static_cast<GLuint>(saved.texture));
  gl_.BindVertexArray(static_cast<GLuint>(saved.vertex_array));
  gl_.UseProgram(static_cast<GLuint>(saved.program));
  gl_.Viewport(saved.viewport[0], saved.viewport[1], saved.viewport[2], saved.viewport[3]);
  if (!saved.color_mask[0] || !saved.color_mask[1] || !saved.color_mask[2] || !saved.color_mask[3])
    gl_.ColorMask(saved.color_mask[0], saved.color_mask[1], saved.color_mask[2], saved.color_mask[3]);
  gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(saved.read_framebuffer));
  gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(saved.draw_framebuffer));
  if (WindowSrgb()) {
    if (saved.srgb) gl_.Enable(kFramebufferSrgb);
    else gl_.Disable(kFramebufferSrgb);
  }
  if (saved.scissor) gl_.Enable(GL_SCISSOR_TEST);
  if (saved.blend) gl_.Enable(GL_BLEND);
  if (saved.cull) gl_.Enable(GL_CULL_FACE);
  if (saved.discard) gl_.Enable(GL_RASTERIZER_DISCARD);
}

GLuint Feed::Shader(GLenum kind, const char* source) {
  const GLuint shader = gl_.CreateShader(kind);
  if (shader == 0) return 0;
  gl_.ShaderSource(shader, 1, &source, nullptr);
  gl_.CompileShader(shader);
  return shader;
}

void Feed::StartBuild() {
  const auto* extensions = reinterpret_cast<const char*>(gl_.GetString(GL_EXTENSIONS));
  parallel_ = HasExtension(extensions, "GL_KHR_parallel_shader_compile");
  const GLuint vertex = Shader(GL_VERTEX_SHADER, kVertexShader);
  const GLuint fragment = Shader(GL_FRAGMENT_SHADER, kFragmentShader);
  program_ = vertex != 0 && fragment != 0 ? gl_.CreateProgram() : 0;
  if (program_ != 0) {
    gl_.AttachShader(program_, vertex);
    gl_.AttachShader(program_, fragment);
    gl_.LinkProgram(program_);
  }
  if (vertex != 0) gl_.DeleteShader(vertex);
  if (fragment != 0) gl_.DeleteShader(fragment);
  build_ = program_ != 0 ? Build::kBuilding : Build::kFailed;
}

bool Feed::Built() {
  if (build_ != Build::kBuilding) return build_ == Build::kReady;
  if (parallel_) {
    GLint done = GL_FALSE;
    gl_.GetProgramiv(program_, kCompletionStatus, &done);
    if (done != GL_TRUE) return false;
  }
  GLint linked = GL_FALSE;
  gl_.GetProgramiv(program_, GL_LINK_STATUS, &linked);
  if (linked == GL_TRUE) {
    image_uniform_ = gl_.GetUniformLocation(program_, "image");
    content_uniform_ = gl_.GetUniformLocation(program_, "content");
    shape_uniform_ = gl_.GetUniformLocation(program_, "shape");
    pass_uniform_ = gl_.GetUniformLocation(program_, "pass");
    gl_.GenVertexArrays(1, &vertex_array_);
  }
  const bool ready = linked == GL_TRUE && image_uniform_ >= 0 && content_uniform_ >= 0 && shape_uniform_ >= 0 &&
                     pass_uniform_ >= 0 && vertex_array_ != 0;
  if (!ready) {
    if (vertex_array_ != 0) gl_.DeleteVertexArrays(1, &vertex_array_);
    gl_.DeleteProgram(program_);
    program_ = vertex_array_ = 0;
  }
  image_unit_ = -1;
  build_ = ready ? Build::kReady : Build::kFailed;
  return ready;
}

bool Feed::LoadContext(const void* context) {
  if (context_ != context) ForgetContext();
  context_ = context;
  if (!gl_loaded_) {
    gl_ok_ = LoadGl(&gl_);
    gl_loaded_ = true;
  }
  if (!gl_ok_) return false;
  if (build_ == Build::kNone) StartBuild();
  return build_ != Build::kFailed;
}

void Feed::ForgetContext() {
  program_ = 0;
  vertex_array_ = 0;
  build_ = Build::kNone;
  image_unit_ = -1;
  content_ = {-1, -1, -1, -1};
}

void Feed::Release(GLuint* texture, GLuint* framebuffer) {
  if (*framebuffer != 0) gl_.DeleteFramebuffers(1, framebuffer);
  if (*texture != 0) gl_.DeleteTextures(1, texture);
  *texture = *framebuffer = 0;
}

bool Feed::Ready(GLuint* texture, GLuint* framebuffer, GLsizei width, GLsizei height, GLenum format) {
  Release(texture, framebuffer);
  gl_.GenTextures(1, texture);
  gl_.BindTexture(GL_TEXTURE_2D, *texture);
  gl_.TexStorage2D(GL_TEXTURE_2D, 1, format, width, height);
  gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  gl_.GenFramebuffers(1, framebuffer);
  gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, *framebuffer);
  gl_.FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, *texture, 0);
  return gl_.CheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
}

int Feed::FreeSlot() const {
  for (int i = 0; i < kRing; ++i)
    if (ring_[i].state == SlotState::kFree) return i;
  return -1;
}

bool Feed::Begin(const Blox7EncoderTarget& target) {
  const char* problem = nullptr;
  const Blox7EncoderSurface* ops = surfaces_(target.window);
  Blox7EncoderPlanes planes{};
  if (ops != nullptr) ops->planes(target.window, &planes);
  const bool interleaved = planes.interleaved != 0;
  if (ops == nullptr) {
    problem = "the encoder has no surface";
  } else if (planes.width < 2 || planes.height < 2 || planes.luma_stride < planes.width ||
             planes.luma_stride % 16 != 0 || planes.chroma_stride % 4 != 0 ||
             (interleaved ? planes.chroma_stride != planes.luma_stride : planes.chroma_stride < planes.width / 2)) {
    problem = "the encoder layout does not fit";
  }
  if (problem == nullptr) {
    const std::size_t luma = static_cast<std::size_t>(planes.luma_stride) * planes.height;
    const std::size_t chroma = static_cast<std::size_t>(planes.chroma_stride) * (planes.height / 2);
    const std::size_t chroma_bytes = (interleaved ? 1 : 2) * chroma;
    frame_bytes_ = luma + chroma_bytes;
    target_width_ = planes.luma_stride / 4;
    target_height_ = planes.height + static_cast<GLsizei>((chroma_bytes + planes.luma_stride - 1) / planes.luma_stride);
    largest_ = 0;
    gl_.GetIntegerv(GL_MAX_TEXTURE_SIZE, &largest_);
    if (target_width_ > largest_ || target_height_ > largest_ || planes.width > largest_)
      problem = "the recording is larger than the driver allows";
  }
  if (problem != nullptr) {
    Warn(problem);
    return false;
  }
  ops_ = ops;
  window_ = target.window;
  planes_ = planes;
  chroma_pass_ = interleaved ? 1 : 2;
  prepared_ = false;
  shape_set_ = false;
  content_ = {-1, -1, -1, -1};
  frame_rate_ = std::clamp(target.frame_rate, 1, 240);
  next_due_us_ = 0;
  frames_ = dropped_ = skipped_ = 0;
  pending_count_ = 0;
  std::fprintf(stderr, "  [window] recording %dx%d %s at %d fps from the OpenGL ES window\n", planes.width,
               planes.height, interleaved ? "nv12" : "i420", frame_rate_);
  return true;
}

bool Feed::Prepare() {
  prepared_ = true;
  if (!Ready(&target_texture_, &target_framebuffer_, target_width_, target_height_, GL_RGBA8)) {
    Warn("the capture targets could not be made");
    return false;
  }
  GLint samples = 0;
  gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
  gl_.GetIntegerv(GL_SAMPLE_BUFFERS, &samples);
  multisampled_ = samples > 0;
  resolve_format_ = multisampled_ ? ResolveFormat(window_format_ != nullptr ? window_format_() : nullptr) : 0;
  if (multisampled_ && resolve_format_ == 0) {
    Warn("the multisampled window cannot be resolved");
    return false;
  }
  return true;
}

bool Feed::MakeBuffer(Slot* slot, PackBinding* pack) {
  const GLsizeiptr bytes = static_cast<GLsizeiptr>(target_width_) * 4 * target_height_;
  gl_.GenBuffers(1, &slot->buffer);
  if (slot->buffer != 0) {
    pack->Bind(slot->buffer);
    gl_.BufferData(GL_PIXEL_PACK_BUFFER, bytes, nullptr, GL_STREAM_READ);
    GLint size = 0;
    gl_.GetBufferParameteriv(GL_PIXEL_PACK_BUFFER, GL_BUFFER_SIZE, &size);
    if (size == bytes) return true;
    gl_.DeleteBuffers(1, &slot->buffer);
    slot->buffer = 0;
  }
  Warn("the capture buffers could not be made");
  return false;
}

void Feed::Forget(bool delete_objects) {
  for (Slot& slot : ring_) {
    if (delete_objects) {
      if (slot.fence != nullptr) gl_.DeleteSync(slot.fence);
      if (slot.buffer != 0) gl_.DeleteBuffers(1, &slot.buffer);
    }
    slot = {};
  }
  pending_count_ = 0;
  if (delete_objects) {
    Release(&target_texture_, &target_framebuffer_);
    Release(&image_texture_, &image_framebuffer_);
    Release(&half_texture_, &half_framebuffer_);
    Release(&resolve_texture_, &resolve_framebuffer_);
  }
  target_texture_ = target_framebuffer_ = 0;
  image_texture_ = image_framebuffer_ = 0;
  half_texture_ = half_framebuffer_ = 0;
  resolve_texture_ = resolve_framebuffer_ = 0;
  image_width_ = image_height_ = 0;
  resolve_width_ = resolve_height_ = 0;
  image_ok_ = resolve_ok_ = false;
  multisampled_ = false;
  prepared_ = false;
}

void Feed::Unmap(unsigned copied, PackBinding* pack) {
  for (int i = 0; i < kRing; ++i) {
    if ((copied & (1u << i)) == 0 || ring_[i].state != SlotState::kCopying) continue;
    pack->Bind(ring_[i].buffer);
    gl_.UnmapBuffer(GL_PIXEL_PACK_BUFFER);
    ring_[i].state = SlotState::kFree;
  }
}

void Feed::Collect(PackBinding* pack) {
  while (pending_count_ > 0) {
    const int index = pending_[0];
    Slot& slot = ring_[index];
    const GLenum state = gl_.ClientWaitSync(slot.fence, 0, 0);
    if (state == GL_TIMEOUT_EXPIRED) return;
    gl_.DeleteSync(slot.fence);
    slot.fence = nullptr;
    const void* mapped = nullptr;
    if (state == GL_ALREADY_SIGNALED || state == GL_CONDITION_SATISFIED) {
      pack->Bind(slot.buffer);
      mapped = gl_.MapBufferRange(GL_PIXEL_PACK_BUFFER, 0, static_cast<GLsizeiptr>(frame_bytes_), GL_MAP_READ_BIT);
    }
    if (mapped != nullptr) {
      slot.state = SlotState::kCopying;
      copier_.Push(ops_, window_, mapped, slot.time_us, index);
    } else {
      slot.state = SlotState::kFree;
      copier_.Push(ops_, window_, nullptr, slot.time_us, -1);
      ++dropped_;
    }
    for (int i = 1; i < pending_count_; ++i) pending_[i - 1] = pending_[i];
    --pending_count_;
  }
}

Shot Feed::Render(Slot* slot, int width, int height, GLsizei content_width, GLsizei content_height,
                  const Saved& saved, PackBinding* pack) {
  const bool srgb = WindowSrgb();
  if (image_width_ != content_width || image_height_ != content_height) {
    image_ok_ = Ready(&image_texture_, &image_framebuffer_, content_width, content_height, GL_RGBA8) &&
                Ready(&half_texture_, &half_framebuffer_, content_width / 2, content_height / 2, GL_RGBA8);
    image_width_ = content_width;
    image_height_ = content_height;
  }
  if (!image_ok_) return Shot::kFailed;
  GLuint source = 0;
  if (multisampled_) {
    if (width > largest_ || height > largest_) return Shot::kFailed;
    if (resolve_width_ != width || resolve_height_ != height) {
      resolve_ok_ = Ready(&resolve_texture_, &resolve_framebuffer_, width, height, resolve_format_);
      resolve_width_ = width;
      resolve_height_ = height;
    }
    if (!resolve_ok_) return Shot::kFailed;
    gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, resolve_framebuffer_);
    if (srgb) gl_.Disable(kFramebufferSrgb);
    gl_.BlitFramebuffer(0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    source = resolve_framebuffer_;
  }
  if (slot->buffer == 0 && !MakeBuffer(slot, pack)) return Shot::kBroken;
  const GLint left = ((planes_.width - content_width) / 2) & ~1;
  const GLint top = ((planes_.height - content_height) / 2) & ~1;
  gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, source);
  gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, image_framebuffer_);
  if (srgb) gl_.Disable(kFramebufferSrgb);
  gl_.BlitFramebuffer(0, 0, width, height, 0, 0, content_width, content_height, GL_COLOR_BUFFER_BIT,
                      content_width == width && content_height == height ? GL_NEAREST : GL_LINEAR);
  gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, image_framebuffer_);
  gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, half_framebuffer_);
  gl_.BlitFramebuffer(0, 0, content_width, content_height, 0, 0, content_width / 2, content_height / 2,
                      GL_COLOR_BUFFER_BIT, GL_LINEAR);
  gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, target_framebuffer_);
  gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, target_framebuffer_);
  gl_.UseProgram(program_);
  if (!shape_set_) {
    gl_.Uniform4i(shape_uniform_, planes_.width, planes_.height, planes_.luma_stride, planes_.chroma_stride);
    shape_set_ = true;
  }
  const GLint unit = saved.active_texture - GL_TEXTURE0;
  if (unit != image_unit_) {
    gl_.Uniform1i(image_uniform_, unit);
    image_unit_ = unit;
  }
  const std::array<GLint, 4> content = {left, top, content_width, content_height};
  if (content != content_) {
    gl_.Uniform4i(content_uniform_, left, top, content_width, content_height);
    content_ = content;
  }
  gl_.BindVertexArray(vertex_array_);
  gl_.BindTexture(GL_TEXTURE_2D, image_texture_);
  gl_.Uniform1i(pass_uniform_, 0);
  gl_.Viewport(0, 0, target_width_, planes_.height);
  gl_.DrawArrays(GL_TRIANGLES, 0, 3);
  gl_.BindTexture(GL_TEXTURE_2D, half_texture_);
  gl_.Uniform1i(pass_uniform_, chroma_pass_);
  gl_.Viewport(0, planes_.height, target_width_, target_height_ - planes_.height);
  gl_.DrawArrays(GL_TRIANGLES, 0, 3);
  pack->Bind(slot->buffer);
  gl_.ReadPixels(0, 0, target_width_, target_height_, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  slot->fence = gl_.FenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
  return slot->fence != nullptr ? Shot::kQueued : Shot::kFailed;
}

Shot Feed::Capture(int width, int height, std::int64_t now_us, PackBinding* pack) {
  const int index = FreeSlot();
  if (index < 0) {
    ++skipped_;
    return Shot::kBusy;
  }
  const double scale =
      std::min(static_cast<double>(planes_.width) / width, static_cast<double>(planes_.height) / height);
  const GLsizei content_width = std::clamp(static_cast<GLsizei>(std::lround(width * scale)), 2, planes_.width) & ~1;
  const GLsizei content_height =
      std::clamp(static_cast<GLsizei>(std::lround(height * scale)), 2, planes_.height) & ~1;
  const bool image_failed = image_width_ == content_width && image_height_ == content_height && !image_ok_;
  const bool resolve_failed = multisampled_ && (width > largest_ || height > largest_ ||
                                                (resolve_width_ == width && resolve_height_ == height && !resolve_ok_));
  if (image_failed || resolve_failed) return Shot::kFailed;
  Saved saved;
  if (!Save(&saved)) {
    ++skipped_;
    return Shot::kBusy;
  }
  Slot& slot = ring_[index];
  const Shot shot = prepared_ || Prepare() ? Render(&slot, width, height, content_width, content_height, saved, pack)
                                           : Shot::kBroken;
  Restore(saved);
  if (shot != Shot::kQueued) {
    if (shot == Shot::kFailed && !warned_) {
      warned_ = true;
      std::fprintf(stderr, "  [window] a %dx%d frame could not be recorded\n", width, height);
    }
    return shot;
  }
  slot.time_us = now_us;
  slot.state = SlotState::kPending;
  pending_[pending_count_++] = index;
  ops_->queue(window_, now_us);
  ++frames_;
  return Shot::kQueued;
}

void Feed::DropWaiting() {
  if (waiting_.window == nullptr) return;
  if (const Blox7EncoderSurface* ops = surfaces_(waiting_.window)) ops->release(waiting_.window);
  waiting_ = {};
}

bool Feed::Start() {
  if (!Built()) {
    if (build_ == Build::kFailed) {
      Warn("the converter could not be built");
      DropWaiting();
    }
    return false;
  }
  const Blox7EncoderTarget target = waiting_;
  waiting_ = {};
  if (Begin(target)) return true;
  if (const Blox7EncoderSurface* ops = surfaces_(target.window)) ops->release(target.window);
  return false;
}

void Feed::Finish(bool context_alive) {
  if (window_ == nullptr) return;
  {
    PackBinding pack(gl_);
    if (context_alive) Collect(&pack);
    for (int i = 0; i < pending_count_; ++i) {
      Slot& slot = ring_[pending_[i]];
      if (context_alive && slot.fence != nullptr) gl_.DeleteSync(slot.fence);
      slot.fence = nullptr;
      slot.state = SlotState::kFree;
      copier_.Push(ops_, window_, nullptr, slot.time_us, -1);
      ++dropped_;
    }
    pending_count_ = 0;
    copier_.Drain();
    copier_.TakeDone();
    if (context_alive) {
      for (Slot& slot : ring_) {
        if (slot.state != SlotState::kCopying) continue;
        pack.Bind(slot.buffer);
        gl_.UnmapBuffer(GL_PIXEL_PACK_BUFFER);
        slot.state = SlotState::kFree;
      }
    }
  }
  std::fprintf(stderr,
               "  [window] recording from the OpenGL ES window ended: %llu frames, %llu dropped, %llu skipped\n",
               static_cast<unsigned long long>(frames_), static_cast<unsigned long long>(dropped_),
               static_cast<unsigned long long>(skipped_));
  ops_->release(window_);
  ops_ = nullptr;
  window_ = nullptr;
  Forget(context_alive);
}

void Feed::Run(const void* context, SDL_Window* window) {
  if (!resolved_) {
    target_ = reinterpret_cast<Blox7EncoderTargetAcquire>(dlsym(RTLD_DEFAULT, BLOX7_ENCODER_TARGET_SYMBOL));
    surfaces_ = reinterpret_cast<Blox7EncoderSurfaceLookup>(dlsym(RTLD_DEFAULT, BLOX7_ENCODER_SURFACE_SYMBOL));
    window_srgb_ = reinterpret_cast<int (*)()>(dlsym(RTLD_DEFAULT, "blox7_gl_window_srgb"));
    window_format_ = reinterpret_cast<const int* (*)()>(dlsym(RTLD_DEFAULT, "blox7_gl_window_format"));
    resolved_ = true;
  }
  if (target_ == nullptr || surfaces_ == nullptr) return;
  if (context_ != context && (window_ != nullptr || waiting_.window != nullptr)) {
    Finish(false);
    DropWaiting();
    seen.store(~std::uint64_t{0}, std::memory_order_relaxed);
  }
  const std::uint64_t state = StateFunction()();
  if (state != seen.load(std::memory_order_relaxed)) {
    seen.store(state, std::memory_order_relaxed);
    Finish(true);
    DropWaiting();
    Blox7EncoderTarget target{};
    if ((state & 1) != 0 && target_(&target) != 0) {
      warned_ = false;
      if (LoadContext(context)) {
        waiting_ = target;
      } else {
        Warn("the converter could not be built");
        if (const Blox7EncoderSurface* ops = surfaces_(target.window)) ops->release(target.window);
      }
    }
  }
  if (waiting_.window != nullptr) Start();
  recording.store(window_ != nullptr || waiting_.window != nullptr, std::memory_order_relaxed);
  if (window_ == nullptr) return;
  const std::int64_t now_us = MonotonicUs();
  const std::int64_t interval_us = 1000000 / frame_rate_;
  if (next_due_us_ != 0 && now_us < next_due_us_ - interval_us / 8) return;
  int width = 0, height = 0;
  if (!SDL_GetWindowSizeInPixels(window, &width, &height) || width <= 0 || height <= 0) return;
  PackBinding pack(gl_);
  Unmap(copier_.TakeDone(), &pack);
  Collect(&pack);
  const Shot shot = Capture(width, height, now_us, &pack);
  if (shot == Shot::kQueued) {
    next_due_us_ = std::max((next_due_us_ != 0 ? next_due_us_ : now_us) + interval_us, now_us + interval_us / 2);
  } else if (shot == Shot::kFailed) {
    next_due_us_ = now_us + interval_us;
  } else if (shot == Shot::kBroken) {
    Finish(true);
    recording.store(false, std::memory_order_relaxed);
  }
}

void Feed::Stop() {
  Finish(false);
  DropWaiting();
  recording.store(false, std::memory_order_relaxed);
  copier_.Quit();
  ForgetContext();
  context_ = nullptr;
}

}  // namespace

void FeedGlCapture(const void* context, SDL_Window* window) {
  const Blox7EncoderState state = StateFunction();
  if (state == nullptr) return;
  Feed& feed = TheFeed();
  if (!feed.recording.load(std::memory_order_relaxed) && state() == feed.seen.load(std::memory_order_relaxed)) return;
  std::lock_guard<std::mutex> lock(feed.mutex);
  feed.Run(context, window);
}

void StopGlCapture() {
  Feed& feed = TheFeed();
  std::lock_guard<std::mutex> lock(feed.mutex);
  feed.Stop();
}

}  // namespace blox7::window
