#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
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

static void* win_open(const char* path, uint32_t access, uint32_t share) {
  enum { kUtf8 = 65001, kOpenExisting = 3, kOpenLink = 0x200000 };
  void* kernel32 = __w32_pe_open("kernel32.dll");
  const WidenFn widen = (WidenFn)__w32_pe_symbol(kernel32, "MultiByteToWideChar");
  const CreateFileWFn create = (CreateFileWFn)__w32_pe_symbol(kernel32, "CreateFileW");
  char full[1024];
  uint16_t wide[1024];
  if (!widen || !create || __w32_win32_path(path, full, sizeof full) != 0 ||
      widen(kUtf8, 0, full, -1, wide, 1024) <= 0) {
    return (void*)(intptr_t)-1;
  }
  return create(wide, access, share, NULL, kOpenExisting, kOpenLink, NULL);
}

static void win_close(void* h) {
  const CloseHandleFn close_handle = (CloseHandleFn)__w32_pe_symbol(__w32_pe_open("kernel32.dll"), "CloseHandle");
  if (close_handle && h != (void*)(intptr_t)-1) close_handle(h);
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
  enum { kDelete = 0x10000, kShareAll = 7, kDispositionEx = 21 };
  const SetFileInformationFn set =
      (SetFileInformationFn)__w32_pe_symbol(__w32_pe_open("kernel32.dll"), "SetFileInformationByHandle");
  const int fd = make_file(at("probe"), "probe");
  if (fd >= 0) close(fd);
  void* h = set && fd >= 0 ? win_open(at("probe"), kDelete, kShareAll) : (void*)(intptr_t)-1;
  uint32_t delete_posix = 0x3;
  const int works = h != (void*)(intptr_t)-1 && set(h, kDispositionEx, &delete_posix, sizeof delete_posix);
  win_close(h);
  if (!works) unlink(at("probe"));
  return works;
}

static void rename_over_open(void) {
  const int held = make_file(at("current"), "old data");
  expect(held >= 0, "rename over open: create the file");
  const int next = make_file(at("next"), "new data");
  expect(next >= 0, "rename over open: create its replacement");
  if (next >= 0) close(next);
  expect(rename(at("next"), at("current")) == 0, "rename over open: rename over a file that is open");
  expect(access(at("next"), F_OK) != 0 && errno == ENOENT, "rename over open: the old name is gone");
  const int fresh = open(at("current"), O_RDONLY | O_CLOEXEC);
  expect(fresh >= 0 && reads(fresh, "new data"), "rename over open: the name opens the new file");
  expect(held >= 0 && reads(held, "old data"), "rename over open: the open fd still reads the old file");
  if (fresh >= 0) close(fresh);
  if (held >= 0) close(held);
  expect(unlink(at("current")) == 0, "rename over open: unlink");
}

