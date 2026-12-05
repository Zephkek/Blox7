#define GL_GLEXT_PROTOTYPES 1
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <SDL3/SDL.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "blox7/graphics/etc2_decoder.h"

namespace {

using blox7::graphics::DecodeEtcImage;
using blox7::graphics::EtcFormat;

struct Format {
  GLenum gl;
  EtcFormat etc;
  int block_bytes;
  const char* name;
};

const Format kRgb8 = {GL_COMPRESSED_RGB8_ETC2, EtcFormat::kEtc2Rgb8, 8, "RGB8"};
const Format kRgba8 = {GL_COMPRESSED_RGBA8_ETC2_EAC, EtcFormat::kEtc2Rgba8, 16, "RGBA8"};
const Format kRgb8A1 = {GL_COMPRESSED_RGB8_PUNCHTHROUGH_ALPHA1_ETC2, EtcFormat::kEtc2Rgb8A1, 8, "RGB8A1"};

int g_failed;
std::uint64_t g_seed = 0x9e3779b97f4a7c15ull;

std::vector<std::uint8_t> Blocks(const Format& f, int w, int h, int d) {
  std::vector<std::uint8_t> out(static_cast<size_t>((w + 3) / 4) * ((h + 3) / 4) * d * f.block_bytes);
  for (std::uint8_t& b : out) {
    g_seed ^= g_seed << 13;
    g_seed ^= g_seed >> 7;
    g_seed ^= g_seed << 17;
    b = static_cast<std::uint8_t>(g_seed >> 24);
  }
  return out;
}

std::vector<std::uint8_t> Expected(const Format& f, const std::vector<std::uint8_t>& blocks, int w, int h, int layer) {
  std::vector<std::uint8_t> out(static_cast<size_t>(w) * h * 4);
  const size_t per_layer = static_cast<size_t>((w + 3) / 4) * ((h + 3) / 4) * f.block_bytes;
  DecodeEtcImage(f.etc, blocks.data() + per_layer * layer, per_layer, w, h, out.data(), out.size());
  return out;
}

int Compare(const char* what, GLenum target, GLuint texture, int level, int layer, int x, int y, int w, int h,
            const std::vector<std::uint8_t>& want) {
  GLuint fbo = 0;
  glGenFramebuffers(1, &fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  if (target == GL_TEXTURE_2D)
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, level);
  else
    glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, texture, level, layer);
  int bad = -1;
  if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
    std::vector<std::uint8_t> got(want.size());
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, got.data());
    bad = 0;
    for (size_t i = 0; i < got.size(); i += 4) bad += std::memcmp(&got[i], &want[i], 4) != 0;
    if (bad) {
      for (size_t i = 0; i < got.size(); i += 4) {
        if (std::memcmp(&got[i], &want[i], 4) == 0) continue;
        const size_t texel = i / 4;
        std::printf("  first wrong texel at %zu,%zu: got %u %u %u %u, want %u %u %u %u\n", texel % w, texel / w, got[i],
                    got[i + 1], got[i + 2], got[i + 3], want[i], want[i + 1], want[i + 2], want[i + 3]);
        break;
      }
    }
  }
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glDeleteFramebuffers(1, &fbo);
  if (bad != 0) {
    std::printf("FAILED: %s level %d layer %d: %s\n", what, level, layer,
                bad < 0 ? "texture can't be read back" : "texels differ from the exact decode");
    g_failed = 1;
  }
  return bad == 0;
}

void CheckError(const char* what) {
  const GLenum error = glGetError();
  if (error != GL_NO_ERROR) {
    std::printf("FAILED: %s raised GL error 0x%04x\n", what, error);
    g_failed = 1;
  }
}

GLuint Source(const std::vector<std::uint8_t>& blocks, bool pbo, const void** data) {
  if (!pbo) {
    *data = blocks.data();
    return 0;
  }
  GLuint buffer = 0;
  glGenBuffers(1, &buffer);
  glBindBuffer(GL_PIXEL_UNPACK_BUFFER, buffer);
  std::vector<std::uint8_t> padded(256 + blocks.size(), 0xcd);
  std::memcpy(padded.data() + 256, blocks.data(), blocks.size());
  glBufferData(GL_PIXEL_UNPACK_BUFFER, static_cast<GLsizeiptr>(padded.size()), padded.data(), GL_STATIC_DRAW);
  *data = reinterpret_cast<const void*>(static_cast<uintptr_t>(256));
  return buffer;
}

void Done(GLuint buffer) {
  if (!buffer) return;
  glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
  glDeleteBuffers(1, &buffer);
}

