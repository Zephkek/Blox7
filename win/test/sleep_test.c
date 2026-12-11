#define _GNU_SOURCE
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <uchar.h>

void* __w32_pe_open(const char* utf8_path);
void* __w32_pe_symbol(void* module, const char* name);

typedef struct {
  uint32_t low, high;
} FileTime;
typedef struct {
  uint16_t year, month, weekday, day, hour, minute, second, ms;
} SystemTime;
typedef struct {
  uint32_t count, luid_low;
  int32_t luid_high;
  uint32_t attributes;
} OnePrivilege;
typedef void*(__attribute__((ms_abi)) * CurrentProcessFn)(void);
typedef int(__attribute__((ms_abi)) * OpenTokenFn)(void*, uint32_t, void**);
typedef int(__attribute__((ms_abi)) * LookupPrivilegeFn)(const char16_t*, const char16_t*, uint32_t*);
typedef int(__attribute__((ms_abi)) * AdjustPrivilegesFn)(void*, int, OnePrivilege*, uint32_t, void*, uint32_t*);
typedef uint32_t(__attribute__((ms_abi)) * LastErrorFn)(void);
typedef void(__attribute__((ms_abi)) * GetFileTimeFn)(FileTime*);
typedef int(__attribute__((ms_abi)) * ToSystemTimeFn)(const FileTime*, SystemTime*);
typedef int(__attribute__((ms_abi)) * SetSystemTimeFn)(const SystemTime*);

static int g_failed;

static void expect(int ok, const char* what) {
  if (!ok) {
    printf("FAILED: %s\n", what);
    g_failed = 1;
  }
}

static int64_t clock_ns(clockid_t c) {
  struct timespec t;
  clock_gettime(c, &t);
  return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

static void relative(clockid_t c, const char* name, int64_t ns) {
  struct timespec req = {(time_t)(ns / 1000000000), (long)(ns % 1000000000)};
  struct timespec rem = {1, 1};
  const int64_t a = clock_ns(CLOCK_MONOTONIC);
  const int r = clock_nanosleep(c, 0, &req, &rem);
  const int64_t slept = clock_ns(CLOCK_MONOTONIC) - a;
  char what[160];
  snprintf(what, sizeof what, "relative %s sleep of %.1f ms took %.3f ms of monotonic time", name, ns / 1e6, slept / 1e6);
  printf("%s\n", what);
  expect(r == 0 && slept >= ns && slept < ns + 50000000, what);
  expect(rem.tv_sec == 0 && rem.tv_nsec == 0, "a finished relative sleep leaves nothing remaining");
}

static void absolute(clockid_t c, const char* name, int64_t ns) {
  const int64_t deadline = clock_ns(c) + ns;
  struct timespec req = {(time_t)(deadline / 1000000000), (long)(deadline % 1000000000)};
  const int r = clock_nanosleep(c, TIMER_ABSTIME, &req, NULL);
  const int64_t late = clock_ns(c) - deadline;
  char what[160];
  snprintf(what, sizeof what, "absolute %s sleep ended %.3f ms after its deadline", name, late / 1e6);
  printf("%s\n", what);
  expect(r == 0 && late >= 0 && late < 50000000, what);
}

static GetFileTimeFn g_get_time;
static ToSystemTimeFn g_to_system_time;
static SetSystemTimeFn g_set_time;
static int64_t g_stepped_sleep;

static int shift_clock(int64_t ns) {
  FileTime ft;
  g_get_time(&ft);
  const uint64_t t = ((uint64_t)ft.high << 32 | ft.low) + (uint64_t)(ns / 100);
  ft.low = (uint32_t)t;
  ft.high = (uint32_t)(t >> 32);
  SystemTime st;
  return g_to_system_time(&ft, &st) && g_set_time(&st);
}

static int may_set_clock(void) {
  void* kernel32 = __w32_pe_open("kernel32.dll");
  void* advapi32 = __w32_pe_open("advapi32.dll");
  CurrentProcessFn current = (CurrentProcessFn)__w32_pe_symbol(kernel32, "GetCurrentProcess");
  LastErrorFn last_error = (LastErrorFn)__w32_pe_symbol(kernel32, "GetLastError");
  OpenTokenFn open_token = (OpenTokenFn)__w32_pe_symbol(advapi32, "OpenProcessToken");
  LookupPrivilegeFn lookup = (LookupPrivilegeFn)__w32_pe_symbol(advapi32, "LookupPrivilegeValueW");
  AdjustPrivilegesFn adjust = (AdjustPrivilegesFn)__w32_pe_symbol(advapi32, "AdjustTokenPrivileges");
  g_get_time = (GetFileTimeFn)__w32_pe_symbol(kernel32, "GetSystemTimeAsFileTime");
  g_to_system_time = (ToSystemTimeFn)__w32_pe_symbol(kernel32, "FileTimeToSystemTime");
  g_set_time = (SetSystemTimeFn)__w32_pe_symbol(kernel32, "SetSystemTime");
  if (!current || !last_error || !open_token || !lookup || !adjust || !g_get_time || !g_to_system_time || !g_set_time) return 0;
  void* token = NULL;
  OnePrivilege p = {1, 0, 0, 2};
  if (!open_token(current(), 0x28, &token) || !lookup(NULL, u"SeSystemtimePrivilege", &p.luid_low)) return 0;
  return adjust(token, 0, &p, 0, NULL, NULL) && last_error() == 0;
}

static void* stepped_sleeper(void* arg) {
  (void)arg;
  struct timespec req = {2, 0};
  const int64_t a = clock_ns(CLOCK_MONOTONIC);
  clock_nanosleep(CLOCK_REALTIME, 0, &req, NULL);
  g_stepped_sleep = clock_ns(CLOCK_MONOTONIC) - a;
  return NULL;
}

static void stepped(void) {
  if (!may_set_clock()) {
    printf("clock step check skipped, setting the clock needs admin\n");
    return;
  }
  pthread_t sleeper;
  pthread_create(&sleeper, NULL, stepped_sleeper, NULL);
  struct timespec half = {0, 500000000};
  nanosleep(&half, NULL);
  const int stepped_back = shift_clock(-5000000000ll);
  pthread_join(sleeper, NULL);
  if (stepped_back) shift_clock(5000000000ll);
  if (!stepped_back) {
    printf("clock step check skipped, SetSystemTime failed\n");
    return;
  }
  char what[160];
  snprintf(what, sizeof what, "relative CLOCK_REALTIME sleep of 2 s with the clock stepped back 5 s took %.3f s",
           g_stepped_sleep / 1e9);
  printf("%s\n", what);
  expect(g_stepped_sleep >= 2000000000 && g_stepped_sleep < 2500000000ll, what);
}

int main(int argc, char** argv) {
  const int64_t lengths[] = {300000, 3000000, 30000000};
  for (int i = 0; i < 3; i++) {
    relative(CLOCK_REALTIME, "CLOCK_REALTIME", lengths[i]);
    relative(CLOCK_MONOTONIC, "CLOCK_MONOTONIC", lengths[i]);
    absolute(CLOCK_REALTIME, "CLOCK_REALTIME", lengths[i]);
    absolute(CLOCK_MONOTONIC, "CLOCK_MONOTONIC", lengths[i]);
  }
  if (argc > 1 && strcmp(argv[1], "step") == 0) {
    stepped();
  } else {
    printf("clock step check skipped, run with step as admin in a vm, it moves the system clock\n");
  }
  printf(g_failed ? "FAILED\n" : "sleep checks passed\n");
  return g_failed;
}
