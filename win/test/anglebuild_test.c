#include <GLES3/gl3.h>
#include <SDL3/SDL.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "angle_window.h"

int blox7_angle_build(SDL_Window* window, char* out, size_t capacity);
int blox7_angle_report(char* out, size_t capacity);

static int failures;

static void check(int ok, const char* what) {
  printf("%s: %s\n", ok ? "ok" : "FAILED", what);
  if (!ok) failures++;
}

static uint32_t u32(const unsigned char* at) {
  uint32_t value;
  memcpy(&value, at, 4);
  return value;
}

static int file_build_id(const char* path, char* out, size_t capacity) {
  FILE* f = fopen(path, "rb");
  if (!f) return 0;
  fseek(f, 0, SEEK_END);
  const long size = ftell(f);
  fseek(f, 0, SEEK_SET);
  unsigned char* file = malloc((size_t)size);
  const int read = file && fread(file, 1, (size_t)size, f) == (size_t)size;
  fclose(f);
  int found = 0;
  if (read) {
    const unsigned char* pe = file + u32(file + 0x3c);
    const uint16_t sections = (uint16_t)(pe[6] | pe[7] << 8);
    const unsigned char* table = pe + 24 + (pe[20] | pe[21] << 8);
    const uint32_t rva = u32(pe + 24 + 112 + 6 * 8), bytes = u32(pe + 24 + 112 + 6 * 8 + 4);
    for (uint16_t s = 0; s < sections && !found; s++) {
      const unsigned char* section = table + 40 * s;
      const uint32_t start = u32(section + 12), length = u32(section + 8), raw = u32(section + 20);
      if (rva < start || rva >= start + length) continue;
      for (uint32_t at = 0; at + 28 <= bytes && !found; at += 28) {
        const unsigned char* entry = file + raw + (rva - start) + at;
        const unsigned char* data = file + u32(entry + 24);
        if (u32(entry + 12) != 2 || memcmp(data, "RSDS", 4) != 0) continue;
        snprintf(out, capacity, "%02x%02x%02x%02x%02x%02x%02x%02x", data[4], data[5], data[6], data[7], data[8],
                 data[9], data[10], data[11]);
        found = 1;
      }
    }
  }
  free(file);
  return found;
}

static GLuint attribute_program(void) {
  static const char* vs = "#version 300 es\nin vec4 p;\nvoid main() { gl_Position = p; gl_PointSize = 1.0; }\n";
  static const char* fs = "#version 300 es\nprecision mediump float;\nout vec4 o;\nvoid main() { o = vec4(1.0); }\n";
  GLuint program = glCreateProgram();
  for (int i = 0; i < 2; i++) {
    GLuint shader = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
    glShaderSource(shader, 1, i ? &fs : &vs, NULL);
    glCompileShader(shader);
    glAttachShader(program, shader);
  }
  glBindAttribLocation(program, 0, "p");
  glLinkProgram(program);
  return program;
}

static unsigned long long stream_maps(const char* report) {
  const char* at = strstr(report, "vertex stream ");
  at = at ? strchr(at, ',') : NULL;
  return at ? strtoull(at + 2, NULL, 10) : 0;
}

static void check_report(const char* chain) {
  char report[512] = {0};
  const int found = blox7_angle_report(report, sizeof report);
  printf("report: %s\n", found ? report : "(none)");
  if (!chain) {
    check(!found, "a libGLESv2.dll without a report gives no report line");
    return;
  }
  check(found && strncmp(report, chain, strlen(chain)) == 0, "the report names the swap chain ANGLE made");
  const int stream = strstr(report, "vertex stream on") != NULL;
  GLuint vao = 0, buffer = 0;
  glGenVertexArrays(1, &vao);
  glBindVertexArray(vao);
  glGenBuffers(1, &buffer);
  glBindBuffer(GL_ARRAY_BUFFER, buffer);
  glBufferData(GL_ARRAY_BUFFER, 65536, NULL, GL_DYNAMIC_DRAW);
  glUseProgram(attribute_program());
  glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 16, NULL);
  glEnableVertexAttribArray(0);
  glDrawArrays(GL_POINTS, 0, 1);
  const unsigned long long before = stream_maps(report);
  void* mapped = glMapBufferRange(GL_ARRAY_BUFFER, 0, 65536, GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT);
  if (mapped) memset(mapped, 0, 65536);
  glUnmapBuffer(GL_ARRAY_BUFFER);
  glDrawArrays(GL_POINTS, 0, 1);
  glFinish();
  check(glGetError() == GL_NO_ERROR, "the orphaned vertex buffer draws without a GL error");
  check(blox7_angle_report(report, sizeof report) == 1, "the report can be read again");
  printf("report: %s\n", report);
  check(stream_maps(report) == before + (stream ? 1 : 0), "an orphaning map of a vertex buffer counts as a stream map");
}

int main(int argc, char** argv) {
  setvbuf(stdout, NULL, _IONBF, 0);
  if (argc < 5) {
    printf("usage: anglebuild_test <windows bin dir> <libGLESv2.dll> <flip|copy> <report|noreport> [allowed|off]\n");
    return 2;
  }
  angle_before_init(argv[1]);
  if (!SDL_Init(SDL_INIT_VIDEO)) {
    printf("FAILED: SDL_Init: %s\n", SDL_GetError());
    return 1;
  }
  angle_after_init();
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
  SDL_Window* window = SDL_CreateWindow("anglebuild", 64, 64, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
  SDL_GLContext context = window ? SDL_GL_CreateContext(window) : NULL;
  if (!context) {
    printf("FAILED: no GL ES context: %s\n", SDL_GetError());
    return 1;
  }
  printf("%s\n", (const char*)glGetString(GL_RENDERER));
  char build[64] = {0}, expected[32] = {0}, model[32];
  check(blox7_angle_build(window, build, sizeof build) == 1, "the bridge reads the build of the loaded libGLESv2.dll");
  printf("build: %s\n", build);
  check(file_build_id(argv[2], expected, sizeof expected), "the dll file has a CodeView id");
  check(strlen(build) > 16 && strncmp(build, expected, 16) == 0, "the id is the one in the dll file");
  snprintf(model, sizeof model, ", %s model", argv[3]);
  check(strcmp(build + 16, model) == 0, "the swap chain model is reported");
  char unknown[64] = {0};
  SDL_Window* plain = SDL_CreateWindow("anglebuild plain", 64, 64, SDL_WINDOW_HIDDEN);
  check(plain && blox7_angle_build(plain, unknown, sizeof unknown) == 1 && strcmp(unknown + 16, ", unknown model") == 0,
        "a window without an EGL surface gives an unknown model");
  SDL_DestroyWindow(plain);
  char small[8] = {0};
  check(blox7_angle_build(window, small, sizeof small) == 1 && strlen(small) == sizeof small - 1,
        "a short buffer is cut, not overrun");
  char chain[64];
  snprintf(chain, sizeof chain, "%s, tearing %s",
           strcmp(argv[3], "flip") == 0 ? "flip discard chain, 3 buffers" : "sequential chain, 1 buffer",
           argc > 5 ? argv[5] : "off");
  check_report(strcmp(argv[4], "report") == 0 ? chain : NULL);
  SDL_GL_DestroyContext(context);
  SDL_DestroyWindow(window);
  SDL_Quit();
  printf(failures ? "FAILED\n" : "ok\n");
  return failures ? 1 : 0;
}
