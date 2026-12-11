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

static int same(const struct PowerThrottling* a, const struct PowerThrottling* b) {
  return a->control == b->control && a->state == b->state;
}

int main(void) {
  void (*minimized)(int) = (void (*)(int))dlsym(RTLD_DEFAULT, "__w32_minimized");
  void (*game_loaded)(int) = (void (*)(int))dlsym(RTLD_DEFAULT, "__w32_game_loaded");
  if (!minimized) {
    printf("FAILED: libc has no __w32_minimized, a minimized window keeps every thread at full speed\n");
    return 1;
  }
  void* kernel32 = __w32_pe_open("kernel32.dll");
  g_get = kernel32 ? (GetProcessInformationFn)__w32_pe_symbol(kernel32, "GetProcessInformation") : NULL;
  struct PowerThrottling before, joining, loaded, restored, again, left;
  if (!g_get || !read_state(&before)) {
    printf("skipped: this Windows cannot report power throttling (older than Windows 11)\n");
    minimized(1);
    if (game_loaded) {
      game_loaded(1);
      game_loaded(0);
    }
    minimized(0);
    printf(game_loaded ? "ok\n" : "FAILED: libc has no __w32_game_loaded\n");
    return game_loaded ? 0 : 1;
  }
  minimized(1);
  minimized(1);
  const int got_joining = read_state(&joining);
  printf("control mask at start 0x%x, minimized while the game loads 0x%x\n", before.control, joining.control);
  expect(before.control & 1, "Blox7 starts opted out of execution speed throttling");
  expect(got_joining && same(&joining, &before), "minimized while the game loads, the loading screen keeps full speed");
  if (!game_loaded) {
    minimized(0);
    printf("FAILED: libc has no __w32_game_loaded, a loaded game cannot be told apart from a loading one\n");
    return 1;
  }
  game_loaded(1);
  game_loaded(1);
  const int got_loaded = read_state(&loaded);
  minimized(0);
  const int got_restored = read_state(&restored);
  minimized(1);
  const int got_again = read_state(&again);
  game_loaded(0);
  const int got_left = read_state(&left);
  minimized(0);
  printf("loaded while minimized 0x%x, restored 0x%x, minimized in game 0x%x, game gone while minimized 0x%x\n",
         loaded.control, restored.control, again.control, left.control);
  expect(got_loaded && !(loaded.control & 1), "the game loads while minimized, Windows decides the execution speed");
  expect(got_loaded && (loaded.control & 4) == (before.control & 4), "minimized, timer requests are still honored");
  expect(got_loaded && loaded.state == 0, "minimized, nothing is throttled on purpose");
  expect(got_restored && same(&restored, &before), "restored, full speed is back at once");
  expect(got_again && !(again.control & 1), "minimized in a loaded game, Windows decides again");
  expect(got_left && same(&left, &before), "the game gone while minimized, full speed is back at once");
  if (!g_failed) printf("ok\n");
  return g_failed;
}
