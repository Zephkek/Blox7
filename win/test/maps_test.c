#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <time.h>
#include <unistd.h>

static int g_failed;
static char g_maps[16 << 20];

static void expect(int ok, const char* what) {
  if (!ok) {
    printf("FAILED: %s\n", what);
    g_failed = 1;
  }
}

static double now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static size_t read_maps(double* ms) {
  const double t0 = now_ms();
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
  if (ms) *ms = now_ms() - t0;
  return n;
}

struct Line {
  uintptr_t start, end;
  uint64_t offset;
  unsigned major, minor;
  uint64_t inode;
  const char* path;
};

static int parse(const char* line, struct Line* out) {
  unsigned long long start, end, offset, inode;
  unsigned maj, min;
  int name = 0;
  if (sscanf(line, "%llx-%llx %*4s %llx %x:%x %llu %n", &start, &end, &offset, &maj, &min, &inode, &name) != 6) return 0;
  out->start = (uintptr_t)start;
  out->end = (uintptr_t)end;
  out->offset = offset;
  out->major = maj;
  out->minor = min;
  out->inode = inode;
  out->path = line + name;
  return 1;
}

static int find_line(uintptr_t addr, struct Line* out, char* path, size_t cap) {
  for (char* line = g_maps; *line;) {
    char* next = strchr(line, '\n');
    if (next) *next = 0;
    struct Line l;
    int hit = parse(line, &l) && addr >= l.start && addr < l.end;
    if (hit) {
      *out = l;
      snprintf(path, cap, "%s", l.path);
      out->path = path;
    }
    if (next) *next = '\n';
    if (hit) return 1;
    if (!next) break;
    line = next + 1;
  }
  return 0;
}

static int same_file(const struct Line* l, const char* path) {
  struct stat st;
  if (stat(path, &st) != 0) return 0;
  return l->major == major(st.st_dev) && l->minor == minor(st.st_dev) && l->inode == (uint64_t)st.st_ino;
}

static void every_file_line(const char* when) {
  int files = 0, wrong = 0;
  for (char* line = g_maps; *line;) {
    char* next = strchr(line, '\n');
    if (next) *next = 0;
    struct Line l;
    struct stat st;
    if (parse(line, &l) && l.path[0] == '/' && strstr(l.path, " (deleted)") == NULL && stat(l.path, &st) == 0) {
      files++;
      if (!same_file(&l, l.path)) {
        if (wrong++ < 5) printf("  %s: %s\n", when, line);
      }
    }
    if (next) *next = '\n';
    if (!next) break;
    line = next + 1;
  }
  char what[160];
  snprintf(what, sizeof what, "%s: %d of %d file lines match stat of their path", when, files - wrong, files);
  printf("%s\n", what);
  expect(files > 0 && wrong == 0, what);
}

static int file_lines(const char* maps, char* out, size_t cap) {
  int count = 0;
  size_t used = 0;
  out[0] = 0;
  for (const char* line = maps; *line;) {
    const char* next = strchr(line, '\n');
    const size_t len = next ? (size_t)(next - line) : strlen(line);
    const char* slash = memchr(line, '/', len);
    if (slash && used + len + 2 < cap) {
      memcpy(out + used, line, len);
      used += len;
      out[used++] = '\n';
      out[used] = 0;
      count++;
    }
    if (!next) break;
    line = next + 1;
  }
  return count;
}

