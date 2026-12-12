#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <semaphore.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char** environ;

enum { kOpenat, kFstatfs, kRead, kCloseEof, kLseek, kCloseSeek, kReadAgain, kCloseFound, kCloseDone };

typedef long (*ScanFn)(long, long, long, long);
typedef long (*PlainFn)(void);
typedef long (*WaitFn)(int*, int, const struct timespec*);
typedef long (*WakeFn)(int*);
typedef void (*RegsFn)(unsigned long*);
typedef long (*DecoyFn)(long);

static const char* const kSites[] = {"vex_site_openat",     "vex_site_fstatfs",    "vex_site_read",
                                     "vex_site_close_eof",  "vex_site_lseek",      "vex_site_close_seek",
                                     "vex_site_read_again", "vex_site_close_found", "vex_site_close_done",
                                     "vex_site_gettid",     "vex_site_getpid",     "vex_site_futex_wait",
                                     "vex_site_futex_wake", "vex_site_paged",      "vex_site_edge",
                                     "vex_site_regs"};
enum { kSiteCount = sizeof kSites / sizeof kSites[0], kGettid = 9, kGetpid, kWait, kWake, kPaged, kEdge, kRegs };

static void* g_lib;
static ScanFn g_scan;
static PlainFn g_gettid, g_getpid, g_paged, g_edge;
static WaitFn g_wait;
static WakeFn g_wake;
static RegsFn g_regs;
static int g_trapped[kSiteCount];
static sem_t g_loaded;
static int g_failed;
static int g_word = 1;
static volatile int g_waiting;

static void expect(int ok, const char* who, const char* what) {
  if (!ok) {
    printf("FAILED: %s: %s\n", who, what);
    g_failed = 1;
  }
}

static int is_trap(const void* at) {
  const unsigned char* p = at;
  return p && p[0] == 0x0F && p[1] == 0x0B;
}

static void first_line(const char* text, long size, char* out, size_t cap) {
  size_t n = 0;
  while (n + 1 < cap && (long)n < size && text[n] != '\n') {
    out[n] = text[n];
    n++;
  }
  out[n] = 0;
}

static int noted(int ok, const char* who, const char* what) {
  if (who) expect(ok, who, what);
  return ok;
}

static int maps_scan(const char* who) {
  char buf[4096], line1[256], line2[256];
  const long fd = g_scan(kOpenat, 0, (long)"/proc/self/maps", 0);
  if (!noted(fd >= 0 && fd <= 4096, who, "raw openat of /proc/self/maps returns an fd")) return 0;
  struct statfs st;
  memset(&st, 0, sizeof st);
  int ok = noted(g_scan(kFstatfs, fd, (long)&st, 0) == 0 && st.f_type == 0x9fa0, who, "raw fstatfs says procfs");
  long got = g_scan(kRead, fd, (long)buf, sizeof buf), total = got > 0 ? got : 0;
  first_line(buf, got, line1, sizeof line1);
  while (got > 0) total += (got = g_scan(kRead, fd, (long)buf, sizeof buf)) > 0 ? got : 0;
  ok &= noted(got == 0 && total > 0 && strchr(line1, '-'), who, "raw reads walk the maps text to end of file");
  if (!noted(g_scan(kLseek, fd, 0, 0) == 0, who, "raw lseek to the start returns 0")) {
    g_scan(kCloseSeek, fd, 0, 0);
    return 0;
  }
  got = g_scan(kReadAgain, fd, (long)buf, sizeof buf);
  first_line(buf, got, line2, sizeof line2);
  ok &= noted(got > 0 && strcmp(line1, line2) == 0, who, "a raw read after the raw lseek starts over");
  while (got > 0) got = g_scan(kReadAgain, fd, (long)buf, sizeof buf);
  ok &= noted(got == 0, who, "the second pass reaches end of file");
  ok &= noted(g_scan(kCloseFound, fd, 0, 0) == 0, who, "raw close returns 0");
  if (who) {
    expect(g_scan(kCloseDone, fd, 0, 0) == -EBADF, who, "a second raw close says EBADF");
    expect(g_scan(kRead, fd, (long)buf, sizeof buf) == -EBADF, who, "a raw read of the closed fd says EBADF");
    expect(g_scan(kLseek, fd, 0, 0) == -EBADF, who, "a raw lseek of the closed fd says EBADF");
    expect(g_scan(kOpenat, 0, (long)"/proc/self/no-such-file", 0) == -ENOENT, who, "a failing raw openat says ENOENT");
  }
  return ok;
}