static void rename_over_mapped(void) {
  const int fd = make_file(at("shown"), "mapped data");
  expect(fd >= 0 && ftruncate(fd, 65536) == 0, "rename over mapped: create");
  char* p = fd >= 0 ? mmap(NULL, 65536, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
  expect(p != MAP_FAILED, "rename over mapped: mmap");
  if (fd >= 0) close(fd);
  const int next = make_file(at("shown-next"), "fresh");
  expect(next >= 0, "rename over mapped: create its replacement");
  if (next >= 0) close(next);
  expect(rename(at("shown-next"), at("shown")) == 0, "rename over mapped: rename over a mapped file");
  const int again = open(at("shown"), O_RDONLY | O_CLOEXEC);
  expect(again >= 0 && reads(again, "fresh"), "rename over mapped: the name opens the new file");
  if (again >= 0) close(again);
  if (p != MAP_FAILED) {
    expect(memcmp(p, "mapped data", 11) == 0, "rename over mapped: the view still shows the old file");
    expect(munmap(p, 65536) == 0, "rename over mapped: munmap");
  }
  expect(unlink(at("shown")) == 0, "rename over mapped: unlink");
}

struct Reader {
  const char* path;
  int stop;
  int opened;
  int missed;
  int torn;
};

static void* read_loop(void* arg) {
  struct Reader* r = arg;
  while (!__atomic_load_n(&r->stop, __ATOMIC_ACQUIRE)) {
    const int fd = open(r->path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
      r->missed++;
      continue;
    }
    char buf[32] = "";
    if (pread(fd, buf, sizeof buf - 1, 0) <= 0 || buf[0] != 'v') r->torn++;
    r->opened++;
    close(fd);
  }
  return NULL;
}

static void rename_under_reader(int strict) {
  enum { kRenames = 2000 };
  char state[512], next[512];
  snprintf(state, sizeof state, "%s/state", g_dir);
  snprintf(next, sizeof next, "%s/state-next", g_dir);
  int fd = make_file(state, "v0");
  expect(fd >= 0, "reader: create the state file");
  if (fd >= 0) close(fd);
  struct Reader r = {state, 0, 0, 0, 0};
  pthread_t thread;
  const int started = pthread_create(&thread, NULL, read_loop, &r) == 0;
  expect(started, "reader: start the reading thread");
  int failed = 0;
  for (int i = 1; i <= kRenames; i++) {
    char text[16];
    snprintf(text, sizeof text, "v%d", i);
    fd = make_file(next, text);
    if (fd >= 0) close(fd);
    if (fd < 0 || rename(next, state) != 0) {
      failed++;
      unlink(next);
    }
  }
  __atomic_store_n(&r.stop, 1, __ATOMIC_RELEASE);
  if (started) pthread_join(thread, NULL);
  printf("reader: %d of %d renames failed, the file was opened %d times and missing %d times\n", failed, kRenames,
         r.opened, r.missed);
  expect(failed == 0, "reader: every rename over the file works while another thread reads it");
  expect(r.opened > 0, "reader: the reading thread opened the file");
  expect(r.torn == 0, "reader: the reading thread never sees a half written file");
  if (strict) expect(r.missed == 0, "reader: the name is never missing, windows replaces the file in one step");
  expect(unlink(state) == 0, "reader: unlink");
}

static int busy_error(int e) { return e == EBUSY || e == EACCES || e == EPERM; }

static void rename_held_source(void) {
  enum { kRead = (int)0x80000000, kShareReadWrite = 3, kRenames = 500 };
  char current[512], next[512];
  snprintf(current, sizeof current, "%s/held-current", g_dir);
  snprintf(next, sizeof next, "%s/held-next", g_dir);
  int fd = make_file(current, "v-old");
  if (fd >= 0) close(fd);
  fd = make_file(next, "v-new");
  if (fd >= 0) close(fd);
  void* scanner = win_open(next, (uint32_t)kRead, kShareReadWrite);
  expect(scanner != (void*)(intptr_t)-1, "held source: another program opens the new file");
  struct Reader r = {current, 0, 0, 0, 0};
  pthread_t thread;
  const int started = pthread_create(&thread, NULL, read_loop, &r) == 0;
  while (started && !__atomic_load_n(&r.opened, __ATOMIC_ACQUIRE)) usleep(100);
  int refused = 0;
  for (int i = 0; i < kRenames; i++) refused += rename(next, current) != 0 && busy_error(errno);
  __atomic_store_n(&r.stop, 1, __ATOMIC_RELEASE);
  if (started) pthread_join(thread, NULL);
  printf("held source: %d of %d renames refused, the target was missing %d times\n", refused, kRenames, r.missed);
  expect(refused == kRenames, "held source: the rename is refused while another program holds the new file");
  expect(r.missed == 0 && r.torn == 0, "held source: the old file stays in place all the time");
  win_close(scanner);
  expect(rename(next, current) == 0, "held source: the rename works once the file is free");
  fd = open(current, O_RDONLY | O_CLOEXEC);
  expect(fd >= 0 && reads(fd, "v-new"), "held source: and brings the new file");
  if (fd >= 0) close(fd);
  expect(unlink(current) == 0, "held source: unlink");
}

static void rename_held_target(void) {
  enum { kRead = (int)0x80000000, kShareReadWrite = 3 };
  int fd = make_file(at("kept"), "old data");
  if (fd >= 0) close(fd);
  fd = make_file(at("kept-next"), "new data");
  if (fd >= 0) close(fd);
  void* other = win_open(at("kept"), (uint32_t)kRead, kShareReadWrite);
  expect(other != (void*)(intptr_t)-1, "held target: another program opens the old file");
  expect(rename(at("kept-next"), at("kept")) != 0 && busy_error(errno),
         "held target: the rename is refused while a program that does not share deletes holds it");
  fd = open(at("kept"), O_RDONLY | O_CLOEXEC);
  expect(fd >= 0 && reads(fd, "old data"), "held target: the old file is still there");
  if (fd >= 0) close(fd);
  expect(access(at("kept-next"), F_OK) == 0, "held target: so is the new one");
  win_close(other);
  expect(rename(at("kept-next"), at("kept")) == 0, "held target: the rename works once it is free");
  expect(unlink(at("kept")) == 0, "held target: unlink");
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
    rename_over_open();
    rename_over_mapped();
    rename_under_reader(posix_delete_works());
    rename_held_source();
    rename_held_target();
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
