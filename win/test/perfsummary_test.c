#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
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
  void (*read)(double);
  void (*jit)(double);
  void (*handoff)(double);
  void (*call)(unsigned long (*)(unsigned long), double);
  void (*pingpong)(double);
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
  fake->read = (void (*)(double))dlsym(library, "roblox_read");
  fake->jit = (void (*)(double))dlsym(library, "roblox_jit");
  fake->handoff = (void (*)(double))dlsym(library, "roblox_handoff");
  fake->call = (void (*)(unsigned long (*)(unsigned long), double))dlsym(library, "roblox_call");
  fake->pingpong = (void (*)(double))dlsym(library, "roblox_pingpong");
  return fake->spin && fake->copy && fake->sleep && fake->pace && fake->wait && fake->poll && fake->join && fake->read &&
         fake->jit && fake->handoff && fake->call && fake->pingpong;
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
  __w32_perf_pump(7 * 1000000, 1, 1, 5);
  __w32_perf_pump(7 * 1000000 - 1, 1, 1, 2);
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
  expect(number_after(memory, "yield loops in sleeps ") > 0, "short sleeps show up as yield loop time");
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
  expect(in_line(input, "longest 7.0 ms (stuck in input delivery), "), "the longest turn names where it was stuck");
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
  const int coarse = in_line(system, "Windows 5.");
  expect((coarse ? each >= 0 : each > 0) && each < 2000, "a sample takes microseconds");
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

static double g_exit_busy;

static double thread_cpu_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
  return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static void* present_then_exit(void* unused) {
  (void)unused;
  const double start = now_ms(), cpu = thread_cpu_ms();
  while (now_ms() - start < 2000) {
    __w32_present_begin();
    sleep_ms(2);
    __w32_frame_beat();
    spin(10);
  }
  g_exit_busy = 100 * (thread_cpu_ms() - cpu) / (now_ms() - start);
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
  const double busy = number_after(render, " busy ");
  expect(busy > g_exit_busy - 15 && busy < g_exit_busy + 15, "the busy share covers the render thread's life, not after");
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
    const double cpu = number_after(render, " waiting for a cpu ");
    expect(number_after(render, " ours ") + (cpu > 0 ? cpu : 0) > 90, "the same waits in another library are ours");
  }
}

typedef void* Handle;
static Handle (__attribute__((ms_abi)) * g_current_thread)(void);
static uintptr_t (__attribute__((ms_abi)) * g_pin)(Handle, uintptr_t);
static int (__attribute__((ms_abi)) * g_priority)(Handle, int);
static int (__attribute__((ms_abi)) * g_thread_info)(Handle, unsigned, void*, unsigned, unsigned*);
static int (__attribute__((ms_abi)) * g_process_mask)(Handle, uintptr_t*, uintptr_t*);
static volatile int g_stop;

static int windows_api(void) {
  void* kernel32 = __w32_pe_open("kernel32.dll");
  void* ntdll = __w32_pe_open("ntdll.dll");
  g_current_thread = (Handle (__attribute__((ms_abi)) *)(void))__w32_pe_symbol(kernel32, "GetCurrentThread");
  g_pin = (uintptr_t (__attribute__((ms_abi)) *)(Handle, uintptr_t))__w32_pe_symbol(kernel32, "SetThreadAffinityMask");
  g_priority = (int (__attribute__((ms_abi)) *)(Handle, int))__w32_pe_symbol(kernel32, "SetThreadPriority");
  g_thread_info = (int (__attribute__((ms_abi)) *)(Handle, unsigned, void*, unsigned, unsigned*))__w32_pe_symbol(
      ntdll, "NtQueryInformationThread");
  g_process_mask =
      (int (__attribute__((ms_abi)) *)(Handle, uintptr_t*, uintptr_t*))__w32_pe_symbol(kernel32, "GetProcessAffinityMask");
  return g_current_thread && g_pin && g_priority && g_thread_info && g_process_mask;
}

static uintptr_t one_cpu(void) {
  uintptr_t process = 0, system = 0;
  g_process_mask((Handle)(intptr_t)-1, &process, &system);
  return process & (0 - process);
}

static int usable_cpus(void) {
  cpu_set_t set;
  return sched_getaffinity(0, sizeof set, &set) == 0 ? CPU_COUNT(&set) : 0;
}

static double g_spun, g_slept;