static void* futex_waiter(void* arg) {
  const struct timespec five = {5, 0};
  g_waiting = 1;
  *(long*)arg = g_wait(&g_word, 1, &five);
  return NULL;
}

static void checks(const char* who) {
  char what[160];
  maps_scan(who);
  if (g_trapped[kGettid] && g_trapped[kGetpid])
    expect(g_gettid() == gettid() && g_getpid() == getpid(), who, "raw gettid and getpid match libc");
  if (g_trapped[kWait] && g_trapped[kWake]) {
    const struct timespec ms = {0, 1000000};
    expect(g_wait(&g_word, 0, &ms) == -EAGAIN, who, "a raw futex wait on a changed word says EAGAIN");
    expect(g_wait(&g_word, 1, &ms) == -ETIMEDOUT, who, "a raw futex wait times out with ETIMEDOUT");
    pthread_t waiter;
    long waited = 1;
    g_waiting = 0;
    pthread_create(&waiter, NULL, futex_waiter, &waited);
    while (!g_waiting) usleep(1000);
    usleep(50000);
    const long woken = g_wake(&g_word);
    pthread_join(waiter, NULL);
    snprintf(what, sizeof what, "a raw futex wake wakes the raw waiter (woken %ld, wait returned %ld)", woken, waited);
    expect(woken == 1 && waited == 0, who, what);
  }
  if (g_trapped[kPaged] && g_trapped[kEdge])
    expect(g_paged() == getpid() && g_edge() == gettid(), who,
           "raw syscalls on later pages and across a page edge work");
  if (g_trapped[kRegs]) {
    unsigned long regs[4];
    g_regs(regs);
    snprintf(what, sizeof what, "rcx is the return address and r11 the flags (%#lx want %#lx, %#lx want %#lx)", regs[0],
             regs[3], regs[1], regs[2]);
    expect(regs[0] == regs[3] && regs[1] == regs[2], who, what);
  }
}

static void* early(void* arg) {
  (void)arg;
  sem_wait(&g_loaded);
  if (g_scan) checks("thread started before libroblox loaded");
  return NULL;
}

static void* late(void* arg) {
  (void)arg;
  checks("thread started after libroblox loaded");
  return NULL;
}

static int open_fds(void) {
  DIR* d = opendir("/proc/self/fd");
  int n = 0;
  for (struct dirent* e; d && (e = readdir(d));) n += e->d_name[0] != '.';
  if (d) closedir(d);
  return n;
}

static long data_pages(void) {
  char text[256] = {0};
  long size, resident, shared, code, lib, data = -1;
  const int fd = open("/proc/self/statm", O_RDONLY | O_CLOEXEC);
  if (fd >= 0 && read(fd, text, sizeof text - 1) > 0)
    sscanf(text, "%ld %ld %ld %ld %ld %ld", &size, &resident, &shared, &code, &lib, &data);
  if (fd >= 0) close(fd);
  return data;
}

static void flat(void) {
  char what[160];
  const int fds = open_fds();
  const long data = data_pages();
  int scans = 0;
  for (int i = 0; i < 200; i++) scans += maps_scan(NULL);
  const int fds_after = open_fds();
  const long data_after = data_pages();
  printf("200 scans: %d full, open fds %d -> %d, committed pages %ld -> %ld\n", scans, fds, fds_after, data,
         data_after);
  snprintf(what, sizeof what, "200 scans leave the fd count flat (%d -> %d, %d full scans)", fds, fds_after, scans);
  expect(fds_after == fds && scans == 200, "main thread", what);
  snprintf(what, sizeof what, "200 scans leave committed memory flat (%ld -> %ld pages)", data, data_after);
  expect(data > 0 && data_after - data < 512, "main thread", what);
}

