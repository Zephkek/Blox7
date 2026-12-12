#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/sysinfo.h>
#include <time.h>
#include <unistd.h>

#define PAGE 4096
#define SLICE (160 << 10)
#define CALLS 200
#define OTHERS 3000
#define SPAN (1 << 20)
#define TAIL (64 << 10)
#define FLIPS 200

void* __w32_pe_open(const char* utf8_path);
void* __w32_pe_symbol(void* module, const char* name);

struct Mbi {
  void* base;
  void* allocation_base;
  uint32_t allocation_protect, pad0;
  size_t region_size;
  uint32_t state, protect, type, pad1;
};

typedef size_t(__attribute__((ms_abi)) * VirtualQueryFn)(const void*, struct Mbi*, size_t);

static int g_failed;
static char g_maps[16 << 20];
static void* g_others[OTHERS];
static volatile int g_stop;
static long g_pairs;
static unsigned char* g_span;
static pthread_mutex_t g_tail_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_tail_prot = PROT_READ | PROT_WRITE, g_tail_errno, g_want_flip;
static long g_flips, g_purges;

static void expect(int ok, const char* what) {
  if (!ok) {
    printf("FAILED: %s\n", what);
    g_failed = 1;
  }
}

static int64_t now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static uint64_t next_random(uint64_t* s) {
  *s ^= *s << 13;
  *s ^= *s >> 7;
  *s ^= *s << 17;
  return *s;
}

static void touch(volatile unsigned char* p, size_t len) {
  for (size_t i = 0; i < len; i += PAGE) p[i] = 1;
}

static int cmp64(const void* a, const void* b) {
  const int64_t x = *(const int64_t*)a, y = *(const int64_t*)b;
  return x < y ? -1 : x > y;
}

static int64_t median(int64_t* v, int n) {
  qsort(v, (size_t)n, sizeof *v, cmp64);
  return v[n / 2];
}

static size_t big_bytes(void) {
  struct sysinfo si;
  size_t bytes = (size_t)256 << 20;
  if (sysinfo(&si) == 0 && (size_t)si.freeram * si.mem_unit / 4 < bytes) bytes = (size_t)si.freeram * si.mem_unit / 4;
  return bytes / SLICE * SLICE;
}

