#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

enum { kKb = 1 << 10, kMb = 1 << 20, kRw = PROT_READ | PROT_WRITE, kAnon = MAP_PRIVATE | MAP_ANONYMOUS };
static int g_failed;

static void check(int ok, const char* what) {
  printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) g_failed = 1;
}

static char* map(size_t size, int prot) {
  char* p = mmap(NULL, size, prot, kAnon, -1, 0);
  return p == MAP_FAILED ? NULL : p;
}

static long size_mb(void) {
  char line[256];
  long kb = -1;
  FILE* f = fopen("/proc/self/status", "r");
  while (f && fgets(line, sizeof line, f)) sscanf(line, "VmSize: %ld", &kb);
  if (f) fclose(f);
  return kb / 1024;
}

static int in_maps(const char* p) {
  char line[512];
  int found = 0;
  FILE* f = fopen("/proc/self/maps", "r");
  while (f && fgets(line, sizeof line, f)) {
    unsigned long start, end;
    if (sscanf(line, "%lx-%lx", &start, &end) == 2 && (uintptr_t)p >= start && (uintptr_t)p < end) found = 1;
  }
  if (f) fclose(f);
  return found;
}

static void trims(void) {
  const long before = size_mb();
  int lost = 0;
  for (int i = 0; i < 2000; i++) {
    char* p = map(8 * kMb, kRw);
    if (!p) {
      lost++;
      continue;
    }
    for (int at = 0; at < 8 * kMb; at += 2 * kMb) p[at] = 1;
    munmap(p, 3 * kMb);
    munmap(p + 7 * kMb, kMb);
    p[4 * kMb] = 2;
    munmap(p + 3 * kMb, 4 * kMb);
  }
  const long grown = size_mb() - before;
  printf("     2000 mappings of 8 MB unmapped in three pieces: %ld MB left behind, %d failed\n", grown, lost);
  check(!lost && grown < 64, "a mapping unmapped in pieces is gone in the end");
}

static void holes(void) {
  const long before = size_mb();
  for (int i = 0; i < 2000; i++) {
    char* q = map(8 * kMb, kRw);
    munmap(q + 4 * kMb, kMb);
    mprotect(q, 8 * kMb, PROT_READ);
    munmap(q, 4 * kMb);
    munmap(q + 5 * kMb, 3 * kMb);
  }
  check(size_mb() - before < 64, "nothing stays behind when mprotect meets a hole either");
  char* p = map(kMb, kRw);
  memset(p, 7, kMb);
  munmap(p + 256 * kKb, 256 * kKb);
  check(in_maps(p) && !in_maps(p + 300 * kKb) && in_maps(p + 600 * kKb), "/proc/self/maps shows the hole");
  char* hole = p + 260 * kKb;
  check(mmap(hole, 64 * kKb, kRw, kAnon | MAP_FIXED_NOREPLACE, -1, 0) == hole && hole[0] == 0, "a hole can be mapped again");
  hole[1] = 5;
  check(mmap(hole, 64 * kKb, kRw, kAnon | MAP_FIXED_NOREPLACE, -1, 0) == MAP_FAILED && errno == EEXIST && hole[1] == 5,
        "what is mapped stays (EEXIST)");
  check(mmap(hole, 64 * kKb, kRw, kAnon | MAP_FIXED, -1, 0) == hole && hole[1] == 0, "MAP_FIXED replaces it");
  check(p[0] == 7 && p[256 * kKb - 1] == 7 && p[512 * kKb] == 7, "the rest keeps its data");
  check(mprotect(p, kMb, PROT_READ) != 0 && errno == ENOMEM && !in_maps(p + 400 * kKb), "mprotect over a hole is ENOMEM and leaves the hole");
  check(mprotect(p, 256 * kKb, kRw) == 0 && (p[0] = 8) == 8 && p[512 * kKb] == 7, "and works on what is mapped");
  munmap(p, kMb);
  check(!in_maps(p) && !in_maps(p + 600 * kKb), "all of it unmaps");
  char* odd = p + 12 * kKb;
  char* got = mmap(odd, 100 * kKb, kRw, kAnon | MAP_FIXED, -1, 0);
  check(got == odd && odd[0] == 0, "MAP_FIXED works in free space at any page");
  if (got == odd) {
    memset(odd, 3, 100 * kKb);
    check(!in_maps(p), "and the pages before it stay unmapped");
    munmap(odd, 100 * kKb);
  }
  check(mmap(p, kMb, kRw, kAnon | MAP_FIXED, -1, 0) == p && p[12 * kKb] == 0, "the same place can be mapped again");
  munmap(p, kMb);
}

static void moves(void) {
  char* p = map(kMb, kRw);
  memset(p, 9, kMb);
  check(mremap(p, kMb, 256 * kKb, 0) == p && !in_maps(p + 512 * kKb), "mremap gives the tail back");
  check(mremap(p, 256 * kKb, 512 * kKb, 0) == p && p[0] == 9 && p[300 * kKb] == 0, "and grows into it again");
  munmap(p, 512 * kKb);
  char* room = map(kMb, PROT_NONE);
  mprotect(room, 256 * kKb, kRw);
  memset(room, 4, 256 * kKb);
  check(mremap(room, 256 * kKb, 512 * kKb, 0) == MAP_FAILED && errno == ENOMEM, "mremap does not grow into a neighbour (ENOMEM)");
  char* moved = mremap(room, 256 * kKb, 512 * kKb, MREMAP_MAYMOVE);
  check(moved != MAP_FAILED && moved != room && moved[0] == 4 && moved[256 * kKb - 1] == 4 && moved[256 * kKb] == 0,
        "it moves instead, with the data");
  if (moved != MAP_FAILED) munmap(moved, 512 * kKb);
  munmap(room, kMb);
}

static void* churn(void* arg) {
  unsigned seed = (unsigned)(uintptr_t)arg * 7919 + 1;
  intptr_t bad = 0;
  for (int i = 0; i < 1500; i++) {
    const int pages = 64 + rand_r(&seed) % 512, head = rand_r(&seed) % (pages / 3), tail = rand_r(&seed) % (pages / 3);
    char* p = map((size_t)pages * 4096, kRw);
    if (!p) return (void*)-1;
    char* mid = p + head * 4096;
    const int left = pages - head - tail;
    memset(p, i, (size_t)pages * 4096);
    if (head) munmap(p, (size_t)head * 4096);
    if (tail) munmap(mid + left * 4096, (size_t)tail * 4096);
    char* again = mid + (left / 2) * 4096;
    munmap(again, 4096);
    if (mmap(again, 4096, kRw, kAnon | MAP_FIXED, -1, 0) != again || again[0] != 0) bad++;
    for (int k = 0; k < left; k++) bad += mid + k * 4096 != again && mid[k * 4096] != (char)i;
    munmap(mid, (size_t)left * 4096);
  }
  return (void*)bad;
}

static void together(void) {
  pthread_t t[8];
  intptr_t bad = 0;
  const long before = size_mb();
  for (int i = 0; i < 8; i++) pthread_create(&t[i], NULL, churn, (void*)(intptr_t)i);
  for (int i = 0; i < 8; i++) {
    void* result;
    pthread_join(t[i], &result);
    bad += (intptr_t)result;
  }
  const long grown = size_mb() - before;
  printf("     8 threads, 12000 mappings cut in pieces: %ld wrong bytes or failures, %ld MB left behind\n", (long)bad, grown);
  check(bad == 0 && grown < 64, "many threads at once");
}

int main(void) {
  setvbuf(stdout, NULL, _IONBF, 0);
  trims();
  holes();
  moves();
  together();
  printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
