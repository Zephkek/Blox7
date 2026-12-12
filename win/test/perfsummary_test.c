#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

void __w32_present_begin(void);
void __w32_frame_beat(void);
void __w32_present_pacing(int on);
void __w32_perf_shown(int shown);
void __w32_perf_finish(void);
void __w32_perf_pump(int64_t ns, int events, int moves, int step);
void __w32_perf_jni(const int64_t* objects, const int64_t* locals);
void* __w32_pe_open(const char* utf8_path);
void* __w32_pe_symbol(void* module, const char* name);
void stale_memset(void* to, int value, size_t size, uintptr_t stale, void* fill);

__asm__(".text\n"
        ".globl stale_memset\n"
        ".type stale_memset, @function\n"
        "stale_memset:\n"
        "  push %rcx\n"
        "  lea 1f(%rip), %rax\n"
        "  push %rax\n"
        "  jmp *%r8\n"
        "  .byte 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90\n"
        "1:\n"
        "  add $8, %rsp\n"
        "  ret\n"
        ".size stale_memset, .-stale_memset\n");

static int g_failed;
static char g_out[1 << 17];
static size_t g_out_used;
static int g_out_fd;
static volatile unsigned long g_sink;

struct Fake {
  void (*spin)(double);
  void (*copy)(double);
  void (*sleep)(double);
  void (*pace)(double);
  void (*wait)(double);
  void (*poll)(double);
  void (*join)(double);
};

static struct Fake g_roblox, g_peer;

static int load_fake(const char* program, const char* name, struct Fake* fake) {
  char path[4096];
  snprintf(path, sizeof path, "%s", program);
  char* slash = strrchr(path, '/');
  snprintf(slash ? slash + 1 : path, sizeof path - (size_t)(slash ? slash + 1 - path : 0), "%s", name);
  void* library = dlopen(path, RTLD_NOW);
  if (!library) return 0;
  fake->spin = (void (*)(double))dlsym(library, "roblox_spin");
  fake->copy = (void (*)(double))dlsym(library, "roblox_copy");
  fake->sleep = (void (*)(double))dlsym(library, "roblox_sleep");
  fake->pace = (void (*)(double))dlsym(library, "roblox_pace");
  fake->wait = (void (*)(double))dlsym(library, "roblox_wait");
  fake->poll = (void (*)(double))dlsym(library, "roblox_poll");
  fake->join = (void (*)(double))dlsym(library, "roblox_join");
  return fake->spin && fake->copy && fake->sleep && fake->pace && fake->wait && fake->poll && fake->join;
}

static void expect(int ok, const char* what) {
  if (!ok) {
    printf("FAILED: %s\n", what);
    g_failed = 1;
  }
}

static double now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static void sleep_ms(double ms) {
  const long long ns = (long long)(ms * 1e6);
  struct timespec t = {(time_t)(ns / 1000000000), (long)(ns % 1000000000)};
  nanosleep(&t, NULL);
}

static void spin(double ms) {
  const double end = now_ms() + ms;
  while (now_ms() < end) {
    for (unsigned long i = 0; i < 20000; i++) g_sink += i * 3;
  }
}

static void* read_output(void* unused) {
  (void)unused;
  ssize_t n;
  while ((n = read(g_out_fd, g_out + g_out_used, sizeof g_out - 1 - g_out_used)) > 0) g_out_used += (size_t)n;
  g_out[g_out_used] = 0;
  return NULL;
}

static void frame(double present_ms, double pacing_ms) {
  __w32_present_begin();
  sleep_ms(present_ms);
  __w32_frame_beat();
  __w32_present_pacing(1);
  sleep_ms(pacing_ms);
  __w32_present_pacing(0);
  g_roblox.spin(6);
  g_roblox.copy(2);
  spin(2);
}

static const char* line_with(const char* text) {
  const char* at = strstr(g_out, text);
  if (!at) return NULL;
  while (at > g_out && at[-1] != '\n') at--;
  return at;
}

static int count_of(const char* text) {
  int n = 0;
  for (const char* at = strstr(g_out, text); at; at = strstr(at + 1, text)) n++;
  return n;
}

static int in_line(const char* line, const char* text) {
  const char* end = line ? strchr(line, '\n') : NULL;
  const char* at = line ? strstr(line, text) : NULL;
  return at && (!end || at < end);
}

static double number_after(const char* line, const char* key) {
  return in_line(line, key) ? atof(strstr(line, key) + strlen(key)) : -1;
}