static void path_next_to(const char* name, char* out, size_t cap) {
  const ssize_t n = readlink("/proc/self/exe", out, cap - 1);
  out[n > 0 ? n : 0] = 0;
  char* slash = strrchr(out, '/');
  snprintf(slash ? slash + 1 : out, cap - (size_t)(slash ? slash + 1 - out : 0), "%s", name);
}

static int odd_library(void) {
  char path[4096], said[512] = {0}, want[160], log[] = "/tmp/vex_odd_XXXXXX";
  path_next_to("odd/libroblox.so", path, sizeof path);
  const int capture = mkstemp(log), saved = dup(2);
  dup2(capture, 2);
  void* lib = dlopen(path, RTLD_NOW);
  dup2(saved, 2);
  close(saved);
  if (!lib) printf("dlopen: %s\n", dlerror());
  lseek(capture, 0, SEEK_SET);
  if (read(capture, said, sizeof said - 1) < 0) said[0] = 0;
  close(capture);
  unlink(log);
  const unsigned char* good = lib ? dlsym(lib, "vex_site_good") : NULL;
  const unsigned char* bare = lib ? dlsym(lib, "vex_site_bare") : NULL;
  const unsigned char* prefixed = lib ? dlsym(lib, "vex_site_prefixed") : NULL;
  const unsigned char* lost = lib ? dlsym(lib, "vex_site_lost") : NULL;
  Dl_info info;
  memset(&info, 0, sizeof info);
  if (bare) dladdr(bare, &info);
  printf("odd library said: %s", said[0] ? said : "nothing\n");
  expect(good && bare && prefixed && lost && info.dli_fbase, "odd library", "loads with its four syscall shapes");
  if (!good || !bare || !prefixed || !lost || !info.dli_fbase) return g_failed;
  snprintf(want, sizeof want, "[syscalls] libroblox.so: 1 raw syscalls trapped, 3 left alone, first at +0x%lx\n",
           (unsigned long)(bare - (const unsigned char*)info.dli_fbase));
  expect(strstr(said, want) != NULL, "odd library", "the load says loudly what it left alone");
  expect(is_trap(good), "odd library", "the syscall inside a function is trapped");
  expect(bare[0] == 0x0F && bare[1] == 0x05, "odd library", "the syscall outside every function is left alone");
  expect(prefixed[0] == 0x48 && prefixed[1] == 0x0F && prefixed[2] == 0x05, "odd library",
         "the prefixed syscall is left alone");
  expect(lost[0] == 0x0F && lost[1] == 0x05, "odd library", "the syscall after undecodable code is left alone");
  if (is_trap(good))
    expect(((PlainFn)dlsym(lib, "vex_good"))() == getpid(), "odd library", "the trapped one still works");
  printf(g_failed ? "FAILED\n" : "raw syscall checks passed\n");
  return g_failed;
}

static int compare_rvas(const void* a, const void* b) {
  const unsigned long x = *(const unsigned long*)a, y = *(const unsigned long*)b;
  return x < y ? -1 : x > y;
}

static void slurp(const char* path, char* text, size_t cap) {
  const int fd = open(path, O_RDONLY | O_CLOEXEC);
  const ssize_t got = fd >= 0 ? read(fd, text, cap - 1) : 0;
  text[got > 0 ? got : 0] = 0;
  if (fd >= 0) close(fd);
}

static void spill(const char* path, const char* text) {
  const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  const ssize_t wrote = fd >= 0 ? write(fd, text, strlen(text)) : -1;
  expect(wrote == (ssize_t)strlen(text), "cache", "the test can write the cache");
  if (fd >= 0) close(fd);
}

