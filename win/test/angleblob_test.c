#include <GLES3/gl3.h>
#include <SDL3/SDL.h>
#include <dirent.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "angle_window.h"

int blox7_angle_blob_cache(const char* dir);

enum { kFiles = 40, kFileBytes = 3 << 20, kEmpty = 3000, kBurst = 40, kSlowMs = 20 };

static int failures;
static const char* g_dir;
static pid_t g_gl_thread;
static int g_linking, g_touched_while_linking, g_touched_elsewhere;
static int g_stored, g_stored_on_gl, g_disk_hangs, g_disk_ms;

int utimensat(int dir_fd, const char* path, const struct timespec times[2], int flags) {
  if (!times && g_dir && path && strncmp(path, g_dir, strlen(g_dir)) == 0) {
    if (gettid() != g_gl_thread) __atomic_add_fetch(&g_touched_elsewhere, 1, __ATOMIC_RELAXED);
    else if (__atomic_load_n(&g_linking, __ATOMIC_RELAXED)) __atomic_add_fetch(&g_touched_while_linking, 1, __ATOMIC_RELAXED);
  }
  return (int)syscall(__NR_utimensat, dir_fd, path, times, flags);
}

int rename(const char* from, const char* to) {
  if (g_dir && strncmp(to, g_dir, strlen(g_dir)) == 0) {
    const int on_gl = gettid() == g_gl_thread;
    if (on_gl) __atomic_add_fetch(&g_stored_on_gl, 1, __ATOMIC_RELAXED);
    while (!on_gl && __atomic_load_n(&g_disk_hangs, __ATOMIC_RELAXED)) usleep(1000);
    usleep((unsigned)__atomic_load_n(&g_disk_ms, __ATOMIC_RELAXED) * 1000);
    __atomic_add_fetch(&g_stored, 1, __ATOMIC_RELAXED);
  }
  return renameat(AT_FDCWD, from, AT_FDCWD, to);
}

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