static double number_before(const char* line, const char* key) {
  if (!in_line(line, key)) return -1;
  const char* at = strstr(line, key);
  while (at > line && at[-1] != ' ') at--;
  return atof(at);
}

static int longest_has(double low, double high, const char* text) {
  const char* line = line_with("[perf] longest frames:");
  const char* end = line ? strchr(line, '\n') : NULL;
  for (const char* at = line ? strchr(line, ':') : NULL; at && (!end || at < end); at = strstr(at + 1, ", ")) {
    char entry[160];
    const char* stop = strstr(at + 1, ", ");
    if (!stop || (end && stop > end)) stop = end ? end : at + strlen(at);
    snprintf(entry, sizeof entry, "%.*s", (int)(stop - at), at);
    double ms = 0;
    if (sscanf(entry + 2, "%*s %lf ms", &ms) == 1 && ms >= low && ms <= high && strstr(entry, text)) return 1;
  }
  return 0;
}

static void frames_for(double ms) {
  const double start = now_ms();
  while (now_ms() - start < ms) frame(2, 3);
}

static void short_sleeps_and_maps(void) {
  for (int i = 0; i < 200; i++) sleep_ms(0.1);
  for (int i = 0; i < 3; i++) {
    char text[4096];
    const int fd = open("/proc/self/maps", O_RDONLY);
    while (fd >= 0 && read(fd, text, sizeof text) > 0) {
    }
    if (fd >= 0) close(fd);
  }
}

static void pump_turns(void) {
  static const int64_t objects = 1234, locals = 17;
  __w32_perf_jni(&objects, &locals);
  for (int i = 0; i < 19999; i++) __w32_perf_pump(20000, i % 4 == 0, i % 4 == 0 ? 3 : 0, i % 4);
  __w32_perf_pump(7 * 1000000, 1, 1, 3);
  __w32_perf_pump(7 * 1000000 - 1, 1, 1, 1);
}

static void run_steady(double seconds) {
  frames_for(seconds * 1000);
  pump_turns();
  short_sleeps_and_maps();
  __w32_present_begin();
  sleep_ms(300);
  __w32_frame_beat();
  frames_for(1000);
  sleep_ms(150);
  frames_for(1000);
  g_roblox.sleep(220);
  frame(2, 3);
  __w32_perf_shown(0);
  const double hidden = now_ms();
  while (now_ms() - hidden < 1500) {
    __w32_present_begin();
    __w32_frame_beat();
    sleep_ms(1);
  }
  __w32_perf_shown(1);
  frames_for(1000);
}

static void check_steady(void) {
  const char* system = line_with("[perf] system: ");
  expect(in_line(system, " cores ") && in_line(system, "RAM ") && in_line(system, " fs "), "the system line");
  expect(in_line(system, "frame cap roblox default"), "no frame cap is known without the launcher's settings");
  const char* session = line_with("[perf] session ");
  expect(session != NULL, "the session line");
  expect(number_after(session, " fps ") > 35 && number_after(session, " fps ") < 75, "fps fits frames of about 16 ms");
  expect(number_after(session, " p50 ") > 12 && number_after(session, " p50 ") < 25,
         "p50 fits frames of about 16 ms, the 1 ms frames while minimized are left out");
  expect(number_after(session, " max ") > 290 && number_after(session, " max ") < 1000,
         "the longest frame is the 300 ms present, not the minimized gap");
  expect(number_before(session, " hitches") >= 3, "the 300, 150 and 220 ms frames are hitches");
  expect(in_line(session, "minimized 0:01"), "the minimized time");
  const char* memory = session ? strstr(session, "[perf] memory ") : NULL;
  expect(number_after(memory, "spin sleep ") > 0, "short sleeps show up as sleep spin");
  expect(number_after(memory, "maps reads ") >= 3, "the three maps reads are counted");
  expect(number_after(memory, "longest ") > 0, "the longest maps read has a time");
  const char* input = session ? strstr(session, "[perf] input pump ") : NULL;
  const double turns = number_after(input, "input pump "), with_input = number_after(input, " turns/s, ");
  expect(turns > 0 && with_input > 0.23 * turns && with_input < 0.27 * turns, "a quarter of the pump turns had input");
  expect(number_after(input, "mouse moves ") > 2.8 * with_input && number_after(input, "mouse moves ") < 3.2 * with_input,
         "three mouse moves per turn with input");
  expect(number_after(input, "taking ") > 0.018 * turns && number_after(input, "taking ") < 0.024 * turns,
         "the pump time is about 20 us a turn");
  expect(number_after(input, "longest ") > 6.9 && number_after(input, "longest ") < 7.1, "the longest turn is 7 ms");
  expect(in_line(input, "longest 7.0 ms (input delivery), "), "the longest turn names the step that took it");
  expect(number_after(input, "jni objects ") == 1234 && number_after(input, "largest local frame ") == 17,
         "jni objects and the largest local frame");
  const char* render = session ? strstr(session, "[perf] render thread ") : NULL;
  const double roblox = number_after(render, " roblox "), ours = number_after(render, " ours ");
  expect(number_after(render, " busy ") > 40 && number_after(render, " busy ") <= 101,
         "the render thread is busy outside its sleeps");
  expect(number_after(render, ", present ") > 5 && number_after(render, ", present ") < 30,
         "present share fits 2 ms of 16 plus the 300 ms present");
  expect(number_after(render, ", pacing ") > 8 && number_after(render, ", pacing ") < 35,
         "pacing share fits 3 ms of 16");
  expect(roblox > 25 && roblox > ours, "libroblox and its memcpy count as roblox");
  expect(ours > 2, "the test's own loop counts as ours");
  expect(in_line(render, ", 1 over 250 ms"), "the render line counts the blocked present");
  expect(longest_has(300, 400, "present 30"), "the 300 ms present is named");
  expect(longest_has(210, 290, "waiting on roblox"), "a sleep inside libroblox is waiting on roblox");
  expect(longest_has(140, 200, " ours "), "a sleep in the test's own code is ours");
  expect(!longest_has(140, 200, "waiting on roblox"), "a sleep in the test's own code is not waiting on roblox");
  expect(count_of("[perf] one present call held the render thread 30") == 1, "the blocked present line");
  expect(line_with("[perf] verdict: ") != NULL, "the verdict line");
  const double each = number_after(line_with("[perf] sampler: "), " samples, ");
  expect(each > 0 && each < 2000, "a sample takes microseconds");
  expect(!line_with("[perf] sampler off"), "the sampler stays on");
}