void Image2D(const Format& f, int w, int h, int level, bool pbo) {
  char what[128];
  std::snprintf(what, sizeof what, "%s %dx%d image at level %d from %s", f.name, w, h, level, pbo ? "a buffer" : "memory");
  const std::vector<std::uint8_t> blocks = Blocks(f, w, h, 1);
  GLuint texture = 0;
  glGenTextures(1, &texture);
  glBindTexture(GL_TEXTURE_2D, texture);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, level);
  for (int l = 0; l < level; l++) {
    const int lw = w << (level - l), lh = h << (level - l);
    const std::vector<std::uint8_t> filler = Blocks(f, lw, lh, 1);
    glCompressedTexImage2D(GL_TEXTURE_2D, l, f.gl, lw, lh, 0, static_cast<GLsizei>(filler.size()), filler.data());
  }
  const void* data = nullptr;
  const GLuint buffer = Source(blocks, pbo, &data);
  glCompressedTexImage2D(GL_TEXTURE_2D, level, f.gl, w, h, 0, static_cast<GLsizei>(blocks.size()), data);
  Done(buffer);
  CheckError(what);
  Compare(what, GL_TEXTURE_2D, texture, level, 0, 0, 0, w, h, Expected(f, blocks, w, h, 0));
  glDeleteTextures(1, &texture);
}

void Sub2D(const Format& f, int tw, int th, int x, int y, int w, int h, bool pbo) {
  char what[128];
  std::snprintf(what, sizeof what, "%s %dx%d sub-image at %d,%d of %dx%d from %s", f.name, w, h, x, y, tw, th,
                pbo ? "a buffer" : "memory");
  GLuint texture = 0;
  glGenTextures(1, &texture);
  glBindTexture(GL_TEXTURE_2D, texture);
  glTexStorage2D(GL_TEXTURE_2D, 1, f.gl, tw, th);
  const std::vector<std::uint8_t> blocks = Blocks(f, w, h, 1);
  const void* data = nullptr;
  const GLuint buffer = Source(blocks, pbo, &data);
  glCompressedTexSubImage2D(GL_TEXTURE_2D, 0, x, y, w, h, f.gl, static_cast<GLsizei>(blocks.size()), data);
  Done(buffer);
  CheckError(what);
  Compare(what, GL_TEXTURE_2D, texture, 0, 0, x, y, w, h, Expected(f, blocks, w, h, 0));
  glDeleteTextures(1, &texture);
}

void Image3D(const Format& f, int w, int h, int d, bool pbo) {
  char what[128];
  std::snprintf(what, sizeof what, "%s %dx%dx%d array from %s", f.name, w, h, d, pbo ? "a buffer" : "memory");
  const std::vector<std::uint8_t> blocks = Blocks(f, w, h, d);
  GLuint texture = 0;
  glGenTextures(1, &texture);
  glBindTexture(GL_TEXTURE_2D_ARRAY, texture);
  const void* data = nullptr;
  const GLuint buffer = Source(blocks, pbo, &data);
  glCompressedTexImage3D(GL_TEXTURE_2D_ARRAY, 0, f.gl, w, h, d, 0, static_cast<GLsizei>(blocks.size()), data);
  Done(buffer);
  CheckError(what);
  for (int layer = 0; layer < d; layer++)
    if (!Compare(what, GL_TEXTURE_2D_ARRAY, texture, 0, layer, 0, 0, w, h, Expected(f, blocks, w, h, layer))) break;
  glDeleteTextures(1, &texture);
}

void Sub3D(const Format& f, int tw, int th, int td, int x, int y, int z, int w, int h, int d, bool pbo) {
  char what[160];
  std::snprintf(what, sizeof what, "%s %dx%dx%d sub-box at %d,%d,%d of %dx%dx%d from %s", f.name, w, h, d, x, y, z, tw,
                th, td, pbo ? "a buffer" : "memory");
  GLuint texture = 0;
  glGenTextures(1, &texture);
  glBindTexture(GL_TEXTURE_2D_ARRAY, texture);
  glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, f.gl, tw, th, td);
  const std::vector<std::uint8_t> blocks = Blocks(f, w, h, d);
  const void* data = nullptr;
  const GLuint buffer = Source(blocks, pbo, &data);
  glCompressedTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, x, y, z, w, h, d, f.gl, static_cast<GLsizei>(blocks.size()), data);
  Done(buffer);
  CheckError(what);
  for (int layer = 0; layer < d; layer++)
    if (!Compare(what, GL_TEXTURE_2D_ARRAY, texture, 0, z + layer, x, y, w, h, Expected(f, blocks, w, h, layer))) break;
  glDeleteTextures(1, &texture);
}

