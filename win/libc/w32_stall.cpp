// stall dumps. keep the threshold in seconds, at 80 ms it froze the game for a minute

#include <cpuid.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "w32_exception.h"
#include "w32_kernel.h"

extern "C" void* __w32_attach_thread();

namespace {

int64_t g_frames_gap_ns;
struct FrameWindow {
  int64_t first_ns, start_ns, last_ns, longest_ns;
  uint64_t fs_emulated;
  uint32_t frames, over25, over50, over100;
};
FrameWindow g_frames;

void note_frame() {
  const int64_t now = w32_monotonic_ns();
  FrameWindow& f = g_frames;
  if (f.first_ns == 0) {
    f.first_ns = f.start_ns = f.last_ns = now;
    return;
  }
  const int64_t gap = now - f.last_ns;
  f.last_ns = now;
  f.frames++;
  if (gap > 25000000) f.over25++;
  if (gap > 50000000) f.over50++;
  if (gap > 100000000) f.over100++;
  if (gap > f.longest_ns) f.longest_ns = gap;
  if (gap > g_frames_gap_ns) {
    w32_debug("frames: t=%.3f gap %.1f ms", static_cast<double>(now - f.first_ns) / 1e9, static_cast<double>(gap) / 1e6);
  }
  if (now - f.start_ns >= 5000000000) {
    const double seconds = static_cast<double>(now - f.start_ns) / 1e9;
    w32_debug("frames: t=%.1f %u in %.1f s (%.1f per second), gaps over 25/50/100 ms: %u/%u/%u, longest %.1f ms",
              static_cast<double>(now - f.first_ns) / 1e9, f.frames, seconds, f.frames / seconds, f.over25, f.over50,
              f.over100, static_cast<double>(f.longest_ns) / 1e6);
    const uint64_t emulated = __atomic_load_n(&g_w32_fs_emulated, __ATOMIC_RELAXED);
    if (emulated != f.fs_emulated) {
      w32_debug("fs reads emulated: %llu since the last frames line",
                static_cast<unsigned long long>(emulated - f.fs_emulated));
      f.fs_emulated = emulated;
    }
    f.start_ns = now;
    f.frames = f.over25 = f.over50 = f.over100 = 0;
    f.longest_ns = 0;
  }
}

bool g_stall_on;
int64_t g_stall_ns;
DWORD g_beat_thread;
int64_t g_beat_ns;
uint64_t g_beat_count;

constexpr uint32_t kContextControl = 0x00100001;
constexpr int kMaxLooks = 3;

constexpr size_t kStackWords = 8192;
uintptr_t g_stack[kStackWords];

struct Range {
  uintptr_t start, end;
};
Range g_elf_code[256];
int g_elf_count;

void collect(void*, uintptr_t start, uintptr_t, uintptr_t end, uint64_t, const char*) {
  W32_MEMORY_BASIC_INFORMATION m;
  if (g_elf_count < 256 && w32.VirtualQuery(reinterpret_cast<void*>(start), &m, sizeof m) && (m.protect & 0xf0)) {
    g_elf_code[g_elf_count++] = Range{start, end};
  }
}

bool is_code(uintptr_t v) {
  if (v < 0x10000) return false;
  for (int i = 0; i < g_elf_count; i++) {
    if (v >= g_elf_code[i].start && v < g_elf_code[i].end) return true;
  }
  W32_MEMORY_BASIC_INFORMATION m;
  return w32.VirtualQuery(reinterpret_cast<void*>(v), &m, sizeof m) && m.type == 0x1000000 /* MEM_IMAGE */ &&
         (m.protect & 0xf0);
}

void name_of(uintptr_t addr, char* out, size_t cap) {
  Dl_info info{};
  if (dladdr(reinterpret_cast<void*>(addr), &info) && info.dli_fname) {
    const char* base = strrchr(info.dli_fname, '/');
    snprintf(out, cap, "%s+0x%lx", base ? base + 1 : info.dli_fname,
             static_cast<unsigned long>(addr - reinterpret_cast<uintptr_t>(info.dli_fbase)));
    return;
  }
  HANDLE module = nullptr;
  if (w32.GetModuleHandleExW(6 /* FROM_ADDRESS | UNCHANGED_REFCOUNT */, reinterpret_cast<void*>(addr), &module)) {
    WCHAR wide[260];
    char name[260] = "?";
    if (w32.GetModuleFileNameW(module, wide, 260)) w32_utf16_to_utf8(wide, name, sizeof name);
    const char* base = strrchr(name, '\\');
    snprintf(out, cap, "%s+0x%lx", base ? base + 1 : name, static_cast<unsigned long>(addr - reinterpret_cast<uintptr_t>(module)));
    return;
  }
  snprintf(out, cap, "%p", reinterpret_cast<void*>(addr));
}

void look(DWORD tid, int64_t stalled_ns, int round) {
  HANDLE h = w32.OpenThread(0x0002 | 0x0008 | 0x0040, 0, tid);
  if (!h) return;
  alignas(16) static uint8_t buffer[1536];
  memset(buffer, 0, sizeof buffer);
  auto* context = reinterpret_cast<WinContext*>(buffer);
  context->context_flags = kContextControl;
  size_t words = 0;
  uintptr_t rip = 0, rsp = 0;
  if (w32.SuspendThread(h) != static_cast<DWORD>(-1)) {
    if (w32.GetThreadContext(h, context)) {
      rip = context->rip;
      rsp = context->rsp;
      W32_MEMORY_BASIC_INFORMATION m;
      if (rsp && w32.VirtualQuery(reinterpret_cast<void*>(rsp), &m, sizeof m)) {
        const uintptr_t end = reinterpret_cast<uintptr_t>(m.base) + m.region_size;
        words = (end - rsp) / sizeof(uintptr_t);
        if (words > kStackWords) words = kStackWords;
        memcpy(g_stack, reinterpret_cast<const void*>(rsp), words * sizeof(uintptr_t));
      }
    }
    w32.ResumeThread(h);
  }
  w32.CloseHandle(h);
  if (!rip) return;
  static char line[2048], name[160];
  int used = snprintf(line, sizeof line, "stall: thread %lu without a frame for %.0f ms (look %d): at ",
                      static_cast<unsigned long>(tid), static_cast<double>(stalled_ns) / 1e6, round);
  name_of(rip, name, sizeof name);
  used += snprintf(line + used, sizeof line - static_cast<size_t>(used), "%s; stack", name);
  int found = 0;
  for (size_t i = 0; i < words && found < 40 && used < static_cast<int>(sizeof line) - 80; i++) {
    if (!is_code(g_stack[i])) continue;
    name_of(g_stack[i], name, sizeof name);
    used += snprintf(line + used, sizeof line - static_cast<size_t>(used), " %s", name);
    found++;
  }
  w32_debug("%s", line);
}

DWORD WINAPI watchdog(void*) {
  w32.Sleep(2000);
  __w32_attach_thread();
  w32.timeBeginPeriod(1);
  w32_loader_segments(collect, nullptr);
  uint64_t generation = w32_loader_generation();
  uint64_t stalled_beat = ~0ull;
  int round = 0;
  for (;;) {
    w32.Sleep(5);
    const uint64_t beats = __atomic_load_n(&g_beat_count, __ATOMIC_ACQUIRE);
    if (beats == 0) continue;
    const int64_t since = w32_monotonic_ns() - __atomic_load_n(&g_beat_ns, __ATOMIC_RELAXED);
    if (beats != stalled_beat) round = 0;
    if (round >= kMaxLooks || since < g_stall_ns * (round + 1)) continue;
    if (w32_loader_generation() != generation) {
      g_elf_count = 0;
      w32_loader_segments(collect, nullptr);
      generation = w32_loader_generation();
    }
    stalled_beat = beats;
    round++;
    look(__atomic_load_n(&g_beat_thread, __ATOMIC_RELAXED), since, round);
  }
}

}  // namespace

