#include <GLES3/gl3.h>
#include <SDL3/SDL.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "angle_window.h"

int blox7_angle_blob_cache(const char* dir);

enum { kFiles = 40, kFileBytes = 3 << 20, kEmpty = 3000 };

static int failures;

static void check(int ok, const char* what) {
  printf("%s: %s\n", ok ? "ok" : "FAILED", what);
  if (!ok) failures++;
}

static void entry_path(const char* dir, int index, char* out, size_t capacity) {
  snprintf(out, capacity, "%s/%032x", dir, index);
}

static int write_entry(const char* dir, int index, const char* block, time_t when) {
  char path[1024];
  entry_path(dir, index, path, sizeof path);
  FILE* f = fopen(path, "wb");
  if (!f) return 0;
  const int ok = fwrite(block, 1, kFileBytes, f) == kFileBytes;
  if (fclose(f) != 0 || !ok) return 0;
  const struct timespec times[2] = {{when, 0}, {when, 0}};
  return utimensat(AT_FDCWD, path, times, 0) == 0;
}

static void link_program(void) {
  static const char* vs = "#version 300 es\nin vec4 p;\nvoid main() { gl_Position = p * 0.5; }\n";
  static const char* fs = "#version 300 es\nprecision mediump float;\nout vec4 o;\nvoid main() { o = vec4(0.25); }\n";
  GLuint program = glCreateProgram();
  for (int i = 0; i < 2; i++) {
    GLuint shader = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
    glShaderSource(shader, 1, i ? &fs : &vs, NULL);
    glCompileShader(shader);
    glAttachShader(program, shader);
    glDeleteShader(shader);
  }
  glLinkProgram(program);
  glDeleteProgram(program);
}

static int set_new_entries(const char* dir, time_t since, time_t when) {
  DIR* d = opendir(dir);
  int count = 0;
  struct dirent* e;
  while (d && (e = readdir(d))) {
    char path[1024];
    struct stat st;
    snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
    if (e->d_name[0] == '.' || stat(path, &st) != 0 || st.st_mtime < since) continue;
    const struct timespec times[2] = {{when, 0}, {when, 0}};
    count += utimensat(AT_FDCWD, path, times, 0) == 0;
  }
  if (d) closedir(d);
  return count;
}

static int entries_at(const char* dir, time_t since, int exact) {
  DIR* d = opendir(dir);
  int count = 0;
  struct dirent* e;
  while (d && (e = readdir(d))) {
    char path[1024];
    struct stat st;
    snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
    if (e->d_name[0] == '.' || stat(path, &st) != 0) continue;
    count += exact ? st.st_mtim.tv_sec == since && st.st_mtim.tv_nsec == 0 : st.st_mtime >= since;
  }
  if (d) closedir(d);
  return count;
}

static int entry_exists(const char* dir, int index) {
  char path[1024];
  struct stat st;
  entry_path(dir, index, path, sizeof path);
  return stat(path, &st) == 0;
}

static double now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static int oldest_left(const char* dir) {
  int left = 0;
  for (int i = 0; i < 16; i++) left += entry_exists(dir, i);
  return left;
}

int main(int argc, char** argv) {
  setvbuf(stdout, NULL, _IONBF, 0);
  if (argc < 3) {
    printf("usage: angleblob_test <windows bin dir> <empty cache dir>\n");
    return 2;
  }
  const char* dir = argv[2];
  mkdir(dir, 0755);
  char* block = calloc(1, kFileBytes);
  const time_t now = time(NULL);
  int written = block != NULL;
  for (int i = 0; written && i < kFiles; i++) written = write_entry(dir, i, block, now - (kFiles - i) * 3600);
  free(block);
  check(written, "120 MB of cache entries, one hour apart");
  int empty = 1;
  for (int i = 0; empty && i < kEmpty; i++) {
    char path[1024];
    entry_path(dir, kFiles + i, path, sizeof path);
    FILE* f = fopen(path, "wb");
    const struct timespec times[2] = {{now - 600, 0}, {now - 600, 0}};
    empty = f && fclose(f) == 0 && utimensat(AT_FDCWD, path, times, 0) == 0;
  }
  check(empty, "3000 empty entries ten minutes old");
  double started = now_ms();
  check(entries_at(dir, 0, 0) == kFiles + kEmpty, "every entry is listed");
  const double stat_ms = now_ms() - started;
  angle_before_init(argv[1]);
  if (!SDL_Init(SDL_INIT_VIDEO)) {
    printf("FAILED: SDL_Init: %s\n", SDL_GetError());
    return 1;
  }
  angle_after_init();
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
  SDL_Window* window = SDL_CreateWindow("angleblob", 64, 64, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
  SDL_GLContext context = window ? SDL_GL_CreateContext(window) : NULL;
  if (!context) {
    printf("FAILED: no GL ES context: %s\n", SDL_GetError());
    return 1;
  }
  printf("%s\n", (const char*)glGetString(GL_RENDERER));
  started = now_ms();
  check(blox7_angle_blob_cache(dir) == 1, "the cache opens");
  const double open_ms = now_ms() - started;
  char timing[160];
  snprintf(timing, sizeof timing, "opening it does not wait for the trim (%.2f ms, a stat of every entry takes %.2f ms)",
           open_ms, stat_ms);
  check(open_ms * 4 < stat_ms, timing);
  for (int waited = 0; oldest_left(dir) && waited < 3000; waited++) usleep(10000);
  int oldest_gone = 1, newest_kept = 1, left = 0;
  for (int i = 0; i < kFiles; i++) {
    const int exists = entry_exists(dir, i);
    left += exists;
    if (i < 16 && exists) oldest_gone = 0;
    if (i >= 16 && !exists) newest_kept = 0;
  }
  printf("%d of %d entries left\n", left, kFiles);
  check(oldest_gone, "the 16 oldest entries are gone");
  check(newest_kept, "the 24 newest entries are kept");
  check(left * (long long)kFileBytes <= 72ll << 20, "the folder is back under three quarters of 96 MB");
  const time_t opened = time(NULL);
  link_program();
  const int stored = set_new_entries(dir, opened - 1, opened - 10 * 86400);
  check(stored > 0, "a linked program is stored, then made ten days old");
  link_program();
  check(entries_at(dir, opened, 0) == stored, "reading it back marks it as used this session");
  set_new_entries(dir, opened, opened);
  link_program();
  check(entries_at(dir, opened, 1) == stored, "a second read in the same session leaves it alone");
  for (int i = 0; i < kFiles + kEmpty; i++) {
    char path[1024];
    entry_path(dir, i, path, sizeof path);
    remove(path);
  }
  SDL_GL_DestroyContext(context);
  SDL_DestroyWindow(window);
  SDL_Quit();
  printf(failures ? "FAILED\n" : "ok\n");
  return failures ? 1 : 0;
}