static void run_tick(void) {
  double spun = 0, slept = 0;
  const double start = now_ms();
  while (now_ms() - start < 20000) {
    __w32_present_begin();
    __w32_frame_beat();
    const double a = now_ms();
    g_roblox.spin(0.3);
    const double b = now_ms();
    g_roblox.sleep(1);
    spun += b - a;
    slept += now_ms() - b;
  }
  g_spun = 100 * spun / (now_ms() - start);
  g_slept = 100 * slept / (now_ms() - start);
}

static void check_tick(void) {
  const char* render = line_with("[perf] render thread ");
  const double roblox = number_after(render, " roblox "), waiting = number_after(render, " waiting on roblox ");
  printf("roblox %.0f%% waiting %.0f%%, measured %.0f%% and %.0f%%\n", roblox, waiting, g_spun, g_slept);
  if (usable_cpus() < 3) {
    printf("checks skipped on %d cpus: below 3 cpus the sampler does not move its samples off the timer tick\n",
           usable_cpus());
    return;
  }
  expect(roblox > g_spun - 12 && roblox < g_spun + 12, "roblox's share fits the time in its code");
  expect(waiting > g_slept - 12 && waiting < g_slept + 12, "waiting on roblox fits the time in its 1 ms sleeps");
  expect(number_after(render, " waiting for a cpu ") < 5, "an idle pc gives the render thread a cpu at once");
}

static void run_short_hitches(void) {
  const double start = now_ms();
  double next = start + 500;
  while (now_ms() - start < 6000) {
    __w32_present_begin();
    sleep_ms(1);
    __w32_frame_beat();
    g_roblox.spin(5);
    if (now_ms() >= next) {
      spin(30);
      next += 500;
    }
  }
}

static void check_short_hitches(void) {
  const char* line = line_with("[perf] longest frames:");
  int named = 0;
  for (const char* at = line ? strstr(line, " ms ours ") : NULL; at && at < strchr(line, '\n'); at = strstr(at + 1, " ms ours ")) {
    named++;
  }
  expect(longest_has(32, 45, ""), "the 36 ms frames are among the longest");
  expect(named >= 3, "the 36 ms frames name the test's own loop as their cause");
  const char* end = line ? strchr(line, '\n') : NULL;
  for (const char* at = line ? strchr(line, '%') : NULL; at && (!end || at < end); at = strchr(at + 1, '%')) {
    const char* digits = at;
    while (digits > line && digits[-1] >= '0' && digits[-1] <= '9') digits--;
    expect(digits < at && atoi(digits) >= 10 && atoi(digits) <= 100, "a named cause takes 10 to 100% of its frame");
  }
}

static void* hog(void* unused) {
  (void)unused;
  g_pin(g_current_thread(), one_cpu());
  g_priority(g_current_thread(), 2);
  while (!g_stop) {
    spin(6);
    sleep_ms(6);
  }
  return NULL;
}

static void* peer_hog(void* unused) {
  (void)unused;
  g_pin(g_current_thread(), one_cpu());
  g_priority(g_current_thread(), 1);
  while (!g_stop) g_sink++;
  return NULL;
}

static void run_shared_cpu(void) {
  expect(windows_api(), "the windows functions for pinning threads");
  if (g_failed) return;
  g_pin(g_current_thread(), one_cpu());
  g_priority(g_current_thread(), 1);
  pthread_t thread;
  pthread_create(&thread, NULL, peer_hog, NULL);
  double spun = 0, slept = 0;
  const double start = now_ms();
  while (now_ms() - start < 8000) {
    __w32_present_begin();
    __w32_frame_beat();
    const double a = now_ms();
    g_roblox.spin(8);
    const double b = now_ms();
    g_roblox.sleep(4);
    spun += b - a;
    slept += now_ms() - b;
  }
  g_spun = 100 * spun / (now_ms() - start);
  g_slept = 100 * slept / (now_ms() - start);
  g_stop = 1;
  pthread_join(thread, NULL);
}

static void check_shared_cpu(void) {
  const char* render = line_with("[perf] render thread ");
  const double roblox = number_after(render, " roblox "), waiting = number_after(render, " waiting on roblox ");
  const double cpu = number_after(render, " waiting for a cpu ") > 0 ? number_after(render, " waiting for a cpu ") : 0;
  printf("roblox %.0f%% waiting %.0f%% cpu %.0f%%, measured %.0f%% in roblox's loop and %.0f%% in its sleep\n", roblox,
         waiting, cpu, g_spun, g_slept);
  expect(roblox < g_spun + 12, "a cpu shared with an equal thread does not inflate roblox's share");
  expect(waiting + cpu > g_slept - 15, "nor hide the time inside roblox's sleeps");
}

