#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define PAGE 4096
#define REGION (1 << 20)
#define MAX_CHUNKS (1 << 19)

static void* g_chunks[MAX_CHUNKS];
static atomic_int g_chunk_count;
static atomic_int g_stop_hog;
static atomic_int g_hog_done;
static atomic_int g_exhausted;
static atomic_int g_go;
static int g_release_ms;

static long long now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

static int all_zero(const unsigned char* p, size_t len) {
  for (size_t i = 0; i < len; i += PAGE / 4)
    if (p[i]) return 0;
  return 1;
}

static int all_byte(const unsigned char* p, size_t len, unsigned char b) {
  for (size_t i = 0; i < len; i += PAGE / 4)
    if (p[i] != b) return 0;
  return 1;
}

static int zero_test(void) {
  const size_t len = 8 << 20;
  unsigned char* p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED) return 2;
  for (int round = 0; round < 200; round++) {
    memset(p, 0xab, len);
    if (madvise(p, len, MADV_DONTNEED) != 0 || !all_zero(p, len)) {
      printf("round %d: whole range not zero after MADV_DONTNEED\n", round);
      return 1;
    }
    memset(p, 0xcd, len);
    const size_t at = (size_t)(round % 97 + 1) * PAGE, part = (size_t)(round % 13 + 1) * 3 * PAGE;
    if (madvise(p + at, part, MADV_DONTNEED) != 0 || !all_zero(p + at, part) || !all_byte(p, at, 0xcd) ||
        !all_byte(p + at + part, len - at - part, 0xcd)) {
      printf("round %d: partial MADV_DONTNEED at %zu+%zu wrong\n", round, at, part);
      return 1;
    }
  }
  munmap(p, len);
  printf("zero: 200 rounds, whole and partial ranges read zero, the rest kept\n");
  return 0;
}

static void* hog(void* arg) {
  (void)arg;
  while (!atomic_load(&g_go)) usleep(100);
  while (!atomic_load(&g_stop_hog)) {
    const int n = atomic_load(&g_chunk_count);
    if (n >= MAX_CHUNKS) break;
    void* p = mmap(NULL, PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) {
      atomic_store(&g_exhausted, 1);
      continue;
    }
    g_chunks[n] = p;
    atomic_store(&g_chunk_count, n + 1);
  }
  atomic_store(&g_hog_done, 1);
  return NULL;
}

static void* releaser(void* arg) {
  (void)arg;
  while (!atomic_load(&g_exhausted)) usleep(1000);
  usleep((useconds_t)g_release_ms * 1000);
  atomic_store(&g_stop_hog, 1);
  while (!atomic_load(&g_hog_done)) usleep(100);
  const int n = atomic_load(&g_chunk_count);
  for (int i = 0; i < n; i++) munmap(g_chunks[i], PAGE);
  return NULL;
}

static int steal_test(int release_ms, int seconds) {
  g_release_ms = release_ms;
  unsigned char* region = mmap(NULL, REGION, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (region == MAP_FAILED) return 2;
  memset(region, 0x5a, REGION);
  printf("steal: region ready, starting the hog\n");
  fflush(stdout);
  pthread_t h, r;
  if (pthread_create(&h, NULL, hog, NULL) != 0) return 2;
  if (release_ms >= 0 && pthread_create(&r, NULL, releaser, NULL) != 0) return 2;
  atomic_store(&g_go, 1);
  const long long wait_until = now_ms() + 20000;
  while (!atomic_load(&g_exhausted) && now_ms() < wait_until) usleep(1000);
  if (!atomic_load(&g_exhausted)) {
    printf("steal: commit never ran out (%d chunks), no job limit?\n", atomic_load(&g_chunk_count));
    return 2;
  }
  const int held = atomic_load(&g_chunk_count);
  long long longest = 0, slow = 0;
  int rounds = 0;
  const long long end = now_ms() + seconds * 1000LL;
  while (now_ms() < end) {
    const long long t0 = now_ms();
    if (madvise(region, REGION, MADV_DONTNEED) != 0) {
      printf("steal: madvise failed: %s\n", strerror(errno));
      return 1;
    }
    const long long took = now_ms() - t0;
    if (took > longest) longest = took;
    if (took >= 5) slow++;
    if (!all_zero(region, REGION)) {
      printf("steal: round %d: region not zero after MADV_DONTNEED\n", rounds);
      return 1;
    }
    memset(region, 0x5a, REGION);
    rounds++;
  }
  printf("steal: %d rounds with %d hog chunks (%d MB), %lld rounds waited, longest madvise %lld ms\n", rounds, held,
         held * PAGE >> 20, slow, longest);
  return 0;
}

int main(int argc, char** argv) {
  const char* mode = argc > 1 ? argv[1] : "zero";
  if (strcmp(mode, "zero") == 0) return zero_test();
  if (strcmp(mode, "steal") == 0)
    return steal_test(argc > 2 ? atoi(argv[2]) : -1, argc > 3 ? atoi(argv[3]) : 4);
  printf("usage: madvise_test zero | steal [release ms, -1 = never] [seconds]\n");
  return 2;
}