DWORD g_present_thread;

DWORD w32_present_thread() { return __atomic_load_n(&g_present_thread, __ATOMIC_RELAXED); }

namespace {

constexpr int kAboveNormal = 1;
constexpr int kPriorityError = 0x7fffffff;
constexpr int kThreadPowerThrottling = 3;
constexpr int kProcessPowerThrottling = 4;
constexpr DWORD kExecutionSpeed = 0x1, kIgnoreTimerResolution = 0x4;
constexpr DWORD kDuplicateSameAccess = 2;

constexpr int kHoldWindow = 1;
constexpr int kHoldVsync = 2;
constexpr int kHoldOldDesktop = 4;
constexpr int kMinimized = 1;
constexpr int kGameLoaded = 2;
constexpr int kMaxCores = 64;
constexpr DWORD kMaxCpuSetIds = 256;

struct PowerThrottling {
  DWORD version, control, state;
};
struct Presenter {
  DWORD tid;
  HANDLE thread;
  int priority;
  bool raised, high_qos;
};
struct CpuSet {
  DWORD size, type, id;
  uint16_t group;
  uint8_t index, core, cache, node, efficiency, flags;
  DWORD scheduling;
  uint64_t tag;
};
static_assert(sizeof(CpuSet) == 32);
struct ProcessorNumber {
  uint16_t group;
  uint8_t number, reserved;
};

using SetThreadInformationFn = BOOL(WINAPI*)(HANDLE, int, void*, DWORD);
using SetProcessInformationFn = BOOL(WINAPI*)(HANDLE, int, void*, DWORD);
using AffinityFn = BOOL(WINAPI*)(HANDLE, uintptr_t*, uintptr_t*);
using CoresFn = BOOL(WINAPI*)(void*, DWORD*);
using CpuSetsFn = BOOL(WINAPI*)(void*, DWORD, DWORD*, HANDLE, DWORD);
using DefaultCpuSetsFn = BOOL(WINAPI*)(HANDLE, DWORD*, DWORD, DWORD*);
using ProcessorNumberFn = void(WINAPI*)(ProcessorNumber*);

bool g_present_priority;
bool g_input_raised;
int g_logical_count;
int g_present_hold;
DWORD g_raised_tid;
SetThreadInformationFn g_set_thread_information;
AffinityFn g_process_affinity;
DefaultCpuSetsFn g_default_cpu_sets;
ProcessorNumberFn g_processor_number;
uintptr_t g_core_masks[kMaxCores];
int g_core_count;
uint8_t* g_cpu_sets;
DWORD g_cpu_sets_bytes;
W32_SRWLOCK g_presenter_lock;
Presenter g_presenter;
W32_SRWLOCK g_throttle_lock;
int g_throttle_facts;
int g_throttle_released;

void read_cores(CoresFn cores) {
  DWORD bytes = 0;
  cores(nullptr, &bytes);
  auto* list = bytes ? static_cast<W32_LOGICAL_PROCESSOR_INFORMATION*>(malloc(bytes)) : nullptr;
  if (!list) return;
  if (cores(list, &bytes)) {
    for (DWORD i = 0; i < bytes / sizeof(W32_LOGICAL_PROCESSOR_INFORMATION) && g_core_count < kMaxCores; i++) {
      if (list[i].relationship == W32_RELATION_PROCESSOR_CORE && list[i].mask) {
        g_core_masks[g_core_count++] = list[i].mask;
      }
    }
  }
  free(list);
}

void read_cpu_sets(CpuSetsFn cpu_sets) {
  DWORD bytes = 0;
  cpu_sets(nullptr, 0, &bytes, nullptr, 0);
  auto* list = bytes ? static_cast<uint8_t*>(malloc(bytes)) : nullptr;
  if (!list) return;
  if (!cpu_sets(list, bytes, &bytes, nullptr, 0)) {
    free(list);
    return;
  }
  g_cpu_sets = list;
  g_cpu_sets_bytes = bytes;
}

uintptr_t cpu_set_mask() {
  constexpr uintptr_t kAll = ~uintptr_t{0};
  if (!g_default_cpu_sets || !g_cpu_sets) return kAll;
  DWORD ids[kMaxCpuSetIds];
  DWORD count = 0;
  if (!g_default_cpu_sets(w32.GetCurrentProcess(), ids, kMaxCpuSetIds, &count) || count == 0 || count > kMaxCpuSetIds) {
    return kAll;
  }
  ProcessorNumber here{};
  if (g_processor_number) g_processor_number(&here);
  uintptr_t mask = 0;
  for (DWORD at = 0; at + sizeof(CpuSet) <= g_cpu_sets_bytes;) {
    const auto* set = reinterpret_cast<const CpuSet*>(g_cpu_sets + at);
    if (set->size < sizeof(CpuSet)) break;
    if (set->type == 0 && set->group == here.group && set->index < 64) {
      for (DWORD i = 0; i < count; i++) {
        if (ids[i] == set->id) {
          mask |= uintptr_t{1} << set->index;
          break;
        }
      }
    }
    at += set->size;
  }
  return mask ? mask : kAll;
}

uintptr_t usable_mask() {
  uintptr_t process_mask = 0, system_mask = 0;
  uintptr_t usable = ~uintptr_t{0};
  if (g_process_affinity && g_process_affinity(w32.GetCurrentProcess(), &process_mask, &system_mask) && process_mask) {
    usable = process_mask;
  }
  const uintptr_t both = usable & cpu_set_mask();
  return both ? both : usable;
}

int usable_cores() {
  constexpr uintptr_t kAll = ~uintptr_t{0};
  uintptr_t usable = usable_mask();
  int cores = 0;
  if (g_core_count) {
    for (int i = 0; i < g_core_count; i++) {
      if (g_core_masks[i] & usable) cores++;
    }
  } else if (usable == kAll) {
    cores = g_logical_count;
  } else {
    for (; usable; usable &= usable - 1) cores++;
  }
  return cores;
}

bool amd_module_cores() {
  unsigned a, b, c, d;
  __cpuid(0, a, b, c, d);
  char vendor[12];
  memcpy(vendor, &b, 4);
  memcpy(vendor + 4, &d, 4);
  memcpy(vendor + 8, &c, 4);
  if (memcmp(vendor, "AuthenticAMD", sizeof vendor) != 0) return false;
  __cpuid(1, a, b, c, d);
  const unsigned base = (a >> 8) & 0xf;
  return base + (base == 0xf ? (a >> 20) & 0xff : 0) == 0x15;
}

void read_affinity() {
  void* kernel32 = w32_boot->GetModuleHandleW(reinterpret_cast<const uint16_t*>(u"kernel32.dll"));
  g_process_affinity = reinterpret_cast<AffinityFn>(w32_boot->GetProcAddress(kernel32, "GetProcessAffinityMask"));
  g_default_cpu_sets =
      reinterpret_cast<DefaultCpuSetsFn>(w32_boot->GetProcAddress(kernel32, "GetProcessDefaultCpuSets"));
  g_processor_number =
      reinterpret_cast<ProcessorNumberFn>(w32_boot->GetProcAddress(kernel32, "GetCurrentProcessorNumberEx"));
  const auto cpu_sets = reinterpret_cast<CpuSetsFn>(w32_boot->GetProcAddress(kernel32, "GetSystemCpuSetInformation"));
  if (cpu_sets && g_default_cpu_sets) read_cpu_sets(cpu_sets);
}

void start_present_priority() {
  void* kernel32 = w32_boot->GetModuleHandleW(reinterpret_cast<const uint16_t*>(u"kernel32.dll"));
  g_set_thread_information =
      reinterpret_cast<SetThreadInformationFn>(w32_boot->GetProcAddress(kernel32, "SetThreadInformation"));
  const auto cores = reinterpret_cast<CoresFn>(w32_boot->GetProcAddress(kernel32, "GetLogicalProcessorInformation"));
  const bool modules = amd_module_cores();
  if (cores && !modules) read_cores(cores);
  W32_SYSTEM_INFO si;
  w32.GetSystemInfo(&si);
  g_logical_count = static_cast<int>(si.processor_count);
  g_present_priority = true;
  w32_debug("sched: presenting thread hints on, %d cores%s, %u cpus", g_core_count,
            modules ? " (amd modules, every cpu counts as a core)" : "", si.processor_count);
}

void give_back(const Presenter& p) {
  if (!p.thread) return;
  if (p.raised && w32.GetThreadPriority(p.thread) == kAboveNormal) w32.SetThreadPriority(p.thread, p.priority);
  if (p.high_qos) {
    PowerThrottling state{1, 0, 0};
    g_set_thread_information(p.thread, kThreadPowerThrottling, &state, sizeof state);
  }
  w32.CloseHandle(p.thread);
}

void take_present_priority() {
  const DWORD tid = w32.GetCurrentThreadId();
  if (tid == __atomic_load_n(&g_raised_tid, __ATOMIC_RELAXED)) return;
  w32.AcquireSRWLockExclusive(&g_presenter_lock);
  if (__atomic_load_n(&g_present_hold, __ATOMIC_RELAXED)) {
    w32.ReleaseSRWLockExclusive(&g_presenter_lock);
    return;
  }
  if (g_presenter.tid != tid) {
    const DWORD before = g_presenter.tid;
    give_back(g_presenter);
    Presenter p{};
    p.tid = tid;
    const HANDLE process = w32.GetCurrentProcess();
    HANDLE thread = nullptr;
    if (w32.DuplicateHandle(process, w32.GetCurrentThread(), process, &thread, 0, 0, kDuplicateSameAccess)) {
      p.thread = thread;
      p.priority = w32.GetThreadPriority(thread);
      const int cores = usable_cores();
      p.raised = cores >= 2 && p.priority != kPriorityError && p.priority < kAboveNormal &&
                 w32.SetThreadPriority(thread, kAboveNormal);
      PowerThrottling state{1, 1, 0};
      p.high_qos = g_set_thread_information != nullptr &&
                   g_set_thread_information(thread, kThreadPowerThrottling, &state, sizeof state);
      w32_debug("sched: thread %lu '%s' presents after %lu, %d cores usable, priority %d to %d, high qos %s",
                static_cast<unsigned long>(tid), w32_thread_comm(), static_cast<unsigned long>(before), cores,
                p.priority, p.raised ? kAboveNormal : p.priority, p.high_qos ? "on" : "off");
    }
    g_presenter = p;
  }
  __atomic_store_n(&g_raised_tid, tid, __ATOMIC_RELAXED);
  w32.ReleaseSRWLockExclusive(&g_presenter_lock);
}

void let_windows_throttle_when(int fact, int on) {
  w32.AcquireSRWLockExclusive(&g_throttle_lock);
  g_throttle_facts = on ? g_throttle_facts | fact : g_throttle_facts & ~fact;
  const int release = g_throttle_facts == (kMinimized | kGameLoaded);
  if (release != g_throttle_released) {
    g_throttle_released = release;
    void* kernel32 = w32_boot->GetModuleHandleW(reinterpret_cast<const uint16_t*>(u"kernel32.dll"));
    const auto set =
        reinterpret_cast<SetProcessInformationFn>(w32_boot->GetProcAddress(kernel32, "SetProcessInformation"));
    static const DWORD kMasks[2][2] = {{kExecutionSpeed | kIgnoreTimerResolution, kExecutionSpeed},
                                       {kIgnoreTimerResolution, 0}};
    for (const DWORD mask : kMasks[release]) {
      PowerThrottling state{1, mask, 0};
      if (set && set(w32.GetCurrentProcess(), kProcessPowerThrottling, &state, sizeof state)) break;
    }
  }
  w32.ReleaseSRWLockExclusive(&g_throttle_lock);
}

}  // namespace

