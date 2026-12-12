#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

void* __w32_pe_open(const char* path);
void* __w32_pe_symbol(void* module, const char* name);
int __w32_win32_path(const char* path, char* out, size_t capacity);

#define MS __attribute__((ms_abi))
static int g_failed;

static void check(int ok, const char* what, double ms) {
  printf("%s %s (%.0f ms, errno %d)\n", ok ? "ok  " : "FAIL", what, ms, errno);
  if (!ok) g_failed = 1;
}

static double now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static void* kernel(const char* name) { return __w32_pe_symbol(__w32_pe_open("kernel32.dll"), name); }

static void* hold(const char* path, uint32_t share) {
  char win[1024];
  uint16_t wide[1024];
  if (__w32_win32_path(path, win, sizeof win) != 0) return NULL;
  ((int(MS*)(uint32_t, uint32_t, const char*, int, uint16_t*, int))kernel("MultiByteToWideChar"))(65001, 0, win, -1, wide, 1024);
  void* h = ((void*(MS*)(const uint16_t*, uint32_t, uint32_t, void*, uint32_t, uint32_t, void*))kernel("CreateFileW"))(
      wide, 0x80000000u, share, NULL, 3, 0x80, NULL);
  return h == (void*)(intptr_t)-1 ? NULL : h;
}

static void* let_go_later(void* h) {
  usleep(300000);
  ((int(MS*)(void*))kernel("CloseHandle"))(h);
  return NULL;
}

static void let_go(void* h) { ((int(MS*)(void*))kernel("CloseHandle"))(h); }

static void put(const char* path, const char* text) {
  const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0 || write(fd, text, strlen(text)) != (ssize_t)strlen(text)) perror(path);
  close(fd);
}

static int holds(const char* path, const char* text) {
  char got[64] = "";
  const int fd = open(path, O_RDONLY);
  const ssize_t n = fd < 0 ? -1 : read(fd, got, sizeof got - 1);
  close(fd);
  return n == (ssize_t)strlen(text) && !strcmp(got, text);
}

int main(void) {
  const char *a = "/tmp/held-a", *b = "/tmp/held-b";
  pthread_t thread;
  struct stat st;
  double t;
  mkdir("/tmp", 0700);
  put(a, "first");

  const struct {
    const char* what;
    uint32_t share;
    int flags;
  } opens[] = {{"reading waits for a program that shares nothing", 0, O_RDONLY},
               {"writing waits for a program that only lets others read", 1, O_WRONLY},
               {"making anew waits too", 1, O_WRONLY | O_CREAT | O_TRUNC}};
  for (int i = 0; i < 3; i++) {
    void* h = hold(a, opens[i].share);
    pthread_create(&thread, NULL, let_go_later, h);
    t = now_ms();
    errno = 0;
    const int fd = h ? open(a, opens[i].flags, 0600) : -1;
    t = now_ms() - t;
    check(fd >= 0 && t > 200 && t < 900, opens[i].what, t);
    close(fd);
    pthread_join(thread, NULL);
  }

  put(a, "new");
  put(b, "old");
  void* h = hold(b, 1);
  pthread_create(&thread, NULL, let_go_later, h);
  t = now_ms();
  errno = 0;
  int r = rename(a, b);
  t = now_ms() - t;
  check(h && r == 0 && t > 200 && t < 900 && holds(b, "new") && stat(a, &st) != 0, "replacing a held file waits", t);
  pthread_join(thread, NULL);

  put(a, "moved");
  unlink(b);
  h = hold(a, 1);
  pthread_create(&thread, NULL, let_go_later, h);
  t = now_ms();
  errno = 0;
  r = rename(a, b);
  t = now_ms() - t;
  check(h && r == 0 && t > 200 && t < 900 && holds(b, "moved"), "moving a held file waits", t);
  pthread_join(thread, NULL);

  h = hold(b, 1);
  pthread_create(&thread, NULL, let_go_later, h);
  t = now_ms();
  errno = 0;
  r = unlink(b);
  t = now_ms() - t;
  check(h && r == 0 && t > 200 && t < 900 && stat(b, &st) != 0, "deleting a held file waits", t);
  pthread_join(thread, NULL);

  put(a, "shared");
  h = hold(a, 7);
  t = now_ms();
  errno = 0;
  put(b, "replacement");
  r = rename(b, a);
  t = now_ms() - t;
  check(h && r == 0 && t < 100 && holds(a, "replacement"), "a file opened with full sharing costs no wait", t);
  let_go(h);

  h = hold(a, 0);
  t = now_ms();
  errno = 0;
  int fd = open(a, O_RDONLY);
  const int first = errno;
  t = now_ms() - t;
  check(h && fd < 0 && first == EBUSY && t < 4000, "a file that stays held is given up", t);
  t = now_ms();
  for (int i = 0; i < 100; i++) fd = open(a, O_RDONLY);
  t = now_ms() - t;
  check(fd < 0 && t < 100, "and later tries fail at once", t);
  let_go(h);
  check(holds(a, "replacement"), "it opens again once it is free", 0);
  t = now_ms();
  errno = 0;
  fd = open("/tmp/held-none", O_RDONLY);
  check(fd < 0 && errno == ENOENT, "a missing file is still missing", now_ms() - t);
  unlink(a);
  printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