static void write_file(const char* path, char fill) {
  unlink(path);
  int fd = open(path, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  if (fd < 0) {
    printf("FAILED: create %s: %s\n", path, strerror(errno));
    exit(1);
  }
  char block[65536];
  memset(block, fill, sizeof block);
  for (int i = 0; i < 4; i++) {
    if (write(fd, block, sizeof block) != (ssize_t)sizeof block) {
      printf("FAILED: write %s\n", path);
      exit(1);
    }
  }
  close(fd);
}

static void* map_file(const char* path, void* at, int shared) {
  int fd = open(path, shared ? O_RDWR | O_CLOEXEC : O_RDONLY | O_CLOEXEC);
  if (fd < 0) return MAP_FAILED;
  void* p = mmap(at, 4 * 65536, shared ? PROT_READ | PROT_WRITE : PROT_READ, (shared ? MAP_SHARED : MAP_PRIVATE) | (at ? MAP_FIXED : 0),
                 fd, 0);
  close(fd);
  return p;
}

static void replaced(const char* dir, int shared) {
  char path[512];
  snprintf(path, sizeof path, "%s/maps_test_%s.bin", dir, shared ? "shared" : "private");
  const char* kind = shared ? "MAP_SHARED" : "MAP_PRIVATE";
  char what[256], seen[1024];
  write_file(path, 'a');
  void* p = map_file(path, NULL, shared);
  if (p == MAP_FAILED) {
    printf("FAILED: %s mmap: %s\n", kind, strerror(errno));
    g_failed = 1;
    return;
  }
  struct stat first;
  stat(path, &first);
  read_maps(NULL);
  struct Line l;
  snprintf(what, sizeof what, "%s mapping shows the file and its inode", kind);
  expect(find_line((uintptr_t)p, &l, seen, sizeof seen) && strcmp(seen, path) == 0 && same_file(&l, path), what);
  munmap(p, 4 * 65536);
  void* reserve = shared ? NULL : mmap(p, 4 * 65536, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
  unlink(path);
  write_file(path, 'b');
  struct stat second;
  stat(path, &second);
  void* q = map_file(path, shared ? p : reserve, shared);
  if (q == MAP_FAILED && shared) q = map_file(path, NULL, shared);
  if (q == MAP_FAILED) {
    printf("FAILED: %s second mmap: %s\n", kind, strerror(errno));
    g_failed = 1;
    return;
  }
  printf("%s: replaced file has inode %" PRIu64 " (was %" PRIu64 "), mapped %s\n", kind, (uint64_t)second.st_ino,
         (uint64_t)first.st_ino, q == p ? "at the same address" : "elsewhere");
  read_maps(NULL);
  snprintf(what, sizeof what, "%s mapping of the replaced file shows the new inode", kind);
  expect(find_line((uintptr_t)q, &l, seen, sizeof seen) && strcmp(seen, path) == 0 && l.inode == (uint64_t)second.st_ino, what);
  munmap(q, 4 * 65536);
  read_maps(NULL);
  snprintf(what, sizeof what, "%s mapping is gone after munmap", kind);
  expect(!find_line((uintptr_t)q, &l, seen, sizeof seen) || strcmp(seen, path) != 0, what);
  unlink(path);
}

static void shared_offset(const char* dir) {
  char path[512], seen[1024];
  snprintf(path, sizeof path, "%s/maps_test_offset.bin", dir);
  write_file(path, 'c');
  const int fd = open(path, O_RDWR | O_CLOEXEC);
  void* p = fd < 0 ? MAP_FAILED : mmap(NULL, 65536, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 2 * 65536);
  if (fd >= 0) close(fd);
  if (p == MAP_FAILED) {
    printf("FAILED: MAP_SHARED at 128 KB into the file: %s\n", strerror(errno));
    g_failed = 1;
    return;
  }
  read_maps(NULL);
  struct Line l;
  const int found = find_line((uintptr_t)p, &l, seen, sizeof seen) && strcmp(seen, path) == 0;
  printf("MAP_SHARED at 128 KB into the file shows offset %llx\n", found ? (unsigned long long)l.offset : 0ull);
  expect(found && l.offset == 2 * 65536, "a MAP_SHARED view 128 KB into its file shows that offset");
  munmap(p, 65536);
  unlink(path);
}

int main(int argc, char** argv) {
  const char* dir = argc > 1 ? argv[1] : "/tmp";
  double first_ms, second_ms;
  const size_t first = read_maps(&first_ms);
  every_file_line("first read");
  static char copy[16 << 20];
  memcpy(copy, g_maps, first + 1);
  const size_t second = read_maps(&second_ms);
  every_file_line("second read");
  printf("first read %zu bytes in %.2f ms, second read %zu bytes in %.2f ms\n", first, first_ms, second, second_ms);
  static char files_first[1 << 20], files_second[1 << 20];
  const int n1 = file_lines(copy, files_first, sizeof files_first);
  const int n2 = file_lines(g_maps, files_second, sizeof files_second);
  expect(n1 > 0 && n1 == n2 && strcmp(files_first, files_second) == 0, "two reads in a row list the same file mappings");
  replaced(dir, 0);
  replaced(dir, 1);
  shared_offset(dir);
  read_maps(NULL);
  every_file_line("last read");
  printf(g_failed ? "FAILED\n" : "maps checks passed\n");
  return g_failed;
}