void Srgb() {
  const Format f = {GL_COMPRESSED_SRGB8_ALPHA8_ETC2_EAC, EtcFormat::kEtc2Rgba8, 16, "SRGB8_ALPHA8"};
  const std::vector<std::uint8_t> blocks = Blocks(f, 1300, 1700, 1);
  GLuint texture = 0;
  glGenTextures(1, &texture);
  glBindTexture(GL_TEXTURE_2D, texture);
  glCompressedTexImage2D(GL_TEXTURE_2D, 0, f.gl, 1300, 1700, 0, static_cast<GLsizei>(blocks.size()), blocks.data());
  CheckError("SRGB8_ALPHA8 1300x1700 image");
  glDeleteTextures(1, &texture);
}

void Refused() {
  GLuint texture = 0;
  glGenTextures(1, &texture);
  glBindTexture(GL_TEXTURE_2D, texture);
  std::vector<std::uint8_t> blocks(64 * 64 / 2);
  glCompressedTexImage2D(GL_TEXTURE_2D, 0, GL_COMPRESSED_RGB8_ETC2, 64, 64, 0, static_cast<GLsizei>(blocks.size()) - 8,
                         blocks.data());
  if (glGetError() != GL_INVALID_VALUE) {
    std::printf("FAILED: a short ETC2 image was not refused with GL_INVALID_VALUE\n");
    g_failed = 1;
  }
  glDeleteTextures(1, &texture);
}

}  // namespace

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IONBF, 0);
  if (argc > 1) {
    char path[1024];
    SDL_SetHint(SDL_HINT_VIDEO_FORCE_EGL, "1");
    SDL_SetHint(SDL_HINT_OPENGL_ES_DRIVER, "1");
    std::snprintf(path, sizeof path, "%s\\libGLESv2.dll", argv[1]);
    SDL_SetHint(SDL_HINT_OPENGL_LIBRARY, path);
    std::snprintf(path, sizeof path, "%s\\libEGL.dll", argv[1]);
    SDL_SetHint(SDL_HINT_EGL_LIBRARY, path);
    std::snprintf(path, sizeof path, "%s\\d3dcompiler_47.dll", argv[1]);
    SDL_SetHint(SDL_HINT_VIDEO_WIN_D3DCOMPILER, path);
  }
  if (!SDL_Init(SDL_INIT_VIDEO)) return std::printf("FAILED: SDL_Init: %s\n", SDL_GetError()), 1;
  if (argc > 1) SDL_GL_SetAttribute(SDL_GL_EGL_PLATFORM, 0x3202);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
  SDL_Window* window = SDL_CreateWindow("etc2upload", 64, 64, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
  SDL_GLContext context = window ? SDL_GL_CreateContext(window) : nullptr;
  if (!context) return std::printf("FAILED: no GL ES context: %s\n", SDL_GetError()), 1;
  std::printf("%s\n", reinterpret_cast<const char*>(glGetString(GL_RENDERER)));
  for (const bool pbo : {false, true}) {
    Image2D(kRgb8, 1, 1, 0, pbo);
    Image2D(kRgb8A1, 3, 5, 0, pbo);
    Image2D(kRgba8, 13, 7, 0, pbo);
    Image2D(kRgba8, 1024, 1024, 0, pbo);
    Image2D(kRgba8, 2048, 2048, 0, pbo);
    Image2D(kRgb8, 2100, 2101, 0, pbo);
    Image2D(kRgba8, 4096, 2050, 0, pbo);
    Image2D(kRgb8, 2051, 2049, 1, pbo);
    Sub2D(kRgb8, 2048, 2048, 64, 128, 1500, 1300, pbo);
    Sub2D(kRgba8, 4096, 4096, 1024, 4, 2048, 2052, pbo);
    Sub2D(kRgba8, 4100, 300, 4, 8, 4096, 292, pbo);
    Image3D(kRgb8, 600, 410, 7, pbo);
    Image3D(kRgba8, 1024, 1100, 4, pbo);
    Sub3D(kRgba8, 512, 512, 9, 32, 64, 2, 256, 400, 5, pbo);
    Sub3D(kRgb8A1, 1028, 1028, 5, 0, 4, 0, 1028, 1024, 5, pbo);
  }
  Srgb();
  Refused();
  SDL_GL_DestroyContext(context);
  SDL_DestroyWindow(window);
  SDL_Quit();
  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