bool w32_amd_module_cores() { return amd_module_cores(); }

uintptr_t w32_usable_cpus() { return usable_mask(); }

extern "C" __attribute__((visibility("default"))) void __w32_frame_beat() {
  w32_fs_rearm();
  if (__builtin_expect(g_present_priority, 0) && !__atomic_load_n(&g_present_hold, __ATOMIC_RELAXED)) {
    take_present_priority();
  }
  __atomic_store_n(&g_present_thread, w32.GetCurrentThreadId(), __ATOMIC_RELAXED);
  w32_perf_frame();
  if (g_frames_gap_ns) note_frame();
  if (!g_stall_on) return;
  __atomic_store_n(&g_beat_thread, w32.GetCurrentThreadId(), __ATOMIC_RELAXED);
  __atomic_store_n(&g_beat_ns, w32_monotonic_ns(), __ATOMIC_RELAXED);
  __atomic_fetch_add(&g_beat_count, 1, __ATOMIC_RELEASE);
}

extern "C" __attribute__((visibility("default"))) void __w32_present_priority_hold(int reason, int on) {
  if (!g_present_priority || reason == 0) return;
  w32.AcquireSRWLockExclusive(&g_presenter_lock);
  const int before = __atomic_load_n(&g_present_hold, __ATOMIC_RELAXED);
  const int after = on ? before | reason : before & ~reason;
  __atomic_store_n(&g_present_hold, after, __ATOMIC_RELAXED);
  if (after != before) {
    __atomic_store_n(&g_raised_tid, 0, __ATOMIC_RELAXED);
    if (!before) {
      give_back(g_presenter);
      g_presenter = Presenter{};
    }
  }
  w32.ReleaseSRWLockExclusive(&g_presenter_lock);
  if (after != before) {
    w32_debug("sched: presenting thread hints %s%s%s%s", after ? "held" : "back",
              (after & kHoldWindow) ? ", the window is minimized or in the background" : "",
              (after & kHoldVsync) ? ", the driver's own vsync waits unwatched" : "",
              (after & kHoldOldDesktop) ? ", vista or 7 without desktop composition" : "");
  }
}