static void run_unload(void) {
  void* kernel32 = __w32_pe_open("kernel32.dll");
  int (__attribute__((ms_abi)) * free_library)(void*) =
      (int (__attribute__((ms_abi)) *)(void*))__w32_pe_symbol(kernel32, "FreeLibrary");
  void* (__attribute__((ms_abi)) * loaded)(const char*) =
      (void* (__attribute__((ms_abi)) *)(const char*))__w32_pe_symbol(kernel32, "GetModuleHandleA");
  expect(free_library && loaded && !loaded("msimg32.dll"), "msimg32.dll is not loaded yet");
  uint8_t* dll = __w32_pe_open("msimg32.dll");
  expect(dll != NULL, "msimg32.dll loads");
  if (g_failed) return;
  uint32_t header, code;
  memcpy(&header, dll + 0x3c, sizeof header);
  memcpy(&code, dll + header + 24 + 20, sizeof code);
  const uintptr_t stale = (uintptr_t)dll + code + 0x100;
  void* fill = dlsym(RTLD_DEFAULT, "memset");
  const size_t size = 64 << 20;
  void* buffer = malloc(size);
  double start = now_ms();
  while (now_ms() - start < 1500) {
    __w32_present_begin();
    sleep_ms(1);
    __w32_frame_beat();
    spin(14);
  }
  expect(free_library(dll) != 0, "msimg32.dll unloads");
  expect(!loaded("msimg32.dll"), "msimg32.dll is gone");
  start = now_ms();
  while (now_ms() - start < 4000) {
    __w32_present_begin();
    __w32_frame_beat();
    for (int i = 0; i < 4; i++) stale_memset(buffer, i, size, stale, fill);
  }
  free(buffer);
}

static void check_unload(void) {
  const char* render = strstr(g_out, "[perf] session ");
  render = render ? strstr(render, "[perf] render thread ") : NULL;
  expect(render != NULL, "the session block after a dll unloaded under a stale stack word");
  expect(number_after(render, " ours ") > 50, "memset called from the test's own code counts as ours");
}

static void* present_then_exit(void* unused) {
  (void)unused;
  const double start = now_ms();
  while (now_ms() - start < 2000) {
    __w32_present_begin();
    sleep_ms(2);
    __w32_frame_beat();
    spin(10);
  }
  return NULL;
}

static void run_exit(void) {
  pthread_t thread;
  pthread_create(&thread, NULL, present_then_exit, NULL);
  pthread_join(thread, NULL);
  sleep_ms(2000);
}