static void run_contended(void) {
  expect(windows_api(), "the windows functions for pinning threads");
  if (g_failed) return;
  g_pin(g_current_thread(), one_cpu());
  pthread_t thread;
  pthread_create(&thread, NULL, hog, NULL);
  const double start = now_ms();
  while (now_ms() - start < 6000) {
    __w32_present_begin();
    __w32_frame_beat();
    spin(10);
  }
  g_stop = 1;
  pthread_join(thread, NULL);
}

static void check_contended(void) {
  unsigned char info[0x50];
  const char* render = line_with("[perf] render thread ");
  if (g_thread_info(g_current_thread(), 40, info, sizeof info, NULL) < 0) {
    printf("this windows cannot say whether a thread waits for a cpu, check skipped\n");
    return;
  }
  const double waited = number_after(render, " waiting for a cpu ");
  expect(waited > 20 && waited < 75, "a render thread that shares its cpu with a busier thread waits for it");
  expect(in_line(line_with("[perf] verdict: "), "the render thread waited for a cpu"), "the verdict says so");
}

static void run_reads(void) {
  const double start = now_ms();
  while (now_ms() - start < 6000) {
    __w32_present_begin();
    __w32_frame_beat();
    g_roblox.spin(4);
    g_roblox.read(12);
  }
}

static void check_reads(void) {
  const char* render = line_with("[perf] render thread ");
  expect(number_after(render, " i/o for roblox ") > 40, "a pipe read inside libroblox is i/o for roblox");
  expect(number_after(render, " ours ") < 15, "the time blocked in the read is not blox7's own code");
  expect(in_line(line_with("[perf] verdict: "), "file and network i/o Roblox asked for takes"), "the verdict names it");
}

static void hand_refresh(uint64_t window_ns, uint64_t primary_ns) {
  void (*refresh)(uint64_t, uint64_t) = (void (*)(uint64_t, uint64_t))dlsym(RTLD_DEFAULT, "__w32_perf_refresh");
  if (refresh) refresh(window_ns, primary_ns);
}

static void run_gpu_bound(uint64_t window_ns, uint64_t primary_ns) {
  setenv("BLOX7_VSYNC", "off", 1);
  hand_refresh(window_ns, primary_ns);
  const double start = now_ms();
  while (now_ms() - start < 6000) {
    __w32_present_begin();
    sleep_ms(20);
    __w32_frame_beat();
    g_roblox.spin(1);
  }
}

static void check_gpu_bound(int one_rate) {
  const char* verdict = line_with("[perf] verdict: ");
  if (one_rate) {
    expect(in_line(verdict, "fps by the gpu, presents wait for it"), "steady 20 ms presents at 60 Hz are the gpu");
  } else {
    expect(in_line(verdict, "fps by the gpu or the display"),
           "20 ms presents on a 75 Hz window with a 60 Hz main display may be either");
  }
  expect(!in_line(verdict, "vsync or the display"), "and not vsync or the display");
}

static void run_vsync(uint64_t window_ns, uint64_t primary_ns, long period_ns) {
  hand_refresh(window_ns, primary_ns);
  struct timespec at;
  clock_gettime(CLOCK_MONOTONIC, &at);
  const double start = now_ms();
  while (now_ms() - start < 6000) {
    __w32_present_begin();
    at.tv_nsec += period_ns;
    if (at.tv_nsec >= 1000000000) {
      at.tv_nsec -= 1000000000;
      at.tv_sec++;
    }
    clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &at, NULL);
    __w32_frame_beat();
    g_roblox.spin(2);
  }
}

static void check_vsync(int primary) {
  if (primary) {
    const char* verdict = line_with("[perf] verdict: ");
    const double fps = number_after(verdict, "held at about ");
    expect(fps > 56 && fps < 63 && in_line(verdict, " fps by vsync or the display"),
           "presents held to the 60 Hz main display under a 75 Hz window are vsync or the display");
  } else {
    expect(in_line(line_with("[perf] verdict: "), "held at about 50 fps by vsync or the display"),
           "presents held to a 50 Hz refresh are vsync or the display");
  }
}