static void link_program(int which) {
  static const char* vs = "#version 300 es\nin vec4 p;\nvoid main() { gl_Position = p * 0.5; }\n";
  char text[160];
  const char* fs = text;
  snprintf(text, sizeof text, "#version 300 es\nprecision mediump float;\nout vec4 o;\nvoid main() { o = vec4(%d.0 / 256.0); }\n",
           which + 1);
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

static int stored_since(int before) {
  int last = before, quiet = 0;
  for (int waited = 0; waited < 1500 && (last == before || quiet < 30); waited++) {
    usleep(10000);
    const int now = __atomic_load_n(&g_stored, __ATOMIC_RELAXED);
    quiet = now == last ? quiet + 1 : 0;
    last = now;
  }
  return last - before;
}

static int link_and_store(int which) {
  const int before = __atomic_load_n(&g_stored, __ATOMIC_RELAXED);
  link_program(which);
  return stored_since(before);
}

static void slow_disk(int entries) {
  char what[200];
  int before = __atomic_load_n(&g_stored, __ATOMIC_RELAXED);
  __atomic_store_n(&g_disk_hangs, 1, __ATOMIC_RELAXED);
  link_program(2);
  link_program(2);
  check(__atomic_load_n(&g_stored, __ATOMIC_RELAXED) == before, "a program links while the disk hangs");
  __atomic_store_n(&g_disk_hangs, 0, __ATOMIC_RELAXED);
  const int again = stored_since(before);
  snprintf(what, sizeof what, "linking it again before it is on the disk does not build it again (%d entries, %d expected)",
           again, entries);
  check(again == entries, what);
  before = __atomic_load_n(&g_stored, __ATOMIC_RELAXED);
  double started = now_ms();
  for (int i = 0; i < kBurst; i++) link_program(10 + i);
  const double fast = now_ms() - started;
  stored_since(before);
  before = __atomic_load_n(&g_stored, __ATOMIC_RELAXED);
  __atomic_store_n(&g_disk_ms, kSlowMs, __ATOMIC_RELAXED);
  started = now_ms();
  for (int i = 0; i < kBurst; i++) link_program(10 + kBurst + i);
  const double slow = now_ms() - started;
  const int burst = stored_since(before);
  __atomic_store_n(&g_disk_ms, 0, __ATOMIC_RELAXED);
  snprintf(what, sizeof what, "%d new programs take %.0f ms, %.0f ms with a disk that needs %d ms per entry", kBurst, fast,
           slow, kSlowMs);
  check(slow < fast + kBurst * entries * kSlowMs / 4, what);
  check(burst == kBurst * entries, "every one of them reaches the disk");
}

static int touched(const char* dir, time_t since, int expected) {
  for (int waited = 0; entries_at(dir, since, 0) != expected && waited < 500; waited++) usleep(10000);
  return entries_at(dir, since, 0) == expected;
}

static void small_folder(const char* dir) {
  check(blox7_angle_blob_cache(dir) == 1, "the cache opens");
  const time_t opened = time(NULL);
  const int entries = link_and_store(0);
  const int stored = set_new_entries(dir, opened - 1, opened - 10 * 86400);
  check(stored > 0 && stored == entries, "a linked program is stored, then made ten days old");
  __atomic_store_n(&g_linking, 1, __ATOMIC_RELAXED);
  link_program(0);
  __atomic_store_n(&g_linking, 0, __ATOMIC_RELAXED);
  sleep(3);
  check(g_touched_while_linking + __atomic_load_n(&g_touched_elsewhere, __ATOMIC_RELAXED) == 0 &&
            entries_at(dir, opened - 10 * 86400, 1) == stored,
        "a cache under half of 96 MB is read without marking anything");
  slow_disk(entries);
  check(g_stored_on_gl == 0, "nothing is stored on the GL thread");
}

static int small_folder_elsewhere(const char* bin, const char* dir) {
  char self[1024], small[1024];
  const ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
  self[n > 0 ? n : 0] = 0;
  snprintf(small, sizeof small, "%s/.small", dir);
  char* args[] = {self, (char*)bin, small, "small", NULL};
  pid_t pid;
  int status = 0;
  return n > 0 && posix_spawn(&pid, self, NULL, NULL, args, environ) == 0 && waitpid(pid, &status, 0) == pid &&
         WIFEXITED(status) && WEXITSTATUS(status) == 0;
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
  const int small = argc > 3 && strcmp(argv[3], "small") == 0;
  g_dir = dir;
  g_gl_thread = gettid();
  mkdir(dir, 0755);
  if (!small)
    check(small_folder_elsewhere(argv[1], dir), "a cache under half of 96 MB, in a second process, marks nothing");
  char* block = small ? NULL : calloc(1, kFileBytes);
  const time_t now = time(NULL);
  int written = block != NULL;
  for (int i = 0; written && i < kFiles; i++) written = write_entry(dir, i, block, now - (kFiles - i) * 3600);
  free(block);
  if (!small) check(written, "120 MB of cache entries, one hour apart");
  int empty = !small;
  for (int i = 0; empty && i < kEmpty; i++) {
    char path[1024];
    entry_path(dir, kFiles + i, path, sizeof path);
    FILE* f = fopen(path, "wb");
    const struct timespec times[2] = {{now - 600, 0}, {now - 600, 0}};
    empty = f && fclose(f) == 0 && utimensat(AT_FDCWD, path, times, 0) == 0;
  }
  if (!small) check(empty, "3000 empty entries ten minutes old");
  char leftover[1024];
  snprintf(leftover, sizeof leftover, "%s/%032x.1.2.tmp", dir, 7);
  if (!small) {
    FILE* f = fopen(leftover, "wb");
    if (f) fclose(f);
    check(access(leftover, F_OK) == 0, "a half written entry of an earlier run");
  }
  double started = now_ms();
  if (!small) check(entries_at(dir, 0, 0) == kFiles + kEmpty + 1, "every entry is listed");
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
  if (small) {
    small_folder(dir);
    SDL_GL_DestroyContext(context);
    SDL_DestroyWindow(window);
    SDL_Quit();
    printf(failures ? "FAILED\n" : "ok\n");
    return failures ? 1 : 0;
  }
  started = now_ms();
  check(blox7_angle_blob_cache(dir) == 1, "the cache opens");
  const double open_ms = now_ms() - started;
  char timing[160];
  snprintf(timing, sizeof timing, "opening it does not wait for the trim (%.2f ms, a stat of every entry takes %.2f ms)",
           open_ms, stat_ms);
  check(open_ms * 4 < stat_ms, timing);
  for (int waited = 0; (oldest_left(dir) || access(leftover, F_OK) == 0) && waited < 3000; waited++) usleep(10000);
  int oldest_gone = 1, newest_kept = 1, left = 0;
  for (int i = 0; i < kFiles; i++) {
    const int exists = entry_exists(dir, i);
    left += exists;
    if (i < 16 && exists) oldest_gone = 0;
    if (i >= 16 && !exists) newest_kept = 0;
  }
  printf("%d of %d entries left\n", left, kFiles);
  check(access(leftover, F_OK) != 0, "a half written entry of an earlier run is gone");
  check(oldest_gone, "the 16 oldest entries are gone");
  check(newest_kept, "the 24 newest entries are kept");
  check(left * (long long)kFileBytes <= 72ll << 20, "the folder is back under three quarters of 96 MB");
  const time_t opened = time(NULL);
  int entries = link_and_store(0);
  const int stored = set_new_entries(dir, opened - 1, opened - 10 * 86400);
  check(stored > 0 && stored == entries, "a linked program is stored, then made ten days old");
  entries = link_and_store(1);
  const int other = set_new_entries(dir, opened - 1, opened - 9 * 86400);
  check(other > 0 && other == entries, "another program is stored, then made nine days old");
  __atomic_store_n(&g_linking, 1, __ATOMIC_RELAXED);
  link_program(0);
  __atomic_store_n(&g_linking, 0, __ATOMIC_RELAXED);
  check(g_touched_while_linking == 0, "reading it back writes nothing to the disk on the GL thread");
  check(touched(dir, opened, stored) && __atomic_load_n(&g_touched_elsewhere, __ATOMIC_RELAXED) == stored,
        "another thread marks it as used this session");
  set_new_entries(dir, opened, opened);
  link_program(0);
  link_program(1);
  check(touched(dir, opened, stored + other), "the other program is marked as used this session");
  check(entries_at(dir, opened, 1) == stored, "a second read in the same session leaves the first one alone");
  check(g_stored_on_gl == 0, "nothing is stored on the GL thread");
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