static void check_exit(void) {
  const char* session = line_with("[perf] session ");
  const char* render = session ? strstr(session, "[perf] render thread ") : NULL;
  expect(render != NULL, "the session block after the render thread exited");
  expect(!line_with("[perf] sampler off"), "an exited render thread does not turn the sampler off");
  expect(number_after(render, " stalled ") >= 0 && number_after(render, " stalled ") < 20,
         "the time after the render thread exited is not counted as stalled");
}

static void run_waits(const struct Fake* fake) {
  void (*waits[])(double) = {fake->sleep, fake->wait, fake->poll, fake->join};
  for (int i = 0; i < 4; i++) {
    const double start = now_ms();
    while (now_ms() - start < 1500) {
      __w32_present_begin();
      __w32_frame_beat();
      fake->spin(4);
      waits[i](8);
    }
  }
}

static void check_waits(int roblox) {
  const char* render = line_with("[perf] render thread ");
  const double waiting = number_after(render, " waiting on roblox ");
  if (roblox) {
    expect(waiting > 50, "sleep, futex, poll and join waits inside libroblox are waiting on roblox");
    expect(in_line(line_with("[perf] verdict: "), "Roblox's own frame cap or scheduling"),
           "frames held by roblox's own waits are blamed on roblox");
  } else {
    expect(waiting < 2, "the same waits in another library are not waiting on roblox");
    expect(number_after(render, " ours ") > 90, "the same waits in another library are ours");
  }
}

static void run_blocked(void) {
  const double start = now_ms();
  while (now_ms() - start < 6000) {
    __w32_present_begin();
    sleep_ms(260);
    __w32_frame_beat();
    spin(20);
  }
}

static void check_blocked(void) {
  expect(count_of("[perf] one present call held the render thread") == 1, "one blocked present line per report");
  const char* render = line_with("[perf] render thread ");
  expect(number_before(render, " over 250 ms") >= 15, "the render line counts every blocked present");
  expect(in_line(line_with("[perf] verdict: "), "waiting on the gpu or the display"), "blocked presents are not a cap");
}

static void run_cap(void) {
  setenv("BLOX7_FRAME_RATE_LIMIT", "144", 1);
  setenv("BLOX7_ROBLOX_FRAMERATE_CAP", "60", 1);
  const double start = now_ms();
  while (now_ms() - start < 6000) {
    __w32_present_begin();
    sleep_ms(1);
    __w32_frame_beat();
    g_roblox.spin(3);
    g_roblox.pace(60);
  }
}

static void check_cap(void) {
  expect(in_line(line_with("[perf] system: "), "frame cap 60,"), "the facts line has the effective frame cap");
  expect(in_line(line_with("[perf] verdict: "), "held at the 60 fps limit"), "the verdict names the frame cap");
  const char* render = line_with("[perf] render thread ");
  expect(number_after(render, " waiting on roblox ") > 40, "roblox's frame limiter sleep is waiting on roblox");
}

int main(int argc, char** argv) {
  const char* mode = argc > 1 ? argv[1] : "steady";
  expect(load_fake(argv[0], "libroblox.so", &g_roblox), "the fake libroblox.so loads");
  expect(load_fake(argv[0], "libpeer.so", &g_peer), "the same code as libpeer.so loads");
  if (g_failed) return 1;

  int fds[2];
  expect(pipe(fds) == 0, "a pipe for stderr");
  const int saved = dup(2);
  dup2(fds[1], 2);
  close(fds[1]);
  g_out_fd = fds[0];
  pthread_t reader;
  pthread_create(&reader, NULL, read_output, NULL);

  if (strcmp(mode, "unload") == 0) run_unload();
  else if (strcmp(mode, "roblox-waits") == 0) run_waits(&g_roblox);
  else if (strcmp(mode, "peer-waits") == 0) run_waits(&g_peer);
  else if (strcmp(mode, "exit") == 0) run_exit();
  else if (strcmp(mode, "blocked") == 0) run_blocked();
  else if (strcmp(mode, "cap") == 0) run_cap();
  else run_steady(argc > 2 ? atof(argv[2]) : 8);
  __w32_perf_finish();

  dup2(saved, 2);
  close(saved);
  pthread_join(reader, NULL);
  close(fds[0]);
  fputs(g_out, stdout);

  if (strcmp(mode, "unload") == 0) check_unload();
  else if (strcmp(mode, "roblox-waits") == 0) check_waits(1);
  else if (strcmp(mode, "peer-waits") == 0) check_waits(0);
  else if (strcmp(mode, "exit") == 0) check_exit();
  else if (strcmp(mode, "blocked") == 0) check_blocked();
  else if (strcmp(mode, "cap") == 0) check_cap();
  else check_steady();
  printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