static void run_display_cap(void) {
  setenv("BLOX7_FRAME_RATE_LIMIT", "display", 1);
  hand_refresh(13333333, 16666667);
  const double start = now_ms();
  while (now_ms() - start < 6000) {
    __w32_present_begin();
    sleep_ms(1);
    __w32_frame_beat();
    g_roblox.spin(3);
    g_roblox.pace(75);
  }
}

static void check_display_cap(void) {
  expect(in_line(line_with("[perf] system: "), "frame cap 75,"), "the display limit is the window's 75 Hz");
  expect(in_line(line_with("[perf] verdict: "), "held at the 75 fps limit"), "the verdict names the 75 fps limit");
}

static void run_foreign(void) {
  static const unsigned char loop[] = {0x48, 0x89, 0xf8, 0x48, 0x31, 0xc9, 0x48, 0xff, 0xc1, 0x48, 0x01,
                                       0xc8, 0x48, 0x81, 0xf9, 0x00, 0x00, 0x01, 0x00, 0x75, 0xf1, 0xc3};
  void* kernel32 = __w32_pe_open("kernel32.dll");
  void* (__attribute__((ms_abi)) * allocate)(void*, size_t, uint32_t, uint32_t) =
      (void* (__attribute__((ms_abi)) *)(void*, size_t, uint32_t, uint32_t))__w32_pe_symbol(kernel32, "VirtualAlloc");
  unsigned char* page = allocate ? allocate(NULL, 4096, 0x3000, 0x40) : NULL;
  expect(page != NULL, "an executable page from VirtualAlloc, like an overlay's");
  if (!page) return;
  memcpy(page, loop, sizeof loop);
  unsigned long (*code)(unsigned long) = (unsigned long (*)(unsigned long))page;
  const double start = now_ms();
  while (now_ms() - start < 6000) {
    __w32_present_begin();
    __w32_frame_beat();
    const double end = now_ms() + 8;
    while (now_ms() < end) g_sink += code(g_sink);
    g_roblox.jit(4);
    g_roblox.call(code, 4);
  }
}

static void check_foreign(void) {
  const char* render = line_with("[perf] render thread ");
  const double other = number_after(render, " other "), roblox = number_after(render, " roblox ");
  expect(other > 35 && other < 65, "executable memory that the test's own code calls is other");
  expect(roblox > 35 && roblox < 65, "roblox's jit and the foreign code that libroblox calls count for the caller, roblox");
}

static void run_peer_work(void) {
  g_roblox.handoff(12);
  const double start = now_ms();
  while (now_ms() - start < 6000) {
    __w32_present_begin();
    __w32_frame_beat();
    g_roblox.spin(1);
    g_roblox.handoff(12);
  }
}

static void check_peer_work(void) {
  const char* render = line_with("[perf] render thread ");
  const char* cpu = line_with("[perf] cpu ");
  const char* work = cpu ? strstr(cpu, "work on other threads:") : NULL;
  expect(number_after(render, " waiting on roblox ") > 60, "the render thread waits on a roblox worker");
  expect(work && number_after(work, " ours ") > 50, "maps reads on that worker are blox7's own code");
  const char* verdict = line_with("[perf] verdict: ");
  expect(in_line(verdict, "of the work on the other threads"), "the verdict says so too");
  expect(!in_line(verdict, "Roblox's own frame cap or scheduling"), "waits on a worker that runs blox7 code are not roblox's");
  expect(in_line(verdict, "by Roblox's frame cap or by waits on other threads"), "the verdict names the waits on that worker");
}

static int (__attribute__((ms_abi)) * g_get_message)(void*, void*, unsigned, unsigned);
static int (__attribute__((ms_abi)) * g_read_file)(Handle, void*, uint32_t, uint32_t*, void*);

static unsigned long __attribute__((ms_abi)) idle_in_get_message(void* unused) {
  (void)unused;
  unsigned char message[48];
  g_get_message(message, NULL, 0, 0);
  return 0;
}

static unsigned long __attribute__((ms_abi)) idle_in_read(void* pipe) {
  char byte;
  uint32_t got = 0;
  g_read_file(pipe, &byte, 1, &got, NULL);
  return 0;
}

static double g_roblox_ms, g_blox7_ms;

static void* roblox_busy(void* unused) {
  (void)unused;
  while (!g_stop) g_roblox.spin(5);
  return NULL;
}

