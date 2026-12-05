#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

static const useconds_t kSettle = 20000;
static int g_failed;

static void expect(int ok, const char* what) {
  if (!ok) {
    printf("FAILED: %s\n", what);
    g_failed = 1;
  }
}

static long long resident_pages(int fd, char* buf, size_t cap, int use_lseek) {
  ssize_t n;
  if (use_lseek) {
    if (lseek(fd, 0, SEEK_SET) != 0) return -1;
    n = read(fd, buf, cap - 1);
  } else {
    n = pread(fd, buf, cap - 1, 0);
  }
  if (n <= 0) return -1;
  buf[n] = 0;
  long long size = 0, resident = 0;
  return sscanf(buf, "%lld %lld", &size, &resident) == 2 ? resident : -1;
}

static long long mem_available_kb(int fd, char* buf, size_t cap) {
  const ssize_t n = pread(fd, buf, cap - 1, 0);
  if (n <= 0) return -1;
  buf[n] = 0;
  const char* line = strstr(buf, "MemAvailable:");
  long long kb = -1;
  return line && sscanf(line, "MemAvailable: %lld kB", &kb) == 1 ? kb : -1;
}

static char* touch(size_t mb) {
  volatile char* p = malloc(mb << 20);
  for (size_t at = 0; p && at < (mb << 20); at += 4096) p[at] = 1;
  return (char*)p;
}

int main(void) {
  char buf[8192];
  const long page_kb = sysconf(_SC_PAGESIZE) / 1024;
  const long long mb200 = 200 * 1024 / page_kb;
  const int statm = open("/proc/self/statm", O_RDONLY);
  const int meminfo = open("/proc/meminfo", O_RDONLY);
  const int status = open("/proc/self/status", O_RDONLY);
  const int late = open("/proc/self/statm", O_RDONLY);
  expect(statm >= 0 && meminfo >= 0 && status >= 0 && late >= 0, "the proc files open");
  if (g_failed) return 1;

  const long long r1 = resident_pages(statm, buf, sizeof buf, 0);
  const long long a1 = mem_available_kb(meminfo, buf, sizeof buf);
  char* first = touch(256);
  usleep(kSettle);
  const long long r2 = resident_pages(statm, buf, sizeof buf, 0);
  const long long late_first = resident_pages(late, buf, sizeof buf, 0);
  char* second = touch(256);
  usleep(kSettle);
  const long long a2 = mem_available_kb(meminfo, buf, sizeof buf);
  const long long r3 = resident_pages(statm, buf, sizeof buf, 1);
  printf("statm resident %lld -> %lld -> %lld MB, first read of an older fd %lld MB, MemAvailable %lld -> %lld MB\n",
         r1 * page_kb / 1024, r2 * page_kb / 1024, r3 * page_kb / 1024, late_first * page_kb / 1024, a1 / 1024,
         a2 / 1024);
  expect(first && second, "512 MB to touch");
  expect(r1 > 0 && r2 - r1 >= mb200, "pread at 0 on a kept statm fd sees 256 MB more resident");
  expect(late_first - r1 >= mb200, "the first read of a statm fd opened before the touch is fresh");
  expect(r3 - r2 >= mb200, "lseek to 0 and read on a kept statm fd sees 256 MB more resident");
  expect(a1 > 0 && a2 > 0 && a2 != a1, "pread at 0 on a kept meminfo fd gives a new MemAvailable");

  const ssize_t whole = pread(status, buf, sizeof buf - 1, 0);
  expect(whole > 64, "status reads");
  char* third = touch(128);
  char tail[8192];
  const ssize_t rest = pread(status, tail, sizeof tail, 50);
  expect(rest == whole - 50 && memcmp(tail, buf + 50, (size_t)rest) == 0,
         "a read past offset 0 continues the snapshot of the last read at 0");
  usleep(kSettle);
  const ssize_t again = pread(status, tail, sizeof tail - 1, 0);
  tail[again > 0 ? again : 0] = 0;
  buf[whole > 0 ? whole : 0] = 0;
  const char* rss_old = strstr(buf, "VmRSS:");
  const char* rss_new = strstr(tail, "VmRSS:");
  expect(rss_old && rss_new && strncmp(rss_old, rss_new, 30) != 0, "the next read at 0 shows the new VmRSS");

  free(first);
  free(second);
  free(third);
  close(statm);
  close(meminfo);
  close(status);
  close(late);
  if (g_failed) return 1;
  printf("ok\n");
  return 0;
}