extern "C" __attribute__((visibility("default"))) int __w32_input_priority(int on) {
  bool raised = __atomic_load_n(&g_input_raised, __ATOMIC_RELAXED);
  if (!g_present_priority || raised == (on != 0)) return raised;
  const HANDLE thread = w32.GetCurrentThread();
  const int priority = w32.GetThreadPriority(thread);
  if (on) {
    raised = priority == 0 && usable_cores() >= 2 && w32.SetThreadPriority(thread, kAboveNormal);
  } else {
    if (priority == kAboveNormal) w32.SetThreadPriority(thread, 0);
    raised = false;
  }
  __atomic_store_n(&g_input_raised, raised, __ATOMIC_RELAXED);
  w32_debug("sched: input thread priority %s", raised ? "raised" : "back to normal");
  return raised;
}

extern "C" __attribute__((visibility("default"))) void __w32_follow_input_priority() {
  const int wanted = __atomic_load_n(&g_input_raised, __ATOMIC_RELAXED) ? kAboveNormal : 0;
  const HANDLE thread = w32.GetCurrentThread();
  if (w32.GetThreadPriority(thread) != wanted) w32.SetThreadPriority(thread, wanted);
}

extern "C" __attribute__((visibility("default"))) void __w32_minimized(int on) {
  let_windows_throttle_when(kMinimized, on);
}

extern "C" __attribute__((visibility("default"))) void __w32_game_loaded(int on) {
  let_windows_throttle_when(kGameLoaded, on);
}

void w32_stall_start() {
  read_affinity();
  const char* present = getenv("BLOX7_W32_PRESENT_PRIORITY");
  if (!present || strcmp(present, "0") != 0) start_present_priority();
  if (const char* frames = getenv("BLOX7_W32_FRAMES")) {
    const int ms = atoi(frames);
    g_frames_gap_ns = static_cast<int64_t>(ms > 0 ? ms : 25) * 1000000;
  }
  const char* value = getenv("BLOX7_W32_STALL_DUMP");
  if (!value) return;
  const int ms = atoi(value);
  g_stall_ns = static_cast<int64_t>(ms > 0 ? ms : 100) * 1000000;
  g_stall_on = true;
  w32.CloseHandle(w32.CreateThread(nullptr, 0, watchdog, nullptr, 0, nullptr));
}