static void* roblox_part_time(void* unused) {
  (void)unused;
  while (!g_stop) {
    g_roblox.spin(2);
    g_roblox.sleep(6);
  }
  g_roblox_ms = thread_cpu_ms();
  return NULL;
}

static void* blox7_kernel_work(void* unused) {
  (void)unused;
  while (!g_stop) {
    void* p = mmap(NULL, 1 << 16, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p != MAP_FAILED) munmap(p, 1 << 16);
  }
  g_blox7_ms = thread_cpu_ms();
  return NULL;
}

static void run_other_threads(int idle) {
  void* kernel32 = __w32_pe_open("kernel32.dll");
  void* user32 = __w32_pe_open("user32.dll");
  Handle (__attribute__((ms_abi)) * create)(void*, size_t, void*, void*, uint32_t, uint32_t*) =
      (Handle (__attribute__((ms_abi)) *)(void*, size_t, void*, void*, uint32_t, uint32_t*))__w32_pe_symbol(
          kernel32, "CreateThread");
  int (__attribute__((ms_abi)) * create_pipe)(Handle*, Handle*, void*, uint32_t) =
      (int (__attribute__((ms_abi)) *)(Handle*, Handle*, void*, uint32_t))__w32_pe_symbol(kernel32, "CreatePipe");
  g_get_message = (int (__attribute__((ms_abi)) *)(void*, void*, unsigned, unsigned))__w32_pe_symbol(user32, "GetMessageW");
  g_read_file =
      (int (__attribute__((ms_abi)) *)(Handle, void*, uint32_t, uint32_t*, void*))__w32_pe_symbol(kernel32, "ReadFile");
  Handle pipe[2] = {NULL, NULL};
  expect(create && create_pipe && g_get_message && g_read_file && create_pipe(&pipe[0], &pipe[1], NULL, 0),
         "the windows functions for threads that wait in the kernel");
  if (g_failed) return;
  pthread_t roblox, blox7;
  pthread_create(&roblox, NULL, idle ? roblox_busy : roblox_part_time, NULL);
  if (idle) {
    create(NULL, 0, (void*)idle_in_get_message, NULL, 0, NULL);
    create(NULL, 0, (void*)idle_in_read, pipe[0], 0, NULL);
  } else {
    pthread_create(&blox7, NULL, blox7_kernel_work, NULL);
  }
  const double start = now_ms();
  while (now_ms() - start < (idle ? 10000 : 16000)) {
    __w32_present_begin();
    sleep_ms(2);
    __w32_frame_beat();
    g_roblox.spin(4);
    sleep_ms(4);
  }
  g_stop = 1;
  pthread_join(roblox, NULL);
  if (!idle) pthread_join(blox7, NULL);
}

static void check_other_threads(int idle) {
  const char* cpu = line_with("[perf] cpu ");
  const char* work = cpu ? strstr(cpu, "work on other threads:") : NULL;
  const double ours = work ? number_after(work, " ours ") : -2;
  if (idle) {
    expect(work && number_after(work, " roblox ") > 80, "the busy roblox worker is the work on the other threads");
    expect(work && ours < 10, "threads blocked in GetMessage and ReadFile are not blox7's work");
    const double said = number_before(line_with("[perf] verdict: "), "% of the work on the other threads");
    expect(said >= 0 && said < 10, "and the verdict does not count them");
  } else {
    const double both = g_roblox_ms + g_blox7_ms, measured = both > 0 ? 100 * g_blox7_ms / both : -100;
    printf("ours %.0f%% of the work on other threads, measured %.0f%%\n", ours, measured);
    expect(ours > measured - 25 && ours < measured + 25, "blox7's mmap work in the kernel counts for the time it takes");
  }
}

static uintptr_t g_cpu_a, g_cpu_b;

static void* roblox_on_a(void* unused) {
  (void)unused;
  g_pin(g_current_thread(), g_cpu_a);
  while (!g_stop) g_roblox.spin(5);
  return NULL;
}

static void* ours_on_b(void* unused) {
  (void)unused;
  g_pin(g_current_thread(), g_cpu_b);
  while (!g_stop) spin(5);
  return NULL;
}

