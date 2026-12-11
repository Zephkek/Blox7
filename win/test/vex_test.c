#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <unistd.h>

typedef long (*RawFn)(long, long, long, long);

static RawFn g_raw[3];
static sem_t g_loaded;
static int g_failed;

static void expect(int ok, const char* what) {
  if (!ok) {
    printf("FAILED: %s\n", what);
    g_failed = 1;
  }
}

static void scan(const char* who) {
  char what[160];
  const long fd = g_raw[0](SYS_openat, AT_FDCWD, (long)"/proc/self/maps", O_RDONLY | O_CLOEXEC);
  struct statfs st;
  memset(&st, 0, sizeof st);
  const long fs = fd >= 0 && fd < 4096 ? g_raw[1](SYS_fstatfs, fd, (long)&st, 0) : -1;
  char text[4096];
  const long got = fd >= 0 && fd < 4096 ? g_raw[2](SYS_read, fd, (long)text, sizeof text - 1) : -1;
  text[got > 0 ? got : 0] = 0;
  printf("%s: openat %ld, fstatfs %ld (type %#lx), read %ld bytes\n", who, fd, fs, (unsigned long)st.f_type, got);
  snprintf(what, sizeof what, "%s: raw openat, fstatfs and read of /proc/self/maps answer as linux does", who);
  expect(fd >= 0 && fd < 4096 && fs == 0 && st.f_type == 0x9fa0 && got > 0 && strchr(text, '\n'), what);
  if (fd >= 0 && fd < 4096) close((int)fd);
  snprintf(what, sizeof what, "%s: raw getpid and gettid match libc", who);
  expect(g_raw[0](SYS_getpid, 0, 0, 0) == getpid() && g_raw[1](SYS_gettid, 0, 0, 0) == gettid(), what);
  snprintf(what, sizeof what, "%s: a raw call that fails returns -errno", who);
  expect(g_raw[2](SYS_openat, AT_FDCWD, (long)"/proc/self/no-such-file", O_RDONLY) == -ENOENT, what);
}

static void* early(void* arg) {
  (void)arg;
  sem_wait(&g_loaded);
  if (g_raw[0]) scan("thread started before libroblox loaded");
  return NULL;
}

static void* late(void* arg) {
  (void)arg;
  scan("thread started after libroblox loaded");
  return NULL;
}

int main(int argc, char** argv) {
  if (argc > 1 && strcmp(argv[1], "copy") == 0) setenv("BLOX7_W32_IMAGE", "copy", 1);
  sem_init(&g_loaded, 0, 0);
  pthread_t before, after;
  pthread_create(&before, NULL, early, NULL);
  char path[4096];
  snprintf(path, sizeof path, "%s", argv[0]);
  char* slash = strrchr(path, '/');
  snprintf(slash ? slash + 1 : path, sizeof path - (size_t)(slash ? slash + 1 - path : 0), "libroblox.so");
  void* library = dlopen(path, RTLD_NOW);
  for (int i = 0; library && i < 3; i++) {
    char name[16];
    snprintf(name, sizeof name, "vex_raw%d", i);
    g_raw[i] = (RawFn)dlsym(library, name);
  }
  expect(g_raw[0] && g_raw[1] && g_raw[2], "the fake libroblox.so loads with its three raw syscall sites");
  sem_post(&g_loaded);
  pthread_join(before, NULL);
  if (g_raw[0]) {
    scan("main thread");
    pthread_create(&after, NULL, late, NULL);
    pthread_join(after, NULL);
  }
  printf(g_failed ? "FAILED\n" : "raw syscall checks passed\n");
  return g_failed;
}
