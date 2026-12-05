#define GL_GLEXT_PROTOTYPES 1
#include <GLES3/gl3.h>
#include <SDL3/SDL.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static unsigned long long vm_data_mb(void) {
  static char status[16384];
  int fd = open("/proc/self/status", O_RDONLY | O_CLOEXEC);
  ssize_t n = fd >= 0 ? read(fd, status, sizeof status - 1) : -1;
  if (fd >= 0) close(fd);
  status[n > 0 ? n : 0] = 0;
  const char* at = strstr(status, "\nVmData:");
  return at ? strtoull(at + 8, NULL, 10) / 1024 : 0;
}

static int upload(int size, const void* blocks) {
  GLuint texture = 0;
  glGenTextures(1, &texture);
  glBindTexture(GL_TEXTURE_2D, texture);
  glCompressedTexImage2D(GL_TEXTURE_2D, 0, GL_COMPRESSED_RGB8_ETC2, size, size, 0, (size / 4) * (size / 4) * 8, blocks);
  const GLenum error = glGetError();
  GLubyte pixel[4] = {1, 2, 3, 4};
  GLuint framebuffer = 0;
  glGenFramebuffers(1, &framebuffer);
  glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
  if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE)
    glReadPixels(size - 1, size - 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glDeleteFramebuffers(1, &framebuffer);
  glDeleteTextures(1, &texture);
  glFinish();
  if (error != GL_NO_ERROR) {
    printf("FAILED: %dx%d etc2 upload gave GL error 0x%04x\n", size, size, error);
    return 0;
  }
  if (pixel[0] != 2 || pixel[1] != 2 || pixel[2] != 2 || pixel[3] != 255) {
    printf("FAILED: %dx%d etc2 texel reads %u %u %u %u, not the 2 2 2 255 of a zero block\n", size, size, pixel[0],
           pixel[1], pixel[2], pixel[3]);
    return 0;
  }
  return 1;
}

static void use_angle(const char* bin) {
  char path[1024];
  SDL_SetHint(SDL_HINT_VIDEO_FORCE_EGL, "1");
  SDL_SetHint(SDL_HINT_OPENGL_ES_DRIVER, "1");
  snprintf(path, sizeof path, "%s\\libGLESv2.dll", bin);
  SDL_SetHint(SDL_HINT_OPENGL_LIBRARY, path);
  snprintf(path, sizeof path, "%s\\libEGL.dll", bin);
  SDL_SetHint(SDL_HINT_EGL_LIBRARY, path);
  snprintf(path, sizeof path, "%s\\d3dcompiler_47.dll", bin);
  SDL_SetHint(SDL_HINT_VIDEO_WIN_D3DCOMPILER, path);
}

int main(int argc, char** argv) {
  setvbuf(stdout, NULL, _IONBF, 0);
  if (argc > 1) use_angle(argv[1]);
  if (!SDL_Init(SDL_INIT_VIDEO)) {
    printf("FAILED: SDL_Init: %s\n", SDL_GetError());
    return 1;
  }
  if (argc > 1) SDL_GL_SetAttribute(SDL_GL_EGL_PLATFORM, 0x3202);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
  SDL_Window* window = SDL_CreateWindow("etcbuffer", 64, 64, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
  SDL_GLContext context = window ? SDL_GL_CreateContext(window) : NULL;
  if (!context) {
    printf("FAILED: no GL ES context: %s\n", SDL_GetError());
    return 1;
  }
  printf("%s\n", (const char*)glGetString(GL_RENDERER));
  const int big = 4096;
  void* blocks = calloc((size_t)(big / 4) * (big / 4), 8);
  int ok = blocks != NULL && upload(64, blocks);
  const unsigned long long before = vm_data_mb();
  ok = ok && upload(big, blocks);
  const unsigned long long after_big = vm_data_mb();
  ok = ok && upload(256, blocks);
  const unsigned long long after_small = vm_data_mb();
  for (int i = 0; ok && i < 3; i++) ok = upload(big, blocks) && upload(256, blocks);
  const unsigned long long after_more = vm_data_mb();
  printf("VmData %llu MB before, %llu MB after a %dx%d etc2 upload, %llu MB after a 256x256 one, %llu MB after 3 more "
         "of each\n",
         before, after_big, big, big, after_small, after_more);
  printf("kept after the big upload: %lld MB\n", (long long)after_small - (long long)before);
  free(blocks);
  SDL_GL_DestroyContext(context);
  SDL_DestroyWindow(window);
  SDL_Quit();
  printf(ok ? "ok\n" : "FAILED\n");
  return ok ? 0 : 1;
}