static void run_preempted(void) {
  int (__attribute__((ms_abi)) * hold)(void*, uintptr_t) =
      (int (__attribute__((ms_abi)) *)(void*, uintptr_t))__w32_pe_symbol(__w32_pe_open("kernel32.dll"),
                                                                       "SetProcessAffinityMask");
  expect(windows_api() && hold, "the windows functions for pinning threads");
  if (g_failed) return;
  uintptr_t process = 0, system = 0;
  g_process_mask((Handle)(intptr_t)-1, &process, &system);
  g_cpu_a = process & (0 - process);
  g_cpu_b = process & ~g_cpu_a ? (process & ~g_cpu_a) & (0 - (process & ~g_cpu_a)) : g_cpu_a;
  expect(hold((Handle)(intptr_t)-1, g_cpu_a | g_cpu_b), "the process is held to two cpus");
  pthread_t roblox, ours;
  pthread_create(&roblox, NULL, roblox_on_a, NULL);
  pthread_create(&ours, NULL, ours_on_b, NULL);
  const double start = now_ms();
  while (now_ms() - start < 12000) {
    __w32_present_begin();
    __w32_frame_beat();
    g_roblox.spin(1);
    sleep_ms(5);
  }
  g_stop = 1;
  pthread_join(roblox, NULL);
  pthread_join(ours, NULL);
}

static void check_preempted(void) {
  const char* cpu = line_with("[perf] cpu ");
  const char* work = cpu ? strstr(cpu, "work on other threads:") : NULL;
  const double roblox = work ? number_after(work, " roblox ") : -1, ours = work ? number_after(work, " ours ") : -1;
  printf("work on other threads: roblox %.0f%% ours %.0f%%, one busy worker on each cpu\n", roblox, ours);
  expect(roblox > 25 && roblox < 75 && ours > 25 && ours < 75, "the worker that the sampler preempts still counts");
}

static void run_wakes(void) {
  int (__attribute__((ms_abi)) * hold)(void*, uintptr_t) =
      (int (__attribute__((ms_abi)) *)(void*, uintptr_t))__w32_pe_symbol(__w32_pe_open("kernel32.dll"),
                                                                       "SetProcessAffinityMask");
  expect(windows_api() && hold, "the windows functions for pinning the process");
  if (g_failed) return;
  uintptr_t process = 0, system = 0;
  g_process_mask((Handle)(intptr_t)-1, &process, &system);
  expect(hold((Handle)(intptr_t)-1, process & (0 - process)), "the process is held to one cpu");
  g_roblox.pingpong(0.02);
  const double start = now_ms();
  while (now_ms() - start < 10000) {
    __w32_present_begin();
    __w32_frame_beat();
    g_roblox.spin(1);
    sleep_ms(5);
  }
}

static void check_wakes(void) {
  const char* session = line_with("[perf] session ");
  const char* cpu = session ? strstr(session, "[perf] cpu ") : NULL;
  const char* work = cpu ? strstr(cpu, "work on other threads:") : NULL;
  const double roblox = work ? number_after(work, " roblox ") : -1, ours = work ? number_after(work, " ours ") : -1;
  printf("work on other threads: roblox %.0f%% ours %.0f%%, two roblox threads waking each other on one cpu\n", roblox,
         ours);
  expect(roblox >= 60 && ours <= 25, "a thread a wake took off the cpu counts for the code that asked for the wake");
}

static void run_told(void) {
  void* kernel32 = __w32_pe_open("kernel32.dll");
  int (__attribute__((ms_abi)) * pin)(void*, uintptr_t) =
      (int (__attribute__((ms_abi)) *)(void*, uintptr_t))__w32_pe_symbol(kernel32, "SetProcessAffinityMask");
  expect(pin && pin((void*)(intptr_t)-1, 1), "the process is held to one cpu");
  const double start = now_ms();
  while (now_ms() - start < 4000) {
    char text[2048];
    const int fd = open("/proc/meminfo", O_RDONLY);
    if (fd >= 0) {
      if (read(fd, text, sizeof text) < 0) text[0] = 0;
      close(fd);
    }
    __w32_present_begin();
    __w32_frame_beat();
    g_roblox.spin(10);
  }
}

static void check_told(void) {
  const char* memory = line_with("[perf] memory ");
  const double told = number_after(memory, "roblox was told "), free_mb = number_after(memory, "memory free ");
  expect(told > 0 && told <= free_mb + 64, "the memory line has the free memory roblox was told");
  expect(in_line(line_with("[perf] system: "), " threads, 1 usable,"), "the facts line says one cpu is usable");
  expect(in_line(line_with("[perf] cpu "), " of 1, "), "the cpu line counts the one usable cpu");
}

