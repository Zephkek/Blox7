#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define FILES 400

void* __w32_pe_open(const char* utf8_path);
void* __w32_pe_symbol(void* module, const char* name);
int __w32_win32_path(const char* path, char* out, size_t capacity);

typedef int32_t(__attribute__((ms_abi)) * WidenFn)(uint32_t, uint32_t, const char*, int32_t, uint16_t*, int32_t);
typedef void*(__attribute__((ms_abi)) * CreateFileWFn)(const uint16_t*, uint32_t, uint32_t, void*, uint32_t, uint32_t, void*);
typedef int32_t(__attribute__((ms_abi)) * SetFileInformationFn)(void*, int32_t, void*, uint32_t);
typedef int32_t(__attribute__((ms_abi)) * CloseHandleFn)(void*);

static int g_failed;
static char g_dir[256];

static void expect(int ok, const char* what) {
  if (!ok) {
    printf("FAILED: %s (errno %d %s)\n", what, errno, strerror(errno));
    g_failed = 1;
  }
}

static int64_t now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static const char* at(const char* name) {
  static char path[4][512];
  static int next;
  char* p = path[next++ & 3];
  snprintf(p, sizeof path[0], "%s/%s", g_dir, name);
  return p;
}

static int make_file(const char* path, const char* text) {
  const int fd = open(path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
  if (fd < 0) return -1;
  if (write(fd, text, strlen(text)) != (ssize_t)strlen(text)) {
    close(fd);
    return -1;
  }
  return fd;
}

static int reads(int fd, const char* text) {
  char buf[64] = "";
  const ssize_t n = pread(fd, buf, sizeof buf - 1, 0);
  return n == (ssize_t)strlen(text) && memcmp(buf, text, (size_t)n) == 0;
}

static int trash_entries(void) {
  DIR* d = opendir("/.deleted");
  if (!d) return 0;
  int n = 0;
  for (struct dirent* e; (e = readdir(d));) n += strcmp(e->d_name, ".") && strcmp(e->d_name, "..");
  closedir(d);
  return n;
}

static void open_file(void) {
  const int fd = make_file(at("open"), "old data");
  expect(fd >= 0, "open: create");
  expect(unlink(at("open")) == 0, "open: unlink an open file");
  expect(access(at("open"), F_OK) != 0 && errno == ENOENT, "open: the name is gone");
  const int again = make_file(at("open"), "new data");
  expect(again >= 0, "open: create the same name again");
  expect(reads(fd, "old data"), "open: the old fd still reads the old file");
  expect(reads(again, "new data"), "open: the new file has its own data");
  close(fd);
  close(again);
  expect(unlink(at("open")) == 0, "open: unlink the new file");
}

static void mapped_file(void) {
  const int fd = make_file(at("mapped"), "mapped data");
  expect(fd >= 0 && ftruncate(fd, 65536) == 0, "mapped: create");
  char* p = mmap(NULL, 65536, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  expect(p != MAP_FAILED, "mapped: mmap");
  close(fd);
  if (p == MAP_FAILED) return;
  expect(unlink(at("mapped")) == 0, "mapped: unlink a mapped file");
  expect(access(at("mapped"), F_OK) != 0 && errno == ENOENT, "mapped: the name is gone");
  const int again = make_file(at("mapped"), "fresh");
  expect(again >= 0, "mapped: create the same name again");
  expect(memcmp(p, "mapped data", 11) == 0, "mapped: the view still shows the old file");
  p[0] = 'M';
  expect(munmap(p, 65536) == 0, "mapped: munmap");
  expect(reads(again, "fresh"), "mapped: the new file was not touched");
  close(again);
  expect(unlink(at("mapped")) == 0, "mapped: unlink the new file");
}

static void read_only_file(void) {
  const int fd = make_file(at("locked"), "x");
  expect(fd >= 0, "read-only: create");
  close(fd);
  expect(chmod(at("locked"), 0444) == 0, "read-only: chmod");
  expect(unlink(at("locked")) == 0, "read-only: unlink");
  expect(access(at("locked"), F_OK) != 0, "read-only: the name is gone");
}

static void links(void) {
  const int fd = make_file(at("target"), "target");
  expect(fd >= 0, "links: create the target");
  close(fd);
  expect(mkdir(at("folder"), 0700) == 0, "links: mkdir");
  expect(symlink("target", at("file-link")) == 0, "links: symlink to a file");
  expect(symlink(at("folder"), at("folder-link")) == 0, "links: symlink to a folder");
  expect(unlink(at("file-link")) == 0, "links: unlink the file link");
  expect(unlink(at("folder-link")) == 0, "links: unlink the folder link");
  struct stat st;
  expect(lstat(at("file-link"), &st) != 0 && lstat(at("folder-link"), &st) != 0, "links: both links are gone");
  expect(stat(at("target"), &st) == 0 && stat(at("folder"), &st) == 0, "links: the targets are still there");
  expect(unlink(at("folder")) != 0 && errno == EISDIR, "links: unlink of a folder is EISDIR");
  expect(unlinkat(AT_FDCWD, at("target"), AT_REMOVEDIR) != 0 && errno == ENOTDIR, "links: AT_REMOVEDIR on a file is ENOTDIR");
  expect(unlinkat(AT_FDCWD, at("folder"), AT_REMOVEDIR) == 0, "links: AT_REMOVEDIR removes the folder");
  expect(unlink(at("target")) == 0, "links: unlink the target");
  expect(unlink(at("target")) != 0 && errno == ENOENT, "links: a second unlink is ENOENT");
}

static double per_call_us(int (*fn)(int), int n) {
  const int64_t t0 = now_ns();
  for (int i = 0; i < n; i++) {
    if (fn(i) != 0) {
      printf("FAILED: call %d: %s\n", i, strerror(errno));
      g_failed = 1;
      return 0;
    }
  }
  return (now_ns() - t0) / 1e3 / n;
}

static int rename_one(int i) {
  char from[64], to[64];
  snprintf(from, sizeof from, "a%d", i);
  snprintf(to, sizeof to, "b%d", i);
  return rename(at(from), at(to));
}

static int unlink_one(int i) {
  char name[64];
  snprintf(name, sizeof name, "b%d", i);
  return unlink(at(name));
}

static int posix_delete_works(void) {
  enum { kUtf8 = 65001, kDelete = 0x10000, kShareAll = 7, kOpenExisting = 3, kOpenLink = 0x200000, kDispositionEx = 21 };
  void* kernel32 = __w32_pe_open("kernel32.dll");
  const WidenFn widen = (WidenFn)__w32_pe_symbol(kernel32, "MultiByteToWideChar");
  const CreateFileWFn create = (CreateFileWFn)__w32_pe_symbol(kernel32, "CreateFileW");
  const SetFileInformationFn set = (SetFileInformationFn)__w32_pe_symbol(kernel32, "SetFileInformationByHandle");
  const CloseHandleFn close_handle = (CloseHandleFn)__w32_pe_symbol(kernel32, "CloseHandle");
  const int fd = make_file(at("probe"), "probe");
  if (fd >= 0) close(fd);
  char path[1024];
  uint16_t wide[1024];
  void* h = (void*)(intptr_t)-1;
  if (widen && create && set && close_handle && fd >= 0 && __w32_win32_path(at("probe"), path, sizeof path) == 0 &&
      widen(kUtf8, 0, path, -1, wide, 1024) > 0)
    h = create(wide, kDelete, kShareAll, NULL, kOpenExisting, kOpenLink, NULL);
  uint32_t delete_posix = 0x3;
  const int works = h != (void*)(intptr_t)-1 && set(h, kDispositionEx, &delete_posix, sizeof delete_posix);
  if (h != (void*)(intptr_t)-1) close_handle(h);
  if (!works) unlink(at("probe"));
  return works;
}

static void speed(int strict) {
  for (int i = 0; i < FILES; i++) {
    char name[64];
    snprintf(name, sizeof name, "a%d", i);
    const int fd = make_file(at(name), "speed");
    if (fd < 0) {
      printf("FAILED: speed: create %s: %s\n", name, strerror(errno));
      g_failed = 1;
      return;
    }
    close(fd);
  }
  const double renamed = per_call_us(rename_one, FILES), unlinked = per_call_us(unlink_one, FILES);
  printf("speed: rename %.1f us, unlink %.1f us per file (%d files)\n", renamed, unlinked, FILES);
  if (strict && unlinked >= 0.75 * renamed) {
    printf("FAILED: speed: unlink takes %.0f%% of a rename, it still moves the file to the trash first\n",
           100 * unlinked / renamed);
    g_failed = 1;
  }
}

int main(int argc, char** argv) {
  const char* mode = argc > 1 ? argv[1] : "semantics";
  snprintf(g_dir, sizeof g_dir, "/tmp/unlink-test-%d", getpid());
  if (mkdir(g_dir, 0700) != 0) {
    printf("FAILED: mkdir %s: %s\n", g_dir, strerror(errno));
    return 1;
  }
  if (strcmp(mode, "semantics") == 0) {
    open_file();
    mapped_file();
    read_only_file();
    links();
    speed(0);
    expect(trash_entries() == 0, "nothing is left in the trash");
  } else if (strcmp(mode, "speed") == 0) {
    const int strict = posix_delete_works();
    if (!strict) printf("skipped: no POSIX delete on this Windows or drive (Windows 10 1607 and later on NTFS have it)\n");
    speed(strict);
  } else {
    printf("usage: unlink_test semantics | speed\n");
    return 2;
  }
  expect(rmdir(g_dir) == 0, "the test folder is empty at the end");
  if (!g_failed) printf("ok\n");
  return g_failed;
}