static int cache_mode(const char* mode) {
  const char* cache = "/.scans/libroblox.so.syscalls";
  char before[2048] = {0}, after[2048] = {0}, scanner[32] = {0}, rescanned[32] = {0}, id[160] = {0}, now[160] = {0};
  char path[4096], full[2048], what[160];
  unsigned long first = 0, rvas[kSiteCount];
  slurp(cache, before, sizeof before);
  sscanf(before, "%31s %159s %lx", scanner, id, &first);
  if (strcmp(mode, "cache-new") == 0) {
    unlink(cache);
  } else if (!id[0] || !first) {
    expect(0, mode, "an earlier cache-new run left a cache behind");
    return g_failed;
  } else if (strcmp(mode, "cache-subset") == 0) {
    snprintf(full, sizeof full, "%s %s %lx\n", scanner, id, first);
    spill(cache, full);
  } else if (strcmp(mode, "cache-bad") == 0) {
    snprintf(full, sizeof full, "%s %s %lx\n", scanner, id, first + 1);
    spill(cache, full);
  } else if (strcmp(mode, "cache-wrong") == 0) {
    snprintf(full, sizeof full, "%s %s %lx\n", scanner, id, first - 5);
    spill(cache, full);
  } else if (strcmp(mode, "cache-scanner") == 0) {
    snprintf(full, sizeof full, "%s %s %lx\n", scanner, id, first);
    full[0] = full[0] == '0' ? '1' : '0';
    spill(cache, full);
  } else {
    before[strlen(scanner) + 1] = before[strlen(scanner) + 1] == '0' ? '1' : '0';
    spill(cache, before);
  }
  path_next_to("libroblox.so", path, sizeof path);
  void* lib = dlopen(path, RTLD_NOW);
  Dl_info info;
  memset(&info, 0, sizeof info);
  int trapped = 0;
  for (int i = 0; lib && i < kSiteCount; i++) {
    const unsigned char* site = dlsym(lib, kSites[i]);
    if (site && !info.dli_fbase) dladdr(site, &info);
    trapped += is_trap(site);
    rvas[i] = site && info.dli_fbase ? (unsigned long)(site - (const unsigned char*)info.dli_fbase) : 0;
  }
  expect(lib && info.dli_fbase, mode, "the fake libroblox.so loads");
  if (!lib || !info.dli_fbase) return g_failed;
  if (strcmp(mode, "cache-subset") == 0) {
    snprintf(what, sizeof what, "a valid cache is trusted, only its one site is trapped (%d trapped)", trapped);
    expect(trapped == 1 && rvas[kGettid] == first && is_trap(dlsym(lib, kSites[kGettid])), mode, what);
    printf(g_failed ? "FAILED\n" : "raw syscall checks passed\n");
    return g_failed;
  }
  if (strcmp(mode, "cache-wrong") == 0) {
    const unsigned char* start = dlsym(lib, "vex_gettid");
    snprintf(what, sizeof what, "the mov the cache named is left as it was (%02x %02x)", start ? start[0] : 0,
             start ? start[1] : 0);
    expect(start && (unsigned long)(start - (const unsigned char*)info.dli_fbase) == first - 5 &&
               memcmp(start, "\xb8\xba\x00\x00\x00", 5) == 0,
           mode, what);
  }
  snprintf(what, sizeof what, "every site is trapped (%d of %d)", trapped, kSiteCount);
  expect(trapped == kSiteCount, mode, what);
  slurp(cache, after, sizeof after);
  sscanf(after, "%31s %159s", rescanned, now);
  qsort(rvas, kSiteCount, sizeof rvas[0], compare_rvas);
  int used = snprintf(full, sizeof full, "%s %s", rescanned, now);
  for (int i = 0; i < kSiteCount; i++) used += snprintf(full + used, sizeof full - (size_t)used, " %lx", rvas[i]);
  snprintf(full + used, sizeof full - (size_t)used, "\n");
  printf("%s: cache now %s", mode, after);
  expect(strlen(rescanned) == 16 && strlen(now) == 40 && strcmp(after, full) == 0, mode,
         "the cache holds the scanner, the build id and every site");
  if (strcmp(mode, "cache-new") != 0)
    expect(strcmp(rescanned, scanner) == 0 && strcmp(now, id) == 0, mode,
           "the rewritten cache has the real scanner and build id");
  printf(g_failed ? "FAILED\n" : "raw syscall checks passed\n");
  return g_failed;
}

