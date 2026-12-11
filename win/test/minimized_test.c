#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

void* __w32_pe_open(const char* utf8_path);
void* __w32_pe_symbol(void* module, const char* name);

struct PowerThrottling {
  uint32_t version, control, state;
};

typedef int32_t(__attribute__((ms_abi)) * GetProcessInformationFn)(void*, int32_t, void*, uint32_t);

static GetProcessInformationFn g_get;
static int g_failed;

static void expect(int ok, const char* what) {
  if (!ok) {
    printf("FAILED: %s\n", what);
    g_failed = 1;
  }
}

static int read_state(struct PowerThrottling* out) {
  memset(out, 0, sizeof *out);
  out->version = 1;
  return g_get((void*)(intptr_t)-1, 4, out, sizeof *out) != 0;
}

int main(void) {
  void (*minimized)(int) = (void (*)(int))dlsym(RTLD_DEFAULT, "__w32_minimized");
  if (!minimized) {
    printf("FAILED: libc has no __w32_minimized, a minimized window keeps every thread at full speed\n");
    return 1;
  }
  void* kernel32 = __w32_pe_open("kernel32.dll");
  g_get = kernel32 ? (GetProcessInformationFn)__w32_pe_symbol(kernel32, "GetProcessInformation") : NULL;
  struct PowerThrottling before, down, up;
  if (!g_get || !read_state(&before)) {
    printf("skipped: this Windows cannot report power throttling (older than Windows 11)\n");
    minimized(1);
    minimized(0);
    printf("ok\n");
    return 0;
  }
  minimized(1);
  minimized(1);
  const int got_down = read_state(&down);
  minimized(0);
  const int got_up = read_state(&up);
  printf("control mask at start 0x%x, minimized 0x%x, restored 0x%x\n", before.control, down.control, up.control);
  expect(before.control & 1, "Blox7 starts opted out of execution speed throttling");
  expect(got_down && !(down.control & 1), "minimized, Windows decides the execution speed again");
  expect(got_down && (down.control & 4) == (before.control & 4), "minimized, timer requests are still honored");
  expect(got_down && down.state == 0, "minimized, nothing is throttled on purpose");
  expect(got_up && up.control == before.control && up.state == before.state, "restored, the start state is back");
  if (!g_failed) printf("ok\n");
  return g_failed;
}
