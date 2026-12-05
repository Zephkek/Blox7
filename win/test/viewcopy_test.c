#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define PAGE 4096
#define PAGES 64
#define MAX_CHUNKS (1 << 19)

static void* g_chunks[MAX_CHUNKS];

static int make_file(const char* path) {
  const int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
  if (fd < 0) return -1;
  unsigned char page[PAGE];
  for (int i = 0; i < PAGES; i++) {
    memset(page, i + 1, PAGE);
    if (write(fd, page, PAGE) != PAGE) return -1;
  }
  return fd;
}

static int page_is(const unsigned char* p, unsigned char b) {
  for (int i = 0; i < PAGE; i += 64)
    if (p[i] != b) return 0;
  return 1;
}

static int hole(int page) { return page >= 1 && page <= 41 && (page & 1); }

static int check_pages(const unsigned char* map, int last, int holes) {
  for (int i = 0; i < last; i++) {
    if (holes && hole(i)) continue;
    if (!page_is(map + (size_t)i * PAGE, (unsigned char)(i + 1))) {
      printf("page %d lost its data\n", i);
      return 0;
    }
  }
  return 1;
}

static int written_back(int fd, unsigned char* map, int page, unsigned char value) {
  map[(size_t)page * PAGE + 7] = value;
  if (msync(map + (size_t)page * PAGE, PAGE, MS_SYNC) != 0) return 0;
  unsigned char b = 0;
  return pread(fd, &b, 1, (off_t)page * PAGE + 7) == 1 && b == value;
}

static int pieces_test(void) {
  const int fd = make_file("/tmp/viewcopy-pieces.bin");
  if (fd < 0) return 2;
  unsigned char* map = mmap(NULL, PAGES * PAGE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (map == MAP_FAILED) return 2;
  for (int i = 1; i <= 41; i += 2) munmap(map + (size_t)i * PAGE, PAGE);
  void* fixed = mmap(map + 63 * PAGE, PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
  if (fixed == MAP_FAILED) {
    printf("pieces: MAP_FIXED over the view failed: %s\n", strerror(errno));
    return 1;
  }
  if (!check_pages(map, 63, 1)) return 1;
  if (!page_is(map + 63 * PAGE, 0)) {
    printf("pieces: the new anonymous page is not zero\n");
    return 1;
  }
  if (!written_back(fd, map, 0, 0xee) || !written_back(fd, map, 50, 0xdd)) {
    printf("pieces: a write to the copies did not reach the file\n");
    return 1;
  }
  printf("pieces: 22 pieces kept their data after MAP_FIXED, writes still reach the file\n");
  return 0;
}

static int oom_test(void) {
  const int fd = make_file("/tmp/viewcopy-oom.bin");
  if (fd < 0) return 2;
  unsigned char* map = mmap(NULL, PAGES * PAGE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (map == MAP_FAILED) return 2;
  if (!check_pages(map, PAGES, 0)) return 2;
  printf("oom: view ready, using up the commit\n");
  fflush(stdout);
  int n = 0;
  while (n < MAX_CHUNKS) {
    void* p = mmap(NULL, PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) break;
    g_chunks[n++] = p;
  }
  if (n == MAX_CHUNKS || n < 4) return 2;
  for (int i = 0; i < 3; i++) munmap(g_chunks[--n], PAGE);
  void* fixed = mmap(map + 63 * PAGE, PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
  const int err = errno;
  while (n > 0) munmap(g_chunks[--n], PAGE);
  if (fixed == MAP_FAILED) {
    printf("oom: MAP_FIXED refused: %s\n", strerror(err));
    if (!check_pages(map, PAGES, 0)) return 1;
    printf("oom: the view is untouched\n");
    return 0;
  }
  if (!check_pages(map, 63, 0) || !page_is(map + 63 * PAGE, 0)) return 1;
  printf("oom: MAP_FIXED worked and the copies kept their data\n");
  return 0;
}

int main(int argc, char** argv) {
  const char* mode = argc > 1 ? argv[1] : "pieces";
  if (strcmp(mode, "pieces") == 0) return pieces_test();
  if (strcmp(mode, "oom") == 0) return oom_test();
  printf("usage: viewcopy_test pieces | oom\n");
  return 2;
}