static int scans_mode(void) {
  const char *isa = "/.scans/libroblox.so.isa", *syscalls = "/.scans/libroblox.so.syscalls";
  char path[4096], text[2048] = {0}, scanner[32] = {0}, id[160] = {0}, hex[80] = {0};
  char what[320];
  unsigned char head[52] = {0};
  unlink(isa);
  unlink(syscalls);
  path_next_to("libroblox.so", path, sizeof path);
  expect(dlopen(path, RTLD_NOW) != NULL, "scans", "the fake libroblox.so loads");
  const int fd = open(isa, O_RDONLY | O_CLOEXEC);
  const ssize_t got = fd >= 0 ? read(fd, head, sizeof head) : 0;
  if (fd >= 0) close(fd);
  slurp(syscalls, text, sizeof text);
  sscanf(text, "%31s %159s", scanner, id);
  unsigned long long isa_scanner = 0;
  unsigned size = 0;
  memcpy(&isa_scanner, head + 8, 8);
  memcpy(&size, head + 48, 4);
  for (unsigned i = 0; i < size && i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", head[16 + i]);
  printf("scans: code scan %016llx %s, syscall sites %s %s\n", isa_scanner, hex, scanner, id);
  snprintf(what, sizeof what,
           "the code scan and the syscall sites are kept side by side in /.scans under the library's build id "
           "(%016llx %s, %s %s)",
           isa_scanner, hex, scanner, id);
  expect(got == (ssize_t)sizeof head && memcmp(head, "blox7isa", 8) == 0 && isa_scanner && strlen(scanner) == 16 &&
             hex[0] && strcmp(hex, id) == 0,
         "scans", what);
  printf(g_failed ? "FAILED\n" : "raw syscall checks passed\n");
  return g_failed;
}

static void windows_path(const char* linux_path, char* out, size_t cap) {
  snprintf(out, cap, "%c:%s", linux_path[5] - 32, linux_path + 6);
  for (char* p = out; *p; p++)
    if (*p == '/') *p = '\\';
}

static void load_as(const char* self, const char* home, const char* log, char* logged, size_t cap) {
  char home_env[256], cache_env[256], log_env[4096 + 32];
  snprintf(home_env, sizeof home_env, "HOME=%s/home", home);
  snprintf(cache_env, sizeof cache_env, "BLOX7_CACHE_ROOT=%s/cache", home);
  memcpy(log_env, "BLOX7_W32_LOG=", 14);
  windows_path(log, log_env + 14, sizeof log_env - 14);
  size_t count = 0;
  while (environ[count]) count++;
  char** env = calloc(count + 4, sizeof *env);
  size_t used = 0;
  for (size_t i = 0; i < count; i++)
    if (strncmp(environ[i], "HOME=", 5) != 0 && strncmp(environ[i], "BLOX7_CACHE_ROOT=", 17) != 0 &&
        strncmp(environ[i], "BLOX7_W32_LOG=", 14) != 0)
      env[used++] = environ[i];
  env[used++] = home_env;
  env[used++] = cache_env;
  env[used] = log_env;
  unlink(log);
  char* child_argv[] = {(char*)self, "load", NULL};
  pid_t pid = 0;
  int status = 1;
  const int spawned = posix_spawn(&pid, self, NULL, NULL, child_argv, env);
  free(env);
  expect(spawned == 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0, home,
         "the fake libroblox.so loads in a child process");
  slurp(log, logged, cap);
  unlink(log);
}

static int canary_mode(void) {
  char self[4096], log[4096 + 16], canary[16384], launch[16384];
  const ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
  self[n > 0 ? n : 0] = 0;
  if (strncmp(self, "/mnt/", 5) != 0 || self[6] != '/') {
    expect(0, "canary", "the test runs from a /mnt/<drive>/ folder");
    return g_failed;
  }
  snprintf(log, sizeof log, "%s.w32log", self);
  unlink("/.scans/libroblox.so.isa");
  unlink("/.scans/libroblox.so.syscalls");
  load_as(self, "/tmp/vex-canary", log, canary, sizeof canary);
  load_as(self, "/tmp/vex-launch", log, launch, sizeof launch);
  printf("canary: %s, %s\n", strstr(canary, "code scan saved") ? "code scan saved" : "no code scan saved",
         strstr(canary, "raw syscalls trapped") ? "raw syscalls trapped" : "no raw syscalls trapped");
  printf("launch: %s, %s\n", strstr(launch, "code scan reused") ? "code scan reused" : "code scan not reused",
         strstr(launch, "sites from the cache") ? "sites from the cache" : "sites not from the cache");
  expect(strstr(canary, "code scan saved") && strstr(canary, "raw syscalls trapped"), "canary",
         "an update check with its own HOME and cache root scans libroblox and keeps both scans");
  expect(strstr(launch, "code scan reused") && strstr(launch, "sites from the cache"), "canary",
         "the next start with another HOME and cache root reuses both scans");
  printf(g_failed ? "FAILED\n" : "raw syscall checks passed\n");
  return g_failed;
}

int main(int argc, char** argv) {
  if (argc > 1 && strcmp(argv[1], "odd") == 0) return odd_library();
  if (argc > 1 && strcmp(argv[1], "scans") == 0) return scans_mode();
  if (argc > 1 && strcmp(argv[1], "canary") == 0) return canary_mode();
  if (argc > 1 && strcmp(argv[1], "load") == 0) {
    char path[4096];
    path_next_to("libroblox.so", path, sizeof path);
    return dlopen(path, RTLD_NOW) != NULL ? 0 : 1;
  }
  if (argc > 1 && strncmp(argv[1], "cache", 5) == 0) return cache_mode(argv[1]);
  if (argc > 1 && strcmp(argv[1], "copy") == 0) setenv("BLOX7_W32_IMAGE", "copy", 1);
  sem_init(&g_loaded, 0, 0);
  pthread_t before, after;
  pthread_create(&before, NULL, early, NULL);
  char path[4096];
  path_next_to("libroblox.so", path, sizeof path);
  g_lib = dlopen(path, RTLD_NOW);
  if (g_lib) {
    g_scan = (ScanFn)dlsym(g_lib, "vex_scan");
    g_gettid = (PlainFn)dlsym(g_lib, "vex_gettid");
    g_getpid = (PlainFn)dlsym(g_lib, "vex_getpid");
    g_wait = (WaitFn)dlsym(g_lib, "vex_futex_wait");
    g_wake = (WakeFn)dlsym(g_lib, "vex_futex_wake");
    g_regs = (RegsFn)dlsym(g_lib, "vex_regs");
    g_paged = (PlainFn)dlsym(g_lib, "vex_paged");
    g_edge = (PlainFn)dlsym(g_lib, "vex_edge");
  }
  expect(g_scan && g_gettid && g_getpid && g_wait && g_wake && g_regs && g_paged && g_edge, "main thread",
         "the fake libroblox.so loads with its syscall shapes");
  const unsigned char* edge = g_lib ? dlsym(g_lib, kSites[kEdge]) : NULL;
  expect(edge && ((unsigned long)edge & 4095) == 4095, "main thread",
         "vex_site_edge starts on the last byte of a page");
  for (int i = 0; g_lib && i < kSiteCount; i++) {
    char what[96];
    g_trapped[i] = is_trap(dlsym(g_lib, kSites[i]));
    snprintf(what, sizeof what, "%s is trapped", kSites[i]);
    expect(g_trapped[i], "main thread", what);
  }
  const unsigned char* imm = g_lib ? dlsym(g_lib, "vex_decoy_imm") : NULL;
  const DecoyFn decoy = g_lib ? (DecoyFn)dlsym(g_lib, "vex_decoy") : NULL;
  expect(imm && imm[0] == 0xB8 && imm[1] == 0 && imm[2] == 0 && imm[3] == 0x0F && imm[4] == 0x05, "main thread",
         "0f 05 inside an immediate is left alone");
  expect(decoy && decoy(0x50f) == 0x50f && decoy(1) == 0x050f050f050f050fL && decoy(0) == 0x050f0000, "main thread",
         "functions with 0f 05 inside their instructions still run");
  sem_post(&g_loaded);
  pthread_join(before, NULL);
  if (g_scan) {
    checks("main thread");
    pthread_create(&after, NULL, late, NULL);
    pthread_join(after, NULL);
    flat();
  }
  printf(g_failed ? "FAILED\n" : "raw syscall checks passed\n");
  return g_failed;
}