static void map_others(void) {
  for (int i = 0; i < OTHERS; i++) {
    g_others[i] = mmap(NULL, 65536, (i & 1) ? PROT_READ : (PROT_READ | PROT_WRITE), MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (g_others[i] == MAP_FAILED) {
      printf("FAILED: mapping %d of %d small regions: %s\n", i, OTHERS, strerror(errno));
      exit(1);
    }
  }
}

static int64_t known_madvise_ns(void) {
  unsigned char* p = mmap(NULL, SLICE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  int64_t t[51];
  for (int i = 0; i < 51; i++) {
    touch(p, SLICE);
    const int64_t t0 = now_ns();
    madvise(p, SLICE, MADV_DONTNEED);
    t[i] = now_ns() - t0;
  }
  munmap(p, SLICE);
  return median(t, 51);
}

static int64_t known_mprotect_ns(void) {
  unsigned char* p = mmap(NULL, 256 << 10, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  touch(p, 256 << 10);
  int64_t t[51];
  for (int i = 0; i < 51; i++) {
    mprotect(p, 64 << 10, PROT_NONE);
    const int64_t t0 = now_ns();
    mprotect(p, 256 << 10, PROT_READ | PROT_WRITE);
    t[i] = now_ns() - t0;
  }
  munmap(p, 256 << 10);
  return median(t, 51);
}

static VirtualQueryFn virtual_query(void) {
  void* kernel32 = __w32_pe_open("kernel32.dll");
  return kernel32 ? (VirtualQueryFn)__w32_pe_symbol(kernel32, "VirtualQuery") : NULL;
}

static int64_t walk_ns(const void* mapping) {
  const VirtualQueryFn query = virtual_query();
  int64_t t[11];
  struct Mbi m;
  for (int i = 0; i < 11; i++) {
    const int64_t t0 = now_ns();
    if (!query || query(mapping, &m, sizeof m) != sizeof m) return 0;
    t[i] = now_ns() - t0;
  }
  return median(t, 11);
}

static void judge(const char* what, int64_t* t, int n, int64_t known, int64_t walk) {
  const int64_t limit = walk / 8 > 8 * known ? walk / 8 : 8 * known;
  int slow = 0;
  int64_t sum = 0, worst = 0;
  for (int i = 0; i < n; i++) {
    slow += t[i] > limit;
    sum += t[i];
    if (t[i] > worst) worst = t[i];
  }
  const int64_t mid = median(t, n);
  printf("%s: %d calls, median %.1f us, mean %.1f us, max %.2f ms, %d over %.1f us (known mapping %.1f us, walk %.1f us)\n",
         what, n, mid / 1e3, (double)sum / n / 1e3, worst / 1e6, slow, limit / 1e3, known / 1e3, walk / 1e3);
  if (slow > n / 10) {
    char line[256];
    snprintf(line, sizeof line, "%s: %d of %d calls walked windows' page tables", what, slow, n);
    expect(0, line);
  }
}

static int evict_test(void) {
  const size_t bytes = big_bytes();
  unsigned char* big = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (big == MAP_FAILED) return 2;
  touch(big, bytes);
  map_others();
  const int64_t known = known_madvise_ns(), walk = walk_ns(big);
  const size_t slices = bytes / SLICE;
  int64_t t[CALLS];
  for (int i = 0; i < CALLS; i++) {
    unsigned char* p = big + (slices - 1 - (size_t)i * (slices - 1) / CALLS) * SLICE;
    const int64_t t0 = now_ns();
    madvise(p, SLICE, MADV_DONTNEED);
    t[i] = now_ns() - t0;
    expect(p[0] == 0 && p[SLICE - 1] == 0, "evict: MADV_DONTNEED left data behind");
    touch(p, SLICE);
  }
  char what[96];
  snprintf(what, sizeof what, "evict: MADV_DONTNEED in %zu resident MB after %d newer mappings", bytes >> 20, OTHERS);
  judge(what, t, CALLS, known, walk);
  munmap(big, bytes);
  for (int i = 0; i < OTHERS; i++) munmap(g_others[i], 65536);
  return g_failed;
}

static void* churn(void* arg) {
  (void)arg;
  for (int64_t next = now_ns(); !__atomic_load_n(&g_stop, __ATOMIC_RELAXED); next += 100000) {
    while (now_ns() < next) {
    }
    void* p = mmap(NULL, 65536, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p != MAP_FAILED) munmap(p, 65536);
    __atomic_add_fetch(&g_pairs, 1, __ATOMIC_RELAXED);
  }
  return NULL;
}

static int churn_test(void) {
  const size_t half = big_bytes() / 2 / SLICE * SLICE, bytes = 2 * half;
  unsigned char* start = mmap(NULL, half, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (start == MAP_FAILED) return 2;
  unsigned char* big = mremap(start, half, bytes, MREMAP_MAYMOVE);
  if (big == MAP_FAILED) return 2;
  touch(big, bytes);
  const int64_t walk = walk_ns(big);
  unsigned char* small = mmap(NULL, SLICE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (small == MAP_FAILED) return 2;
  pthread_t thread;
  if (pthread_create(&thread, NULL, churn, NULL) != 0) return 2;
  while (__atomic_load_n(&g_pairs, __ATOMIC_RELAXED) < 100) usleep(1000);
  const size_t slices = bytes / SLICE;
  uint64_t seed = 0x9e3779b97f4a7c15ull;
  int64_t t[CALLS], known[CALLS];
  const long pairs = __atomic_load_n(&g_pairs, __ATOMIC_RELAXED);
  const int64_t started = now_ns();
  for (int i = 0; i < CALLS; i++) {
    touch(small, SLICE);
    const int64_t k0 = now_ns();
    madvise(small, SLICE, MADV_DONTNEED);
    known[i] = now_ns() - k0;
    unsigned char* p = big + (i ? next_random(&seed) % slices : 0) * SLICE;
    const int64_t t0 = now_ns();
    madvise(p, SLICE, MADV_DONTNEED);
    t[i] = now_ns() - t0;
    expect(p[0] == 0 && p[SLICE - 1] == 0, "churn: MADV_DONTNEED left data behind");
    touch(p, SLICE);
  }
  const double seconds = (now_ns() - started) / 1e9;
  __atomic_store_n(&g_stop, 1, __ATOMIC_RELAXED);
  pthread_join(thread, NULL);
  char what[128];
  snprintf(what, sizeof what, "churn: MADV_DONTNEED in %zu resident MB with %.0f mmap+munmap pairs/s elsewhere", bytes >> 20,
           (__atomic_load_n(&g_pairs, __ATOMIC_RELAXED) - pairs) / seconds);
  judge(what, t + 1, CALLS - 1, median(known + 1, CALLS - 1), walk);
  munmap(small, SLICE);
  munmap(big, bytes);
  return g_failed;
}

static void* flip_tail(void* arg) {
  (void)arg;
  setpriority(PRIO_PROCESS, 0, -11);
  while (!__atomic_load_n(&g_stop, __ATOMIC_RELAXED)) {
    usleep(500);
    __atomic_store_n(&g_want_flip, 1, __ATOMIC_RELAXED);
    pthread_mutex_lock(&g_tail_lock);
    const int prot = g_tail_prot == PROT_READ ? (PROT_READ | PROT_WRITE) : PROT_READ;
    if (mprotect(g_span + SPAN - TAIL, TAIL, prot) == 0) g_tail_prot = prot;
    else g_tail_errno = errno;
    __atomic_add_fetch(&g_flips, 1, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&g_tail_lock);
    __atomic_store_n(&g_want_flip, 0, __ATOMIC_RELAXED);
  }
  return NULL;
}

static int stale_test(void) {
  const VirtualQueryFn query = virtual_query();
  g_span = mmap(NULL, SPAN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  pthread_t thread;
  if (!query || g_span == MAP_FAILED || pthread_create(&thread, NULL, flip_tail, NULL) != 0) return 2;
  long rounds = 0;
  while (!g_failed && __atomic_load_n(&g_flips, __ATOMIC_RELAXED) < FLIPS) {
    mremap(g_span, SPAN, SPAN, 0);
    madvise(g_span, 64 << 10, MADV_DONTNEED);
    while (__atomic_load_n(&g_want_flip, __ATOMIC_RELAXED)) sched_yield();
    pthread_mutex_lock(&g_tail_lock);
    const int want = g_tail_prot, error = g_tail_errno;
    madvise(g_span + SPAN - TAIL, TAIL, MADV_DONTNEED);
    struct Mbi m;
    query(g_span + SPAN - TAIL, &m, sizeof m);
    pthread_mutex_unlock(&g_tail_lock);
    rounds++;
    if (error) {
      printf("FAILED: stale: mprotect of the tail: %s\n", strerror(error));
      g_failed = 1;
    } else if ((m.protect & 0xff) != (want == PROT_READ ? 0x02u : 0x04u)) {
      printf("FAILED: stale: at flip %ld MADV_DONTNEED made the %s tail protect 0x%x, a run learned before the last "
             "mprotect was kept\n",
             __atomic_load_n(&g_flips, __ATOMIC_RELAXED), want == PROT_READ ? "read-only" : "read-write", m.protect);
      g_failed = 1;
    }
  }
  __atomic_store_n(&g_stop, 1, __ATOMIC_RELAXED);
  pthread_join(thread, NULL);
  munmap(g_span, SPAN);
  if (!g_failed)
    printf("stale: %ld rounds of relearning a mapping while another thread flipped its tail %ld times, MADV_DONTNEED kept "
           "every protection\n",
           rounds, g_flips);
  return g_failed;
}

static void* purge(void* arg) {
  (void)arg;
  while (!__atomic_load_n(&g_stop, __ATOMIC_RELAXED)) {
    madvise(g_span, SPAN, MADV_DONTNEED);
    __atomic_add_fetch(&g_purges, 1, __ATOMIC_RELAXED);
  }
  return NULL;
}

static int purge_test(void) {
  g_span = mmap(NULL, SPAN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  pthread_t thread;
  if (g_span == MAP_FAILED || pthread_create(&thread, NULL, purge, NULL) != 0) return 2;
  long calls = 0, failed = 0;
  int first = 0;
  for (const int64_t until = now_ns() + 2000000000; calls < 20 || now_ns() < until; calls++) {
    if (mprotect(g_span, SPAN, PROT_READ | PROT_WRITE) != 0 && failed++ == 0) first = errno;
    sched_yield();
  }
  __atomic_store_n(&g_stop, 1, __ATOMIC_RELAXED);
  pthread_join(thread, NULL);
  munmap(g_span, SPAN);
  printf("purge: %ld mprotect calls on pages another thread purged %ld times, %ld failed\n", calls, g_purges, failed);
  if (failed) {
    printf("FAILED: purge: mprotect failed with %s while another thread purged the same pages\n", strerror(first));
    g_failed = 1;
  }
  return g_failed;
}

static int partial_test(void) {
  const size_t bytes = big_bytes();
  unsigned char* big = mmap(NULL, bytes, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (big == MAP_FAILED) return 2;
  for (size_t at = 0; at < bytes; at += SLICE) mprotect(big + at, SLICE, PROT_READ | PROT_WRITE);
  touch(big, bytes);
  const int64_t known = known_mprotect_ns(), walk = walk_ns(big);
  const size_t holes = bytes / 2 / (64 << 10);
  uint64_t seed = 31337;
  int64_t covering[CALLS], inside[CALLS];
  for (int i = 0; i < CALLS; i++) {
    unsigned char* hole = big + (next_random(&seed) % holes) * (64 << 10);
    mprotect(hole, 64 << 10, PROT_NONE);
    madvise(hole, 64 << 10, MADV_DONTNEED);
    int64_t t0 = now_ns();
    expect(mprotect(hole, 256 << 10, PROT_READ | PROT_WRITE) == 0, "partial: mprotect over the hole failed");
    covering[i] = now_ns() - t0;
    t0 = now_ns();
    expect(mprotect(hole + (64 << 10), 64 << 10, PROT_READ | PROT_WRITE) == 0, "partial: mprotect inside failed");
    inside[i] = now_ns() - t0;
    expect(hole[0] == 0 && hole[(256 << 10) - PAGE] == 1, "partial: pages lost their contents");
    touch(hole, 64 << 10);
  }
  judge("partial: mprotect RW over a 64 KB hole and 192 KB of a resident mapping", covering, CALLS, known, walk);
  judge("partial: mprotect RW of 64 KB already RW inside a resident mapping", inside, CALLS, known, walk);
  munmap(big, bytes);
  return g_failed;
}

static int wide_test(void) {
  enum { kPieces = 32, kPiece = 64 << 10 };
  const size_t bytes = big_bytes();
  unsigned char* big = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (big == MAP_FAILED) return 2;
  touch(big, bytes);
  const int64_t known = known_madvise_ns(), walk = walk_ns(big);
  const size_t spans = bytes / 2 / (kPieces * kPiece);
  uint64_t seed = 4242;
  int64_t t[CALLS];
  for (int i = 0; i < CALLS; i++) {
    unsigned char* span = big + (next_random(&seed) % spans) * kPieces * kPiece;
    for (int k = 0; k < kPieces; k += 2) mprotect(span + k * kPiece, kPiece, PROT_READ);
    expect(mprotect(span, kPieces * kPiece, PROT_READ | PROT_WRITE) == 0, "wide: mprotect over the pieces failed");
    unsigned char* p = span + (next_random(&seed) % kPieces) * kPiece;
    const int64_t t0 = now_ns();
    madvise(p, kPiece, MADV_DONTNEED);
    t[i] = now_ns() - t0;
    expect(p[0] == 0, "wide: MADV_DONTNEED left data behind");
    touch(p, kPiece);
  }
  char what[96];
  snprintf(what, sizeof what, "wide: MADV_DONTNEED after mprotect over %d pieces of %zu resident MB", kPieces, bytes >> 20);
  judge(what, t, CALLS, known, walk);
  munmap(big, bytes);
  return g_failed;
}

static size_t read_maps(void) {
  int fd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    printf("FAILED: open /proc/self/maps: %s\n", strerror(errno));
    exit(1);
  }
  size_t n = 0;
  ssize_t r;
  while (n < sizeof g_maps - 1 && (r = read(fd, g_maps + n, sizeof g_maps - 1 - n)) > 0) n += (size_t)r;
  close(fd);
  g_maps[n] = 0;
  return n;
}

static char perms_of(int prot) { return prot == (PROT_READ | PROT_WRITE) ? 'w' : prot == PROT_READ ? 'r' : '-'; }

static void check_maps(const unsigned char* base, const int* prot, size_t pages, int round) {
  static char seen[4096];
  memset(seen, 0, pages);
  read_maps();
  const uintptr_t lo = (uintptr_t)base, hi = lo + pages * PAGE;
  for (char* line = g_maps; *line;) {
    char* next = strchr(line, '\n');
    unsigned long long start, end;
    char perms[5] = "";
    if (sscanf(line, "%llx-%llx %4s", &start, &end, perms) == 3 && end > lo && start < hi) {
      const char got = perms[1] == 'w' ? 'w' : perms[0] == 'r' ? 'r' : '-';
      for (uintptr_t a = start > lo ? start : lo; a < end && a < hi; a += PAGE) seen[(a - lo) / PAGE] = got;
    }
    if (!next) break;
    line = next + 1;
  }
  for (size_t i = 0; i < pages; i++) {
    if (seen[i] == perms_of(prot[i])) continue;
    printf("FAILED: model: round %d, page %zu: maps says '%c', expected '%c'\n", round, i, seen[i] ? seen[i] : '?',
           perms_of(prot[i]));
    g_failed = 1;
    return;
  }
}

static int model_test(void) {
  enum { kPages = 4096, kRounds = 4000 };
  static int prot[kPages];
  static unsigned char value[kPages];
  unsigned char* base = mmap(NULL, (size_t)kPages * PAGE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (base == MAP_FAILED) return 2;
  map_others();
  uint64_t seed = 12345;
  static const int kProts[] = {PROT_NONE, PROT_READ, PROT_READ | PROT_WRITE};
  for (int round = 0; round < kRounds && !g_failed; round++) {
    const size_t at = next_random(&seed) % kPages;
    size_t n = 1 + next_random(&seed) % (next_random(&seed) % 4 ? 16 : 512);
    if (at + n > kPages) n = kPages - at;
    const int want = kProts[next_random(&seed) % 3];
    unsigned char* p = base + at * PAGE;
    switch (next_random(&seed) % 4) {
      case 0:
        if (mprotect(p, n * PAGE, want) != 0) {
          printf("FAILED: model: mprotect %zu pages: %s\n", n, strerror(errno));
          return 1;
        }
        for (size_t i = at; i < at + n; i++) prot[i] = want;
        break;
      case 1:
        if (mmap(p, n * PAGE, want, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != p) {
          printf("FAILED: model: MAP_FIXED %zu pages: %s\n", n, strerror(errno));
          return 1;
        }
        for (size_t i = at; i < at + n; i++) {
          prot[i] = want;
          value[i] = 0;
        }
        break;
      case 2:
        madvise(p, n * PAGE, MADV_DONTNEED);
        for (size_t i = at; i < at + n; i++) value[i] = 0;
        break;
      default:
        for (size_t i = at; i < at + n; i++) {
          if (prot[i] != (PROT_READ | PROT_WRITE)) continue;
          value[i] = (unsigned char)(round | 1);
          base[i * PAGE] = value[i];
        }
        break;
    }
    if (round % 97 == 0) check_maps(base, prot, kPages, round);
    for (size_t i = 0; i < kPages && !g_failed; i++) {
      if (prot[i] != PROT_NONE && base[i * PAGE] != value[i]) {
        printf("FAILED: model: round %d, page %zu holds %u, expected %u\n", round, i, base[i * PAGE], value[i]);
        g_failed = 1;
      }
    }
  }
  check_maps(base, prot, kPages, kRounds);
  munmap(base, (size_t)kPages * PAGE);
  for (int i = 0; i < OTHERS; i++) munmap(g_others[i], 65536);
  if (!g_failed) printf("model: %d random mprotect/MAP_FIXED/madvise/write rounds over %d pages match maps and memory\n", kRounds, kPages);
  return g_failed;
}

int main(int argc, char** argv) {
  const char* mode = argc > 1 ? argv[1] : "";
  int r = 2;
  if (strcmp(mode, "model") == 0) r = model_test();
  else if (strcmp(mode, "evict") == 0) r = evict_test();
  else if (strcmp(mode, "churn") == 0) r = churn_test();
  else if (strcmp(mode, "partial") == 0) r = partial_test();
  else if (strcmp(mode, "wide") == 0) r = wide_test();
  else if (strcmp(mode, "stale") == 0) r = stale_test();
  else if (strcmp(mode, "purge") == 0) r = purge_test();
  else printf("usage: runtable_test model | evict | churn | partial | wide | stale | purge\n");
  if (r == 0) printf("ok\n");
  return r;
}