static void run_logs(void) {
  const double start = now_ms();
  frames_for(500);
  for (int i = 0; i < 400; i++) {
    __w32_present_begin();
    __w32_frame_beat();
    fprintf(stderr, "a roblox print %d\n", i);
    sleep_ms(10);
  }
  while (now_ms() - start < 6000) frame(2, 3);
}

static void check_logs(void) {
  expect(number_after(line_with("[perf] memory "), "log writes ") >= 400, "every line written to stderr is counted");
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

static void in_game(int on) {
  void (*tell)(int) = (void (*)(int))dlsym(RTLD_DEFAULT, "__w32_perf_in_game");
  expect(tell != NULL, "libc has __w32_perf_in_game");
  if (tell) tell(on);
}

static void idle_frame(double ms) {
  __w32_present_begin();
  __w32_frame_beat();
  g_roblox.sleep(ms);
}

static void run_home(void) {
  frames_for(2000);
  for (int i = 0; i < 5; i++) idle_frame(1000);
  idle_frame(400);
  frames_for(1000);
  in_game(1);
  frames_for(1000);
  idle_frame(1000);
  frames_for(1000);
  in_game(0);
}

static void check_home(void) {
  const char* session = line_with("[perf] session ");
  expect(in_line(session, "home screen idle 0:05"), "the idle seconds on the home screen are named");
  expect(number_before(session, " hitches") >= 1 && number_before(session, " hitches") <= 3,
         "only the second-long frame inside a game is a hitch");
  expect(number_after(session, " max ") > 990 && number_after(session, " max ") < 1200,
         "the longest frame is the one inside the game");
  expect(longest_has(990, 1200, "waiting on roblox"), "the longest frame inside the game names roblox");
  const char* longest = line_with("[perf] longest frames:");
  const char* end = longest ? strchr(longest, '\n') : NULL;
  int long_ones = 0;
  for (const char* at = longest ? strstr(longest, " ms") : NULL; at && at < end; at = strstr(at + 1, " ms")) {
    const char* number = at;
    while (number[-1] != ' ') number--;
    long_ones += atof(number) > 900;
  }
  expect(long_ones == 1, "the idle frames of the home screen are not among the longest");
  const char* render = line_with("[perf] render thread ");
  expect(number_after(render, " waiting on roblox ") < 45, "the idle seconds are not in the render thread's split");
}

static void run_games(void) {
  frames_for(2400);
  in_game(1);
  frames_for(11000);
  in_game(0);
  frames_for(11000);
  in_game(1);
  frames_for(2000);
}

static void check_games(void) {
  expect(line_with("[perf] 0:00-0:13 fps ") != NULL, "a game that ends gets its own report");
  expect(line_with("[perf] 0:13-0:24 fps ") != NULL, "so does the time until the next one begins");
  expect(count_of(" frame ms p50 ") == 3, "the few seconds after that are only in the session's report");
}

extern char** environ;

static void run_children(void) {
  char self[4096] = {0};
  const ssize_t length = readlink("/proc/self/exe", self, sizeof self - 1);
  char* const args[] = {self, "burn", NULL};
  pid_t child = 0;
  const int spawned = length > 0 ? posix_spawn(&child, self, NULL, NULL, args, environ) : -1;
  expect(spawned == 0, "a child process that burns cpu starts");
  frames_for(4500);
  int status = 0;
  if (spawned == 0) waitpid(child, &status, 0);
}

static void check_children(void) {
  const char* session = line_with("[perf] session ");
  const char* cpu = session ? strstr(session, "[perf] cpu ") : NULL;
  expect(number_after(cpu, "blox7's other processes ") >= 1, "the burning child is counted as blox7's other processes");
}

static void* burn_one(void* unused) {
  (void)unused;
  spin(4500);
  return NULL;
}

static void run_busy_children(void) {
  char self[4096] = {0};
  const ssize_t length = readlink("/proc/self/exe", self, sizeof self - 1);
  char* const args[] = {self, "burn-wide", NULL};
  pid_t child = 0;
  const int spawned = length > 0 ? posix_spawn(&child, self, NULL, NULL, args, environ) : -1;
  expect(spawned == 0, "a child process that burns four cpus starts");
  frames_for(4500);
  int status = 0;
  if (spawned == 0) waitpid(child, &status, 0);
}

static void check_busy_children(void) {
  const char* session = line_with("[perf] session ");
  const char* verdict = session ? strstr(session, "[perf] verdict: ") : NULL;
  const char* render = session ? strstr(session, "[perf] render thread ") : NULL;
  const double waited = number_after(render, " waiting for a cpu ");
  printf("the render thread waited for a cpu %.0f%% of the time\n", waited > 0 ? waited : 0);
  expect(verdict && strstr(verdict, "Blox7's other processes, such as a background update, used "),
         "the verdict names blox7's busy child even when the render thread did not wait for a cpu");
}

int main(int argc, char** argv) {
  const char* mode = argc > 1 ? argv[1] : "steady";
  if (strcmp(mode, "burn") == 0) {
    spin(3000);
    return 0;
  }
  if (strcmp(mode, "burn-wide") == 0) {
    pthread_t burners[3];
    for (int i = 0; i < 3; i++) pthread_create(&burners[i], NULL, burn_one, NULL);
    spin(4500);
    for (int i = 0; i < 3; i++) pthread_join(burners[i], NULL);
    return 0;
  }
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
  else if (strcmp(mode, "tick") == 0) run_tick();
  else if (strcmp(mode, "short-hitches") == 0) run_short_hitches();
  else if (strcmp(mode, "contended") == 0) run_contended();
  else if (strcmp(mode, "reads") == 0) run_reads();
  else if (strcmp(mode, "gpu-bound") == 0) run_gpu_bound(16666667, 16666667);
  else if (strcmp(mode, "secondary-gpu") == 0) run_gpu_bound(13333333, 16666667);
  else if (strcmp(mode, "vsync") == 0) run_vsync(20000000, 20000000, 20000000);
  else if (strcmp(mode, "secondary") == 0) run_vsync(13333333, 16666667, 16666667);
  else if (strcmp(mode, "display-cap") == 0) run_display_cap();
  else if (strcmp(mode, "foreign") == 0) run_foreign();
  else if (strcmp(mode, "peer-work") == 0) run_peer_work();
  else if (strcmp(mode, "idle-threads") == 0) run_other_threads(1);
  else if (strcmp(mode, "kernel-work") == 0) run_other_threads(0);
  else if (strcmp(mode, "preempted") == 0) run_preempted();
  else if (strcmp(mode, "told") == 0) run_told();
  else if (strcmp(mode, "logs") == 0) run_logs();
  else if (strcmp(mode, "shared-cpu") == 0) run_shared_cpu();
  else if (strcmp(mode, "children") == 0) run_children();
  else if (strcmp(mode, "busy-children") == 0) run_busy_children();
  else if (strcmp(mode, "wakes") == 0) run_wakes();
  else if (strcmp(mode, "home") == 0) run_home();
  else if (strcmp(mode, "games") == 0) run_games();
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
  else if (strcmp(mode, "tick") == 0) check_tick();
  else if (strcmp(mode, "short-hitches") == 0) check_short_hitches();
  else if (strcmp(mode, "contended") == 0) check_contended();
  else if (strcmp(mode, "reads") == 0) check_reads();
  else if (strcmp(mode, "gpu-bound") == 0) check_gpu_bound(1);
  else if (strcmp(mode, "secondary-gpu") == 0) check_gpu_bound(0);
  else if (strcmp(mode, "vsync") == 0) check_vsync(0);
  else if (strcmp(mode, "secondary") == 0) check_vsync(1);
  else if (strcmp(mode, "display-cap") == 0) check_display_cap();
  else if (strcmp(mode, "foreign") == 0) check_foreign();
  else if (strcmp(mode, "peer-work") == 0) check_peer_work();
  else if (strcmp(mode, "idle-threads") == 0) check_other_threads(1);
  else if (strcmp(mode, "kernel-work") == 0) check_other_threads(0);
  else if (strcmp(mode, "preempted") == 0) check_preempted();
  else if (strcmp(mode, "told") == 0) check_told();
  else if (strcmp(mode, "logs") == 0) check_logs();
  else if (strcmp(mode, "shared-cpu") == 0) check_shared_cpu();
  else if (strcmp(mode, "children") == 0) check_children();
  else if (strcmp(mode, "busy-children") == 0) check_busy_children();
  else if (strcmp(mode, "wakes") == 0) check_wakes();
  else if (strcmp(mode, "home") == 0) check_home();
  else if (strcmp(mode, "games") == 0) check_games();
  else check_steady();
  printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
