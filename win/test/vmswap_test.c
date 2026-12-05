#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static unsigned long long field_kb(const char* status, const char* name) {
  const char* at = strstr(status, name);
  return at ? strtoull(at + strlen(name), NULL, 10) : ~0ull;
}

static void sample(const char* when, unsigned long long* rss, unsigned long long* swap, unsigned long long* data) {
  static char status[16384];
  int fd = open("/proc/self/status", O_RDONLY | O_CLOEXEC);
  ssize_t n = fd >= 0 ? read(fd, status, sizeof status - 1) : -1;
  if (fd >= 0) close(fd);
  status[n > 0 ? n : 0] = 0;
  *rss = field_kb(status, "\nVmRSS:");
  *swap = field_kb(status, "\nVmSwap:");
  *data = field_kb(status, "\nVmData:");
  printf("%-6s VmRSS %6llu MB  VmSwap %6llu MB  VmData %6llu MB  RSS+swap %6llu MB\n", when, *rss / 1024, *swap / 1024,
         *data / 1024, (*rss + *swap) / 1024);
}

int main(int argc, char** argv) {
  setvbuf(stdout, NULL, _IONBF, 0);
  const size_t mb = argc > 1 ? strtoul(argv[1], NULL, 10) : 512;
  const unsigned wait_ms = argc > 2 ? (unsigned)strtoul(argv[2], NULL, 10) : 0;
  const size_t bytes = mb << 20;
  unsigned long long rss, swap, data;
  sample("before", &rss, &swap, &data);
  if (rss == ~0ull || swap == ~0ull || data == ~0ull) {
    printf("FAILED: /proc/self/status lacks VmRSS, VmSwap or VmData\n");
    return 1;
  }
  const unsigned long long base = rss + swap;
  unsigned char* block = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (block == MAP_FAILED) {
    printf("FAILED: mmap %zu MB\n", mb);
    return 1;
  }
  for (size_t at = 0; at < bytes; at += 4096) block[at] = (unsigned char)(at >> 12);
  if (wait_ms) usleep(wait_ms * 1000);
  sample("after", &rss, &swap, &data);
  const unsigned long long want = base + mb * 1024 * 15 / 16;
  int failed = 0;
  if (rss + swap < want) {
    printf("FAILED: RSS+swap went from %llu to %llu MB with %zu MB written\n", base / 1024, (rss + swap) / 1024, mb);
    failed = 1;
  }
  if (data < mb * 1024) {
    printf("FAILED: VmData %llu MB is below the %zu MB committed\n", data / 1024, mb);
    failed = 1;
  }
  for (size_t at = 0; at < bytes; at += 4096) {
    if (block[at] != (unsigned char)(at >> 12)) {
      printf("FAILED: page at +0x%zx lost its data\n", at);
      return 1;
    }
  }
  munmap(block, bytes);
  sample("freed", &rss, &swap, &data);
  printf(failed ? "FAILED\n" : "ok\n");
  return failed;
}
