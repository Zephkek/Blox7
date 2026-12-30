#include <cpuid.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <x86intrin.h>

#include "w32_exception.h"
#include "w32_kernel.h"

extern "C" void* __w32_attach_thread();
HANDLE w32_hires_timer();

namespace {

constexpr int64_t kMs = 1000000;
constexpr int64_t kFirstReportNs = 60000 * kMs, kReportNs = 300000 * kMs, kShortestTailNs = 10000 * kMs;
constexpr int64_t kHitchFloorNs = 25 * kMs, kFastSamplingNs = 2000 * kMs, kBlockedNs = 250 * kMs;
constexpr int64_t kSleptNs = 500 * kMs, kListNs = 5000 * kMs, kLongestWeightNs = 200 * kMs, kProbeNs = 1000 * kMs;
constexpr int64_t kTickNs = 100 * kMs, kHitchTickNs = 4 * kMs;
constexpr int64_t kIdleFrameNs = 950 * kMs, kIdleFrameEndNs = 1100 * kMs;
constexpr DWORD kFinishWaitMs = 3000;
constexpr int kBuckets = 640, kRing = 64, kWorst = 4, kStackWords = 512, kModules = 512, kTries = 3;
constexpr int kThreads = 1024, kGroups = 48, kShownGroups = 6, kWaitStubs = 64, kAdapters = 8, kCpus = 256;
constexpr int kOthers = 256;
constexpr uint32_t kContextControl = 0x00100001;
constexpr DWORD kQueryThread = 0x0040 | 0x0800, kSampleThread = 0x0008 | 0x0040 | 0x00100000;
constexpr int kTimeCritical = 15;
constexpr DWORD kMemCommit = 0x1000, kMemImage = 0x1000000;
constexpr uint64_t kPhase = 3, kWaitStep = 4, kDepth = 0x7c, kIo = 0x80;

enum : uint64_t { kRun, kPresent, kPacing };
enum : uint8_t { kRoblox, kOurs, kAngle, kDriver, kWindows, kOther, kLibc, kStock, kJit };
enum : int { bRoblox, bOurs, bAngle, bDriver, bWindows, bOther, bWait, bIo, bGpu, bReady, bPresent, bPacing, kKinds };
constexpr unsigned kSkipWindows = 1u << kWindows, kSkipStock = 1u << kStock;
constexpr unsigned kSkipRuntime = kSkipWindows | kSkipStock | 1u << kLibc;

const char* const kKindNames[kKinds] = {"roblox", "ours", "angle", "driver", "windows", "other",
                                        "waiting on roblox", "i/o for roblox", "waiting on the gpu",
                                        "waiting for a cpu", "present", "pacing"};
const char* const kNtWaits[] = {"NtWaitForSingleObject", "NtWaitForMultipleObjects", "NtWaitForAlertByThreadId",
                                "NtWaitForKeyedEvent", "NtDelayExecution", "NtRemoveIoCompletion",
                                "NtRemoveIoCompletionEx", "NtSignalAndWaitForSingleObject",
                                "NtWaitForWorkViaWorkerFactory", "NtAlpcSendWaitReceivePort", "NtReplyWaitReceivePort"};
const char* const kWin32uWaits[] = {"NtUserMsgWaitForMultipleObjectsEx",
                                    "NtGdiDdDDIWaitForSynchronizationObjectFromCpu",
                                    "NtGdiDdDDIWaitForSynchronizationObject", "NtGdiDdDDIWaitForVerticalBlankEvent",
                                    "NtGdiDdDDIWaitForVerticalBlankEvent2"};
const char* const kGdiWaits[] = {"D3DKMTWaitForSynchronizationObject", "D3DKMTWaitForSynchronizationObject2",
                                 "D3DKMTWaitForSynchronizationObjectFromCpu", "D3DKMTWaitForVerticalBlankEvent",
                                 "D3DKMTWaitForVerticalBlankEvent2", "D3DKMTWaitForIdle"};
const char* const kAngleFiles[] = {"libGLESv2.dll", "libEGL.dll", "d3dcompiler_47.dll"};
const char* const kDriverPrefixes[] = {"nv", "ati", "amd", "ig", "vm3d", "vbox", "d3d10warp"};
const char* const kStockLibraries[] = {"libc++_shared.so", "libz.so"};

struct Hitch {
  int64_t end_ns, frame_ns, present_ns;
  int8_t cause, second;
  uint8_t cause_pct, second_pct;
};

struct FrameLog {
  uint64_t frames, frame_ns, present_ns, pacing_ns, hitches, blocked, idle_ns;
  uint32_t histogram[kBuckets];
};

uint32_t g_state_at, g_frame_at;
int64_t g_present_begin_ns, g_pacing_begin_ns, g_frame_pacing_ns, g_last_ns, g_average_ns;
int64_t g_longest_ns, g_longest_present_ns, g_blocked_ns, g_pace_ns;
uint32_t g_shown_epoch, g_frame_epoch, g_ring_head;
bool g_hidden, g_in_game, g_idle, g_started, g_finish, g_dlls_changed, g_unlimited;
FrameLog g_log;
Hitch g_ring[kRing];
HANDLE g_wake, g_done;
BOOL(WINAPI* g_unbiased)(uint64_t*);
int64_t g_awake_offset;

template <typename T>
void put(T* at, T value) {
  __atomic_store_n(at, value, __ATOMIC_RELAXED);
}

template <typename T>
T get(const T* at) {
  return __atomic_load_n(at, __ATOMIC_RELAXED);
}

int64_t awake_offset(int64_t now) {
  uint64_t unbiased = 0;
  return g_unbiased && g_unbiased(&unbiased) ? now - static_cast<int64_t>(unbiased) * 100 : 0;
}

uint64_t* own_slot(uint32_t at) {
  uintptr_t teb;
  __asm__("movq %%gs:0x30, %0" : "=r"(teb));
  return reinterpret_cast<uint64_t*>(teb + at);
}

void set_phase(uint64_t phase) {
  if (!g_state_at) return;
  uint64_t* state = own_slot(g_state_at);
  put(state, (*state & ~kPhase) | phase);
}

int bucket_of(int64_t ns) {
  const uint64_t units = static_cast<uint64_t>(ns > 0 ? ns : 0) >> 12;
  if (units < 32) return static_cast<int>(units);
  const int octave = 63 - __builtin_clzll(units);
  const int bucket = (octave - 4) * 32 + static_cast<int>((units >> (octave - 5)) & 31);
  return bucket < kBuckets ? bucket : kBuckets - 1;
}

double bucket_ms(int bucket) {
  if (bucket < 32) return (bucket + 0.5) * 4096 / 1e6;
  return (32 + bucket % 32 + 0.5) * static_cast<double>(uint64_t{1} << (bucket / 32 - 1)) * 4096 / 1e6;
}

void note_frame(int64_t now, int64_t frame, int64_t present, int64_t pacing) {
  put(&g_log.frames, g_log.frames + 1);
  put(&g_log.frame_ns, g_log.frame_ns + static_cast<uint64_t>(frame));
  put(&g_log.present_ns, g_log.present_ns + static_cast<uint64_t>(present));
  put(&g_log.pacing_ns, g_log.pacing_ns + static_cast<uint64_t>(pacing));
  uint32_t* slot = &g_log.histogram[bucket_of(frame)];
  put(slot, *slot + 1);
  if (frame > get(&g_longest_ns)) put(&g_longest_ns, frame);
  if (present > get(&g_longest_present_ns)) put(&g_longest_present_ns, present);
  const int64_t average = g_average_ns;
  put(&g_average_ns, average ? average + (frame - average) / 16 : frame);
  if (frame <= kHitchFloorNs || frame <= 2 * average) return;
  put(&g_log.hitches, g_log.hitches + 1);
  g_ring[g_ring_head % kRing] = Hitch{now, frame, present, -1, -1, 0, 0};
  __atomic_store_n(&g_ring_head, g_ring_head + 1, __ATOMIC_RELEASE);
}

void emit(const char* format, ...) __printflike(1, 2);

void emit(const char* format, ...) {
  char line[1024];
  va_list ap;
  va_start(ap, format);
  int n = vsnprintf(line, sizeof line - 1, format, ap);
  va_end(ap);
  if (n < 0) return;
  if (n > static_cast<int>(sizeof line) - 2) n = sizeof line - 2;
  line[n++] = '\n';
  write(2, line, static_cast<size_t>(n));
}

DWORD WINAPI reporter(void*);

void start_reporter() {
  g_wake = w32.CreateEventW(nullptr, 0, 0, nullptr);
  HANDLE done = w32.CreateEventW(nullptr, 1, 0, nullptr);
  HANDLE thread = g_wake && done ? w32.CreateThread(nullptr, 256 * 1024, reporter, nullptr, 0, nullptr) : nullptr;
  if (thread) {
    __atomic_store_n(&g_done, done, __ATOMIC_RELEASE);
    w32.CloseHandle(thread);
  } else {
    emit("[perf] no summary, its thread did not start");
  }
}

struct Module {
  uintptr_t start, end, code_start, code_end;
  int64_t sampled_ns;
  uint8_t kind;
  char name[31];
};

struct Api {
  int(WINAPI* power_info)(int, void*, unsigned, void*, unsigned);
  BOOL(WINAPI* modules)(HANDLE, HANDLE*, DWORD, DWORD*);
  int(WINAPI* enum_adapters)(void*);
  int(WINAPI* video_memory)(void*);
  int(WINAPI* close_adapter)(void*);
};

struct KmtAdapter {
  uint32_t handle, luid_low;
  int32_t luid_high;
  uint32_t sources;
  int32_t precise;
};
static_assert(sizeof(KmtAdapter) == 20);

struct KmtAdapters {
  uint32_t count;
  KmtAdapter* adapters;
};

struct KmtVideoMemory {
  HANDLE process;
  uint32_t adapter, group;
  uint64_t budget, usage, reservation, available;
  uint32_t physical;
};
static_assert(sizeof(KmtVideoMemory) == 56);

struct ThreadBasics {
  int32_t exit_status;
  uintptr_t teb, process, thread, affinity;
  int32_t priority, base_priority;
};
static_assert(sizeof(ThreadBasics) == 48);

struct CpuPower {
  uint32_t number, max_mhz, current_mhz, limit_mhz, max_idle, current_idle;
};
static_assert(sizeof(CpuPower) == 24);

struct ThreadCpu {
  DWORD id;
  uint64_t cpu;
};

struct Other {
  DWORD tid;
  HANDLE handle;
  uintptr_t teb;
  bool native;
};

struct Group {
  char name[24];
  uint32_t threads;
  uint64_t cpu;
};

struct Totals {
  int64_t begin_ns, end_ns, hidden_ns, asleep_ns, idle_ns;
  uint64_t frames, frame_ns, present_ns, pacing_ns, hitches, blocked;
  int64_t longest_ns, longest_present_ns;
  uint32_t histogram[kBuckets];
  int64_t kind_ns[kKinds], sampled_ns, other_ns[kKinds];
  uint64_t busy_cpu, busy_clock;
  uint64_t process_cpu, process_clock, system_busy, system_all, children_cpu;
  uint64_t probes, free_sum, free_min, told_probes, told_sum, told_min;
  uint64_t commit_max, commit_limit, private_max, working_max;
  uint64_t gpu_max, gpu_budget, shared_max, faults, page_reads, speed_probes, speed_sum, speed_min;
  uint64_t fs_refaults, fs_emulated, syscall_traps, isa_traps, sleep_spin_ns, futex_spin_ns, maps_reads, maps_ns, maps_max_ns;
  uint64_t log_writes, log_ns, runs_peak, runs_dropped;
  uint64_t pump_turns, pump_input, pump_busy_ns, pump_moves;
  int64_t pump_longest, jni_objects, jni_locals;
  Hitch worst[kWorst];
  int worst_count;
  Group groups[kGroups];
  int group_count;
};

Api g_api;
Module g_modules[kModules], g_old_modules[kModules];
int g_module_count;
uint64_t g_module_generation = ~0ull;
void* g_dll_cookie;
char g_exe_dir[1024], g_windows_dir[520];
uintptr_t g_wait_returns[kWaitStubs], g_rearm;
int g_wait_count;
const volatile int64_t* g_isa_traps;
int(HOSTCALL* g_isa_owns)(uintptr_t);
alignas(16) uint8_t g_context[1536];
uintptr_t g_stack[kStackWords];
uint8_t g_page[4096];
CpuPower g_cpus[kCpus];
ThreadCpu g_seen[kThreads], g_next_seen[kThreads];
int g_seen_count;
uint32_t g_adapters[kAdapters];
int g_adapter_count;
bool g_adapters_chosen;
Totals g_interval, g_session;
Other g_others[kOthers];
int g_other_count;
int64_t g_last_other_ns;
FrameLog g_taken;
uint32_t g_ring_tail;
int64_t g_frame_kind_ns[kKinds], g_frame_from, g_last_sample_ns, g_start_ns, g_gone_beat;
bool g_sampler_on = true, g_said_off, g_said_blocked, g_thread_states, g_invariant_tsc;
int g_failures, g_logical_cpus, g_usable_cpus;
uint64_t g_samples, g_busy_cpu, g_busy_clock, g_ram_mb, g_rng = 0x9e3779b97f4a7c15ull;
DWORD g_busy_tid;
double g_limit, g_saved;
bool g_limit_display;
uint64_t g_refresh_ns, g_primary_ns;
DWORD g_sampled_tid;
HANDLE g_sampled;
uintptr_t g_sampled_teb;
uint64_t g_last_process_cpu, g_last_process_clock, g_last_idle, g_last_all, g_last_faults, g_last_reads, g_last_children;
uint64_t g_last_refaults, g_last_emulated, g_last_syscalls, g_last_isa, g_last_sleep_spin, g_last_futex_spin, g_last_maps_reads,
    g_last_maps_ns, g_last_log_writes, g_last_log_ns, g_last_runs_dropped;
char g_render_name[24] = "?";
uint64_t g_pump_turns, g_pump_input, g_pump_busy_ns, g_pump_moves, g_last_pump_turns, g_last_pump_input, g_last_pump_busy,
    g_last_pump_moves;
int64_t g_pump_longest;
const int64_t *g_jni_objects, *g_jni_locals;

template <typename Fn>
void both(Fn fn) {
  fn(g_interval);
  fn(g_session);
}

uint64_t next_random() {
  g_rng ^= g_rng << 13;
  g_rng ^= g_rng >> 7;
  g_rng ^= g_rng << 17;
  return g_rng;
}

template <typename Fn>
void resolve(void* module, const char* name, Fn* fn) {
  *fn = module ? reinterpret_cast<Fn>(w32_boot->GetProcAddress(module, name)) : nullptr;
}

void* module_handle(const char16_t* name) {
  return w32_boot->GetModuleHandleW(reinterpret_cast<const uint16_t*>(name));
}

void* load(const char16_t* name) { return w32_boot->LoadLibraryW(reinterpret_cast<const uint16_t*>(name)); }

bool peek(uintptr_t at, void* out, size_t size) {
  size_t got = 0;
  return w32.ReadProcessMemory(w32.GetCurrentProcess(), reinterpret_cast<const void*>(at), out, size, &got) && got == size;
}

void add_wait_return(uintptr_t at) {
  for (int i = 0; i < g_wait_count; i++) {
    if (g_wait_returns[i] == at) return;
  }
  g_wait_returns[g_wait_count++] = at;
}

void add_wait_stub(void* module, const char* name) {
  const auto at = reinterpret_cast<uintptr_t>(module ? w32_boot->GetProcAddress(module, name) : nullptr);
  uint8_t p[40];
  if (!at || !peek(at, p, sizeof p) || p[0] != 0x4c || p[1] != 0x8b || p[2] != 0xd1 || p[3] != 0xb8) return;
  for (int i = 8; i < 30 && g_wait_count + 2 <= kWaitStubs; i++) {
    if (p[i] != 0x0f || p[i + 1] != 0x05) continue;
    add_wait_return(at + i + 2);
    if (p[i + 2] == 0xc3 && p[i + 3] == 0xcd && p[i + 4] == 0x2e) add_wait_return(at + i + 5);
    return;
  }
}

uint64_t filetime(W32_FILETIME t) { return static_cast<uint64_t>(t.hi) << 32 | t.lo; }

uint64_t cpu_clock() { return g_invariant_tsc ? __rdtsc() : static_cast<uint64_t>(w32_monotonic_ns() / 100); }

bool thread_cpu(HANDLE thread, uint64_t* cpu) {
  W32_FILETIME created, exited, kernel, user;
  if (g_invariant_tsc) return w32.QueryThreadCycleTime(thread, cpu);
  if (!w32.GetThreadTimes(thread, &created, &exited, &kernel, &user)) return false;
  *cpu = filetime(kernel) + filetime(user);
  return true;
}

bool process_cpu(uint64_t* cpu) {
  W32_FILETIME created, exited, kernel, user;
  if (g_invariant_tsc) return w32.QueryProcessCycleTime(w32.GetCurrentProcess(), cpu);
  if (!w32.GetProcessTimes(w32.GetCurrentProcess(), &created, &exited, &kernel, &user)) return false;
  *cpu = filetime(kernel) + filetime(user);
  return true;
}

void WINAPI dlls_changed(unsigned, const void*, void*) { __atomic_store_n(&g_dlls_changed, true, __ATOMIC_RELEASE); }

void init_api() {
  void* ntdll = module_handle(u"ntdll.dll");
  void* kernel32 = module_handle(u"kernel32.dll");
  void* win32u = module_handle(u"win32u.dll");
  void* gdi32 = load(u"gdi32.dll");
  resolve(load(u"powrprof.dll"), "CallNtPowerInformation", &g_api.power_info);
  resolve(kernel32, "K32EnumProcessModules", &g_api.modules);
  if (!g_api.modules) resolve(load(u"psapi.dll"), "EnumProcessModules", &g_api.modules);
  resolve(gdi32, "D3DKMTEnumAdapters2", &g_api.enum_adapters);
  resolve(gdi32, "D3DKMTQueryVideoMemoryInfo", &g_api.video_memory);
  resolve(gdi32, "D3DKMTCloseAdapter", &g_api.close_adapter);
  if (w32.LdrRegisterDllNotification(0, dlls_changed, nullptr, &g_dll_cookie) < 0) g_dll_cookie = nullptr;
  unsigned top = 0, unused = 0, power = 0;
  __cpuid(0x80000000, top, unused, unused, unused);
  if (top >= 0x80000007) __cpuid(0x80000007, unused, unused, unused, power);
  uint64_t cycles = 0;
  g_invariant_tsc = (power >> 8 & 1) && w32.QueryThreadCycleTime(w32.GetCurrentThread(), &cycles);
  for (const char* name : kNtWaits) add_wait_stub(ntdll, name);
  for (const char* name : kWin32uWaits) add_wait_stub(win32u, name);
  for (const char* name : kGdiWaits) add_wait_stub(gdi32, name);
  if (w32_boot->size >= sizeof(struct w32boot)) {
    g_isa_traps = w32_boot->isa_traps;
    g_isa_owns = w32_boot->isa_owns;
  }
  g_rearm = w32_fs_rearm_code();
  W32_SYSTEM_INFO si;
  w32.GetSystemInfo(&si);
  g_logical_cpus = static_cast<int>(si.processor_count);
  const int usable = __builtin_popcountll(w32_usable_cpus());
  g_usable_cpus = usable > 0 && usable < g_logical_cpus ? usable : g_logical_cpus;
  snprintf(g_exe_dir, sizeof g_exe_dir, "%s", w32_boot->exe_dir ? w32_boot->exe_dir : "");
  const volatile WCHAR* shared = reinterpret_cast<const volatile WCHAR*>(uintptr_t{0x7ffe0030});
  WCHAR root[262];
  int n = 0;
  for (; n < 260 && shared[n]; n++) root[n] = shared[n];
  if (n && root[n - 1] != '\\') root[n++] = '\\';
  root[n] = 0;
  if (w32_utf16_to_utf8(root, g_windows_dir, sizeof g_windows_dir) < 0) g_windows_dir[0] = 0;
}

bool starts_with(const char* text, const char* prefix) {
  return *prefix && strncasecmp(text, prefix, strlen(prefix)) == 0;
}

bool contains(const char* text, const char* part) {
  for (; *text; text++) {
    if (starts_with(text, part)) return true;
  }
  return false;
}

uint8_t image_kind(const char* path, const char* name) {
  if (starts_with(path, g_exe_dir)) {
    for (const char* angle : kAngleFiles) {
      if (strcasecmp(name, angle) == 0) return kAngle;
    }
    return kOurs;
  }
  if (!starts_with(path, g_windows_dir)) return kOther;
  if (contains(path, "\\DriverStore\\")) return kDriver;
  for (const char* prefix : kDriverPrefixes) {
    if (starts_with(name, prefix)) return kDriver;
  }
  return kWindows;
}

Module* find_in(Module* list, int count, uintptr_t address) {
  int lo = 0, hi = count;
  while (lo < hi) {
    const int mid = (lo + hi) / 2;
    if (list[mid].end <= address) lo = mid + 1;
    else hi = mid;
  }
  return lo < count && list[lo].start <= address ? &list[lo] : nullptr;
}

Module* find_module(uintptr_t address) { return find_in(g_modules, g_module_count, address); }

Module* add_module(uintptr_t start, uintptr_t end, uintptr_t code_start, uintptr_t code_end, uint8_t kind,
                   const char* name) {
  if (start >= end) return nullptr;
  if (Module* known = find_module(start)) return known;
  int at = 0;
  while (at < g_module_count && g_modules[at].start < start) at++;
  if (g_module_count == kModules || (at < g_module_count && g_modules[at].start < end)) return nullptr;
  memmove(&g_modules[at + 1], &g_modules[at], static_cast<size_t>(g_module_count - at) * sizeof(Module));
  g_module_count++;
  g_modules[at] = Module{start, end, code_start, code_end, 0, kind, {}};
  snprintf(g_modules[at].name, sizeof g_modules[at].name, "%s", name);
  return &g_modules[at];
}

void add_elf(void*, uintptr_t start, uintptr_t, uintptr_t end, uint64_t, const char* path) {
  W32_MEMORY_BASIC_INFORMATION m;
  if (!w32.VirtualQuery(reinterpret_cast<void*>(start), &m, sizeof m) || !(m.protect & 0xf0)) return;
  const char* slash = strrchr(path, '/');
  const char* name = slash ? slash + 1 : path;
  uint8_t kind = strcmp(name, "libroblox.so") == 0 ? kRoblox : strcmp(name, "libc.so") == 0 ? kLibc : kOurs;
  for (const char* stock : kStockLibraries) {
    if (strcmp(name, stock) == 0) kind = kStock;
  }
  add_module(start, end, start, end, kind, name);
}

uint32_t pe_u32(const uint8_t* at) {
  uint32_t value;
  memcpy(&value, at, sizeof value);
  return value;
}

const uint8_t* pe_header(uintptr_t base) {
  if (!peek(base, g_page, sizeof g_page) || g_page[0] != 'M' || g_page[1] != 'Z') return nullptr;
  const uint32_t at = pe_u32(g_page + 0x3c);
  if (at > sizeof g_page - 24 - 240) return nullptr;
  const uint8_t* header = g_page + at;
  return memcmp(header, "PE\0\0", 4) == 0 && header[24] == 0x0b && header[25] == 0x02 ? header : nullptr;
}

Module* add_image(uintptr_t base) {
  const uint8_t* header = pe_header(base);
  if (!header) return nullptr;
  const uintptr_t code = base + pe_u32(header + 24 + 20), code_size = pe_u32(header + 24 + 4);
  const uintptr_t end = base + pe_u32(header + 24 + 56);
  WCHAR wide[520];
  char path[1040];
  const DWORD length = w32.GetModuleFileNameW(reinterpret_cast<HANDLE>(base), wide, 519);
  if (!length) return nullptr;
  wide[length < 519 ? length : 519] = 0;
  if (w32_utf16_to_utf8(wide, path, sizeof path) < 0) return nullptr;
  const char* slash = strrchr(path, '\\');
  const char* name = slash ? slash + 1 : path;
  return add_module(base, end, code, code + code_size, image_kind(path, name), name);
}

void load_modules() {
  const uint64_t generation = w32_loader_generation();
  if (generation == g_module_generation && !__atomic_load_n(&g_dlls_changed, __ATOMIC_ACQUIRE)) return;
  __atomic_store_n(&g_dlls_changed, false, __ATOMIC_RELAXED);
  const int old_count = g_module_count;
  memcpy(g_old_modules, g_modules, static_cast<size_t>(old_count) * sizeof(Module));
  g_module_count = 0;
  g_module_generation = generation;
  w32_loader_segments(add_elf, nullptr);
  HANDLE handles[512];
  DWORD bytes = 0;
  if (g_api.modules && g_api.modules(w32.GetCurrentProcess(), handles, sizeof handles, &bytes)) {
    for (DWORD i = 0; i < bytes / sizeof(HANDLE) && i < 512; i++) add_image(reinterpret_cast<uintptr_t>(handles[i]));
  }
  for (int i = 0; i < g_module_count; i++) {
    Module& m = g_modules[i];
    const Module* before = find_in(g_old_modules, old_count, m.start);
    if (before && before->start == m.start && strcmp(before->name, m.name) == 0) m.sampled_ns = before->sampled_ns;
  }
}

Module* module_at(uintptr_t address) {
  if (Module* known = find_module(address)) return known;
  W32_MEMORY_BASIC_INFORMATION m;
  if (!w32.VirtualQuery(reinterpret_cast<void*>(address), &m, sizeof m) || m.state != kMemCommit) return nullptr;
  if (m.type == kMemImage) return add_image(reinterpret_cast<uintptr_t>(m.allocation_base));
  if (!(m.protect & 0xf0)) return nullptr;
  static Module jit{0, 0, 0, 0, 0, kJit, "jit"}, isa{0, 0, 0, 0, 0, kOurs, "isa"};
  Module& code = (g_rearm && address - g_rearm < 4096) || (g_isa_owns && g_isa_owns(address)) ? isa : jit;
  code.start = code.code_start = reinterpret_cast<uintptr_t>(m.base);
  code.end = code.code_end = code.start + m.region_size;
  return &code;
}

bool after_call(uintptr_t address, const Module& m) {
  uint8_t code[7];
  if (address < m.code_start + 8 || address > m.code_end || !peek(address - sizeof code, code, sizeof code)) {
    return false;
  }
  const uint8_t* p = code + sizeof code;
  if (p[-5] == 0xe8 || (p[-6] == 0xff && p[-5] == 0x15)) return true;
  if (p[-2] == 0xff && (p[-1] & 0xf8) == 0xd0) return true;
  if (p[-2] == 0xff && (p[-1] & 0xf8) == 0x10 && (p[-1] & 7) != 4 && (p[-1] & 7) != 5) return true;
  if (p[-3] == 0xff && (p[-2] & 0xf8) == 0x50 && (p[-2] & 7) != 4) return true;
  if (p[-6] == 0xff && (p[-5] & 0xf8) == 0x90 && (p[-5] & 7) != 4) return true;
  if (p[-3] == 0xff && p[-2] == 0x14) return true;
  if (p[-4] == 0xff && p[-3] == 0x54) return true;
  return p[-7] == 0xff && p[-6] == 0x94;
}

const Module* first_caller(size_t from, size_t words, unsigned skip) {
  for (size_t i = from; i < words; i++) {
    const uintptr_t value = g_stack[i];
    if (value < 0x10000) continue;
    const Module* m = find_module(value);
    if (m && !(skip >> m->kind & 1) && after_call(value, *m)) return m;
  }
  return nullptr;
}

bool in_wait(uintptr_t rip) {
  for (int i = 0; i < g_wait_count; i++) {
    if (g_wait_returns[i] == rip) return true;
  }
  return false;
}

bool in_kernel(uintptr_t rip) {
  uint8_t p[2];
  return peek(rip - sizeof p, p, sizeof p) && ((p[0] == 0x0f && p[1] == 0x05) || (p[0] == 0xcd && p[1] == 0x2e));
}

int waited_on(const Module* by, bool io) {
  if (!by) return bOurs;
  if (by->kind == kRoblox) return io ? bIo : bWait;
  if (by->kind == kDriver || by->kind == kAngle) return bGpu;
  return by->kind == kOther ? bOther : bOurs;
}

size_t copy_stack(uintptr_t from) {
  W32_MEMORY_BASIC_INFORMATION m;
  if (!w32.VirtualQuery(reinterpret_cast<void*>(from), &m, sizeof m) || m.state != kMemCommit ||
      !(m.protect & 0x66) || (m.protect & 0x101)) {
    return 0;
  }
  const size_t room = reinterpret_cast<uintptr_t>(m.base) + m.region_size - from;
  size_t bytes = 0;
  w32.ReadProcessMemory(w32.GetCurrentProcess(), reinterpret_cast<const void*>(from), g_stack,
                        room < sizeof g_stack ? room : sizeof g_stack, &bytes);
  return bytes / sizeof(uintptr_t);
}

const Module* requester(uintptr_t frame) {
  uintptr_t link[2] = {};
  for (int hops = 0; hops < 64 && frame && !(frame & 7) && peek(frame, link, sizeof link); hops++) {
    const Module* m = find_module(link[1]);
    if (!m || m->kind != kLibc) {
      if (m && m->kind != kStock && m->kind != kWindows) return m;
      break;
    }
    if (link[0] <= frame) break;
    frame = link[0];
  }
  return first_caller(0, copy_stack(frame + sizeof link), kSkipRuntime);
}

int classify(const WinContext& c, const Module* m) {
  if (!m) return bWindows;
  if (m->kind != kLibc && m->kind != kStock && m->kind != kWindows && m->kind != kJit) return m->kind;
  const size_t words = copy_stack(c.rsp);
  if (m->kind == kJit) {
    const Module* by = first_caller(0, words, kSkipWindows);
    return by && (by->kind == kRoblox || by->kind == kDriver) ? by->kind : bOther;
  }
  if (m->kind != kWindows) {
    const Module* by = first_caller(0, words, m->kind == kStock ? kSkipRuntime : kSkipStock);
    return by && by->kind == kRoblox ? bRoblox : bOurs;
  }
  const Module* by = first_caller(0, words, kSkipWindows);
  const int kind = by ? by->kind : kWindows;
  if (in_wait(c.rip)) {
    if (kind == kDriver || kind == kAngle) return bGpu;
    return kind == kOther || kind == kWindows ? kind : bOurs;
  }
  return kind == kLibc || kind == kStock ? bOurs : kind;
}

void sampler_off(const char* why) {
  g_sampler_on = false;
  if (!g_said_off) emit("[perf] sampler off, %s", why);
  g_said_off = true;
}

void probe_busy() {
  uint64_t cpu = 0;
  const uint64_t clock = cpu_clock();
  if (!g_sampled || !thread_cpu(g_sampled, &cpu)) {
    g_busy_clock = 0;
    return;
  }
  if (g_busy_clock && g_busy_tid == g_sampled_tid && cpu >= g_busy_cpu && clock > g_busy_clock) {
    both([&](Totals& t) {
      t.busy_cpu += cpu - g_busy_cpu;
      t.busy_clock += clock - g_busy_clock;
    });
  }
  g_busy_cpu = cpu;
  g_busy_clock = clock;
  g_busy_tid = g_sampled_tid;
}

bool open_sampled(int64_t beat) {
  const DWORD tid = w32_present_thread();
  if (tid != g_sampled_tid) {
    g_sampler_on = true;
    g_failures = 0;
  } else if (g_sampled || beat == g_gone_beat || !g_sampler_on) {
    return g_sampled && g_sampler_on;
  }
  if (g_sampled) {
    probe_busy();
    w32.CloseHandle(g_sampled);
  }
  g_sampled = tid ? w32.OpenThread(kSampleThread, 0, tid) : nullptr;
  g_sampled_tid = tid;
  g_gone_beat = beat;
  g_last_sample_ns = 0;
  ThreadBasics basics{};
  if (g_sampled && g_state_at && w32.NtQueryInformationThread(g_sampled, 0, &basics, sizeof basics, nullptr) >= 0) {
    g_sampled_teb = basics.teb;
  } else {
    g_sampled_teb = 0;
  }
  if (!g_sampled) {
    if (tid && ++g_failures == kTries) sampler_off("the render thread cannot be opened");
    return false;
  }
  const char* name = w32_thread_name_of(tid);
  snprintf(g_render_name, sizeof g_render_name, "%s", *name ? name : "?");
  probe_busy();
  return g_sampler_on;
}

uint64_t sampled_slot(uint32_t at) {
  uint64_t value = 0;
  return g_sampled_teb && peek(g_sampled_teb + at, &value, sizeof value) ? value : 0;
}

int thread_state(HANDLE thread) {
  uint8_t info[0x50];
  uint32_t state = 0;
  if (!g_thread_states || w32.NtQueryInformationThread(thread, 40, info, sizeof info, nullptr) < 0) return -1;
  memcpy(&state, info + 0x44, sizeof state);
  return static_cast<int>(state);
}

bool ready(int state) { return state == 1 || state == 3 || state == 7; }

bool waits_for_cpu(HANDLE thread) { return ready(thread_state(thread)); }

void sample(int64_t now) {
  const int64_t beat = __atomic_load_n(&g_last_ns, __ATOMIC_ACQUIRE);
  if (!open_sampled(beat)) return;
  const uint64_t state = sampled_slot(g_state_at);
  const uintptr_t frame = state & kDepth ? sampled_slot(g_frame_at) : 0;
  const bool running = !(state & (kPhase | kDepth)), ready = waits_for_cpu(g_sampled);
  auto* context = reinterpret_cast<WinContext*>(g_context);
  context->context_flags = kContextControl;
  const int64_t asked = w32_monotonic_ns();
  if ((running || ready) && !w32.GetThreadContext(g_sampled, context)) {
    if (w32.WaitForSingleObject(g_sampled, 0) == 0) {
      probe_busy();
      w32.CloseHandle(g_sampled);
      g_sampled = nullptr;
      g_gone_beat = beat;
    } else if (++g_failures == kTries) {
      sampler_off("the render thread's registers cannot be read");
    }
    return;
  }
  g_failures = 0;
  const bool starved = ready && w32_monotonic_ns() - asked >= kMs;
  const int64_t since = g_last_sample_ns ? now - g_last_sample_ns : 0;
  g_last_sample_ns = now;
  if (since <= 0) return;
  Module* where = running ? module_at(context->rip) : nullptr;
  int kind = (state & kPhase) == kPresent ? bPresent : bPacing;
  if (running) kind = classify(*context, where);
  else if ((state & kPhase) == kRun) kind = waited_on(requester(frame), state & kIo);
  if (starved) kind = bReady;
  const int64_t weight = since < kLongestWeightNs ? since : kLongestWeightNs;
  both([&](Totals& t) {
    t.kind_ns[kind] += weight;
    t.sampled_ns += weight;
  });
  if (where && kind == where->kind) where->sampled_ns += weight;
  if (beat != g_frame_from) {
    memset(g_frame_kind_ns, 0, sizeof g_frame_kind_ns);
    g_frame_from = beat;
  }
  const int64_t into = now > beat ? now - beat : 0;
  g_frame_kind_ns[kind] += weight < into ? weight : into;
  g_samples++;
}

const Other* pick_other(bool* waiting) {
  *waiting = false;
  if (!g_other_count || !g_state_at) return nullptr;
  const Other& o = g_others[next_random() % static_cast<uint64_t>(g_other_count)];
  uint64_t state = 0;
  const int scheduled = thread_state(o.handle);
  const bool busy = o.tid != w32_present_thread() && peek(o.teb + g_state_at, &state, sizeof state) &&
                    !(state & (kPhase | kDepth)) && (scheduled < 0 || scheduled == 2 || ready(scheduled));
  *waiting = busy && ready(scheduled);
  return busy ? &o : nullptr;
}

int asked_by(const WinContext& c) {
  const Module* by = first_caller(0, copy_stack(c.rsp), kSkipRuntime);
  if (!by) return bReady;
  return by->kind <= kOther ? by->kind : bOther;
}

void sample_other(int64_t now, const Other* o, bool waiting) {
  const int64_t since = g_last_other_ns ? now - g_last_other_ns : 0;
  g_last_other_ns = now;
  auto* context = reinterpret_cast<WinContext*>(g_context);
  context->context_flags = kContextControl;
  if (since <= 0 || !o || !w32.GetThreadContext(o->handle, context) || in_wait(context->rip)) return;
  if (!g_thread_states && o->native && in_kernel(context->rip)) return;
  const int kind =
      waiting && in_kernel(context->rip) ? asked_by(*context) : classify(*context, module_at(context->rip));
  const int64_t weight = (since < kLongestWeightNs ? since : kLongestWeightNs) * g_other_count;
  both([&](Totals& t) { t.other_ns[kind] += weight; });
}

void keep_worst(Totals& t, const Hitch& h) {
  int slot = t.worst_count < kWorst ? t.worst_count++ : -1;
  if (slot < 0) {
    slot = 0;
    for (int i = 1; i < kWorst; i++) {
      if (t.worst[i].frame_ns < t.worst[slot].frame_ns) slot = i;
    }
    if (t.worst[slot].frame_ns >= h.frame_ns) return;
  }
  t.worst[slot] = h;
}

void name_cause(Hitch* h) {
  int64_t total = 0;
  for (int64_t ns : g_frame_kind_ns) total += ns;
  if (2 * total < h->frame_ns) return;
  for (int pick = 0; pick < 2; pick++) {
    int best = -1;
    for (int k = 0; k < kKinds; k++) {
      if (k == h->cause || k == bPresent || !g_frame_kind_ns[k]) continue;
      if (best < 0 || g_frame_kind_ns[k] > g_frame_kind_ns[best]) best = k;
    }
    const auto pct = static_cast<uint8_t>(best < 0 ? 0 : 100 * g_frame_kind_ns[best] / total);
    if (pct < 10) return;
    if (pick == 0) {
      h->cause = static_cast<int8_t>(best);
      h->cause_pct = pct;
    } else {
      h->second = static_cast<int8_t>(best);
      h->second_pct = pct;
    }
  }
}

void take_hitches() {
  const uint32_t head = __atomic_load_n(&g_ring_head, __ATOMIC_ACQUIRE);
  if (head - g_ring_tail > kRing) g_ring_tail = head - kRing;
  for (; g_ring_tail != head; g_ring_tail++) {
    Hitch h = g_ring[g_ring_tail % kRing];
    if (h.end_ns - h.frame_ns == g_frame_from) name_cause(&h);
    both([&](Totals& t) { keep_worst(t, h); });
  }
}

void probe_speed() {
  const int count = g_logical_cpus < kCpus ? g_logical_cpus : kCpus;
  const unsigned size = static_cast<unsigned>(count) * sizeof(CpuPower);
  if (!g_api.power_info || count <= 0 || g_api.power_info(11, nullptr, 0, g_cpus, size) != 0) return;
  uint64_t lowest = 100;
  for (int i = 0; i < count; i++) {
    const uint64_t limit = g_cpus[i].max_mhz ? uint64_t{g_cpus[i].limit_mhz} * 100 / g_cpus[i].max_mhz : 100;
    if (limit < lowest) lowest = limit;
  }
  both([&](Totals& t) {
    if (!t.speed_probes || lowest < t.speed_min) t.speed_min = lowest;
    t.speed_sum += lowest;
    t.speed_probes++;
  });
}

void probe() {
  probe_busy();
  W32_MEMORYSTATUSEX status{};
  status.length = sizeof status;
  if (w32.GlobalMemoryStatusEx(&status)) {
    const uint64_t free_mb = status.avail_phys >> 20, commit_mb = (status.total_page - status.avail_page) >> 20;
    both([&](Totals& t) {
      t.free_sum += free_mb;
      t.probes++;
      if (!t.free_min || free_mb < t.free_min) t.free_min = free_mb;
      if (commit_mb > t.commit_max) t.commit_max = commit_mb;
      t.commit_limit = status.total_page >> 20;
    });
  }
  if (const uint64_t told = get(&g_w32_told_ram) >> 20) {
    both([&](Totals& t) {
      if (!t.told_probes++ || told < t.told_min) t.told_min = told;
      t.told_sum += told;
    });
  }
  W32_VM_COUNTERS vm{};
  if (w32.NtQueryInformationProcess(w32.GetCurrentProcess(), 3, &vm, sizeof vm, nullptr) >= 0) {
    const uint64_t faults = g_last_faults && vm.page_fault_count >= g_last_faults ? vm.page_fault_count - g_last_faults
                                                                                  : 0;
    g_last_faults = vm.page_fault_count;
    both([&](Totals& t) {
      if (vm.pagefile_usage >> 20 > t.private_max) t.private_max = vm.pagefile_usage >> 20;
      if (vm.working_set >> 20 > t.working_max) t.working_max = vm.working_set >> 20;
      t.faults += faults;
    });
  }
  uint32_t performance[256] = {};
  if (w32.NtQuerySystemInformation(2, performance, sizeof performance, nullptr) >= 0) {
    const uint32_t reads = performance[0x54 / 4];
    if (g_last_reads && reads >= g_last_reads) both([&](Totals& t) { t.page_reads += reads - g_last_reads; });
    g_last_reads = reads;
  }
  uint64_t cpu = 0;
  const uint64_t clock = cpu_clock();
  if (process_cpu(&cpu)) {
    if (g_last_process_clock && cpu >= g_last_process_cpu && clock > g_last_process_clock) {
      both([&](Totals& t) {
        t.process_cpu += cpu - g_last_process_cpu;
        t.process_clock += clock - g_last_process_clock;
      });
    }
    g_last_process_cpu = cpu;
    g_last_process_clock = clock;
  }
  W32_FILETIME idle, kernel, user;
  if (w32.GetSystemTimes(&idle, &kernel, &user)) {
    const uint64_t all = filetime(kernel) + filetime(user), quiet = filetime(idle);
    if (g_last_all && all >= g_last_all && quiet >= g_last_idle && all - g_last_all >= quiet - g_last_idle) {
      both([&](Totals& t) {
        t.system_all += all - g_last_all;
        t.system_busy += (all - g_last_all) - (quiet - g_last_idle);
      });
    }
    g_last_all = all;
    g_last_idle = quiet;
  }
  const uint64_t children = w32_children_cpu();
  if (children >= g_last_children) both([&](Totals& t) { t.children_cpu += children - g_last_children; });
  g_last_children = children;
  probe_speed();
  KmtVideoMemory best{}, best_shared{};
  bool used[kAdapters] = {};
  for (int i = 0; i < g_adapter_count; i++) {
    KmtVideoMemory local{nullptr, g_adapters[i], 0, 0, 0, 0, 0, 0};
    KmtVideoMemory shared{nullptr, g_adapters[i], 1, 0, 0, 0, 0, 0};
    if (g_api.video_memory(&local) < 0 || g_api.video_memory(&shared) < 0) continue;
    used[i] = local.usage != 0;
    if (local.usage > best.usage || (local.usage == best.usage && local.budget > best.budget)) {
      best = local;
      best_shared = shared;
    }
  }
  if (!g_adapters_chosen) {
    int kept = 0;
    for (int i = 0; i < g_adapter_count; i++) {
      if (used[i]) g_adapters[kept++] = g_adapters[i];
      else g_api.close_adapter(&g_adapters[i]);
    }
    g_adapter_count = kept;
    g_adapters_chosen = true;
  }
  both([&](Totals& t) {
    if (best.budget && best.usage >> 20 >= t.gpu_max) {
      t.gpu_max = best.usage >> 20;
      t.gpu_budget = best.budget >> 20;
    }
    if (best_shared.usage >> 20 > t.shared_max) t.shared_max = best_shared.usage >> 20;
  });
}

void open_adapters() {
  if (!g_api.enum_adapters || !g_api.video_memory || !g_api.close_adapter) return;
  KmtAdapter adapters[kAdapters];
  KmtAdapters list{kAdapters, adapters};
  if (g_api.enum_adapters(&list) < 0) return;
  for (uint32_t i = 0; i < list.count && i < kAdapters; i++) g_adapters[g_adapter_count++] = adapters[i].handle;
}

void close_adapters() {
  for (int i = 0; i < g_adapter_count; i++) g_api.close_adapter(&g_adapters[i]);
  g_adapter_count = 0;
}

Group& add_group(Totals& t, const char* name) {
  int at = 0;
  while (at < t.group_count && strcmp(t.groups[at].name, name) != 0) at++;
  if (at == kGroups) {
    at = kGroups - 1;
    snprintf(t.groups[at].name, sizeof t.groups[at].name, "other threads");
  } else if (at == t.group_count) {
    snprintf(t.groups[t.group_count++].name, sizeof t.groups[0].name, "%s", name);
  }
  return t.groups[at];
}

void list_others() {
  for (int i = 0; i < g_other_count; i++) w32.CloseHandle(g_others[i].handle);
  g_other_count = 0;
  const DWORD self = w32.GetCurrentThreadId();
  HANDLE thread = nullptr, next = nullptr;
  bool kept = false;
  while (w32.NtGetNextThread(w32.GetCurrentProcess(), thread, kSampleThread, 0, 0, &next) >= 0) {
    if (thread && !kept) w32.CloseHandle(thread);
    thread = next;
    const DWORD tid = w32.GetThreadId(thread);
    ThreadBasics basics{};
    kept = g_other_count < kOthers && tid != self &&
           w32.NtQueryInformationThread(thread, 0, &basics, sizeof basics, nullptr) >= 0;
    if (!kept) continue;
    uintptr_t start = 0;
    w32.NtQueryInformationThread(thread, 9, &start, sizeof start, nullptr);
    const Module* entry = find_module(start);
    g_others[g_other_count++] = Other{tid, thread, basics.teb, !entry || entry->kind != kLibc};
  }
  if (thread && !kept) w32.CloseHandle(thread);
}

void walk_threads() {
  Totals walk{};
  const DWORD self = w32.GetCurrentThreadId();
  int seen = 0;
  HANDLE thread = nullptr, next = nullptr;
  while (w32.NtGetNextThread(w32.GetCurrentProcess(), thread, kQueryThread, 0, 0, &next) >= 0) {
    if (thread) w32.CloseHandle(thread);
    thread = next;
    const DWORD tid = w32.GetThreadId(thread);
    uint64_t cpu = 0, before = 0;
    if (tid == self || !thread_cpu(thread, &cpu)) continue;
    for (int i = 0; i < g_seen_count; i++) {
      if (g_seen[i].id == tid) before = g_seen[i].cpu;
    }
    if (seen < kThreads) g_next_seen[seen++] = ThreadCpu{tid, cpu};
    if (cpu <= before) continue;
    char name[24];
    snprintf(name, sizeof name, "%s", w32_thread_name_of(tid));
    uintptr_t start = 0;
    if (!*name && w32.NtQueryInformationThread(thread, 9, &start, sizeof start, nullptr) >= 0) {
      const Module* m = find_module(start);
      snprintf(name, sizeof name, "%s", m ? m->name : "other");
    }
    Group& group = add_group(walk, *name ? name : "other");
    group.threads++;
    group.cpu += cpu - before;
  }
  if (thread) w32.CloseHandle(thread);
  memcpy(g_seen, g_next_seen, static_cast<size_t>(seen) * sizeof(ThreadCpu));
  g_seen_count = seen;
  for (int i = 0; i < walk.group_count; i++) {
    both([&](Totals& t) {
      Group& group = add_group(t, walk.groups[i].name);
      group.cpu += walk.groups[i].cpu;
      if (walk.groups[i].threads > group.threads) group.threads = walk.groups[i].threads;
    });
  }
}

void take_frames(int64_t now) {
  FrameLog current;
  current.frames = get(&g_log.frames);
  current.frame_ns = get(&g_log.frame_ns);
  current.present_ns = get(&g_log.present_ns);
  current.pacing_ns = get(&g_log.pacing_ns);
  current.hitches = get(&g_log.hitches);
  current.blocked = get(&g_log.blocked);
  current.idle_ns = get(&g_log.idle_ns);
  for (int b = 0; b < kBuckets; b++) current.histogram[b] = get(&g_log.histogram[b]);
  const int64_t longest = __atomic_exchange_n(&g_longest_ns, 0, __ATOMIC_RELAXED);
  const int64_t longest_present = __atomic_exchange_n(&g_longest_present_ns, 0, __ATOMIC_RELAXED);
  const uint64_t refaults = get(&g_w32_fs_refaults), emulated = get(&g_w32_fs_emulated);
  const uint64_t syscalls = get(&g_w32_syscall_traps);
  const uint64_t isa = g_isa_traps ? static_cast<uint64_t>(__atomic_load_n(g_isa_traps, __ATOMIC_RELAXED)) : 0;
  const uint64_t sleep_spin = get(&g_w32_sleep_spin_ns), futex_spin = get(&g_w32_futex_spin_ns);
  const uint64_t maps_reads = get(&g_w32_maps_reads), maps_ns = get(&g_w32_maps_ns);
  const uint64_t maps_max = __atomic_exchange_n(&g_w32_maps_max_ns, 0, __ATOMIC_RELAXED);
  const uint64_t log_writes = get(&g_w32_log_writes), log_ns = get(&g_w32_log_ns);
  const uint64_t runs_peak = get(&g_w32_runs_peak), runs_dropped = get(&g_w32_runs_dropped);
  const uint64_t turns = get(&g_pump_turns), input = get(&g_pump_input), busy = get(&g_pump_busy_ns);
  const uint64_t moves = get(&g_pump_moves);
  const int64_t longest_turn = __atomic_exchange_n(&g_pump_longest, 0, __ATOMIC_RELAXED);
  const int64_t* objects = __atomic_load_n(&g_jni_objects, __ATOMIC_ACQUIRE);
  const int64_t* locals = __atomic_load_n(&g_jni_locals, __ATOMIC_ACQUIRE);
  both([&](Totals& t) {
    t.frames += current.frames - g_taken.frames;
    t.frame_ns += current.frame_ns - g_taken.frame_ns;
    t.present_ns += current.present_ns - g_taken.present_ns;
    t.pacing_ns += current.pacing_ns - g_taken.pacing_ns;
    t.hitches += current.hitches - g_taken.hitches;
    t.blocked += current.blocked - g_taken.blocked;
    t.idle_ns += static_cast<int64_t>(current.idle_ns - g_taken.idle_ns);
    for (int b = 0; b < kBuckets; b++) t.histogram[b] += current.histogram[b] - g_taken.histogram[b];
    if (longest > t.longest_ns) t.longest_ns = longest;
    if (longest_present > t.longest_present_ns) t.longest_present_ns = longest_present;
    t.fs_refaults += refaults - g_last_refaults;
    t.fs_emulated += emulated - g_last_emulated;
    t.syscall_traps += syscalls - g_last_syscalls;
    t.isa_traps += isa - g_last_isa;
    t.sleep_spin_ns += sleep_spin - g_last_sleep_spin;
    t.futex_spin_ns += futex_spin - g_last_futex_spin;
    t.maps_reads += maps_reads - g_last_maps_reads;
    t.maps_ns += maps_ns - g_last_maps_ns;
    if (maps_max > t.maps_max_ns) t.maps_max_ns = maps_max;
    t.log_writes += log_writes - g_last_log_writes;
    t.log_ns += log_ns - g_last_log_ns;
    t.runs_dropped += runs_dropped - g_last_runs_dropped;
    if (runs_peak > t.runs_peak) t.runs_peak = runs_peak;
    t.pump_turns += turns - g_last_pump_turns;
    t.pump_input += input - g_last_pump_input;
    t.pump_busy_ns += busy - g_last_pump_busy;
    t.pump_moves += moves - g_last_pump_moves;
    if (longest_turn > t.pump_longest) t.pump_longest = longest_turn;
    if (objects) t.jni_objects = get(objects);
    if (locals) t.jni_locals = get(locals);
    t.end_ns = now;
  });
  g_taken = current;
  g_last_refaults = refaults;
  g_last_emulated = emulated;
  g_last_syscalls = syscalls;
  g_last_isa = isa;
  g_last_sleep_spin = sleep_spin;
  g_last_futex_spin = futex_spin;
  g_last_maps_reads = maps_reads;
  g_last_maps_ns = maps_ns;
  g_last_log_writes = log_writes;
  g_last_log_ns = log_ns;
  g_last_runs_dropped = runs_dropped;
  g_last_pump_turns = turns;
  g_last_pump_input = input;
  g_last_pump_busy = busy;
  g_last_pump_moves = moves;
}

double percentile(const Totals& t, double q) {
  const auto want = static_cast<uint64_t>(q * static_cast<double>(t.frames));
  const double longest = static_cast<double>(t.longest_ns) / 1e6;
  uint64_t seen = 0;
  for (int b = 0; b < kBuckets; b++) {
    seen += t.histogram[b];
    if (seen > want) return bucket_ms(b) < longest ? bucket_ms(b) : longest;
  }
  return longest;
}

void clock_text(int64_t ns, bool tenths, char* out, size_t cap) {
  const long long ds = ns > 0 ? ns / 100000000 : 0, s = ds / 10;
  const int used = s >= 3600 ? snprintf(out, cap, "%lld:%02lld:%02lld", s / 3600, s / 60 % 60, s % 60)
                             : snprintf(out, cap, "%lld:%02lld", s / 60, s % 60);
  if (tenths && used > 0 && static_cast<size_t>(used) < cap) snprintf(out + used, cap - used, ".%lld", ds % 10);
}

double share(uint64_t part, uint64_t whole) {
  return whole ? 100.0 * static_cast<double>(part) / static_cast<double>(whole) : 0;
}

double sampled(const Totals& t, int kind) {
  return share(static_cast<uint64_t>(t.kind_ns[kind]), static_cast<uint64_t>(t.sampled_ns));
}

double per_second(uint64_t count, const Totals& t) {
  return t.end_ns > t.begin_ns ? 1e9 * static_cast<double>(count) / static_cast<double>(t.end_ns - t.begin_ns) : 0;
}

double busy_of(const Totals& t) {
  return share(t.busy_cpu, t.busy_clock);
}

double cores_of(const Totals& t) { return share(t.process_cpu, t.process_clock) / 100; }

double others_of(const Totals& t) {
  const double others = g_logical_cpus ? share(t.system_busy, t.system_all) - 100.0 * cores_of(t) / g_logical_cpus -
                                             share(t.children_cpu, t.system_all)
                                       : 0;
  return others > 0 ? others : 0;
}

const char* top_module(uint8_t kind) {
  const Module* best = nullptr;
  for (int i = 0; i < g_module_count; i++) {
    const Module& m = g_modules[i];
    if (m.kind == kind && m.sampled_ns && (!best || m.sampled_ns > best->sampled_ns)) best = &m;
  }
  return best ? best->name : nullptr;
}

void report_frames(const Totals& t, const char* label) {
  char from[24], to[24], left_out[128] = "", time[24];
  clock_text(t.begin_ns - g_start_ns, false, from, sizeof from);
  clock_text(t.end_ns - g_start_ns, false, to, sizeof to);
  int used = 0;
  const auto leave_out = [&](const char* what, int64_t ns) {
    if (ns < 1000 * kMs) return;
    clock_text(ns, false, time, sizeof time);
    used += snprintf(left_out + used, sizeof left_out - static_cast<size_t>(used), ", %s %s", what, time);
  };
  leave_out("minimized", t.hidden_ns);
  leave_out("asleep", t.asleep_ns);
  leave_out("home screen idle", t.idle_ns);
  if (!t.frames) {
    emit("[perf] %s%s-%s no frames%s", label, from, to, left_out);
    return;
  }
  emit("[perf] %s%s-%s fps %.1f, frame ms p50 %.1f p90 %.1f p99 %.1f p99.9 %.1f max %.1f, %llu hitches%s", label, from,
       to, 1e9 * static_cast<double>(t.frames) / static_cast<double>(t.frame_ns), percentile(t, 0.5),
       percentile(t, 0.9), percentile(t, 0.99), percentile(t, 0.999), static_cast<double>(t.longest_ns) / 1e6,
       static_cast<unsigned long long>(t.hitches), left_out);
}

void report_render(const Totals& t) {
  char split[400] = "", blocked[40] = "";
  if (t.sampled_ns > 0) {
    int used = snprintf(split, sizeof split, " busy %.0f%%:", busy_of(t));
    for (int k = 0; k < kKinds && used < static_cast<int>(sizeof split) - 64; k++) {
      const double part = sampled(t, k);
      if (k == bPresent || k == bPacing || (part < 0.5 && k != bRoblox && k != bOurs)) continue;
      const char* module = k == bDriver || k == bOther ? top_module(static_cast<uint8_t>(k)) : nullptr;
      used += snprintf(split + used, sizeof split - static_cast<size_t>(used), " %s %.0f%%%s%s%s", kKindNames[k], part,
                       module ? " (" : "", module ? module : "", module ? ")" : "");
    }
  } else if (!g_sampler_on) {
    snprintf(split, sizeof split, " sampler off");
  }
  if (t.blocked) snprintf(blocked, sizeof blocked, ", %llu over 250 ms", static_cast<unsigned long long>(t.blocked));
  emit("[perf] render thread '%s'%s, present %.0f%% (longest %.1f ms%s), pacing %.0f%%", g_render_name, split,
       share(t.present_ns, t.frame_ns), static_cast<double>(t.longest_present_ns) / 1e6, blocked,
       share(t.pacing_ns, t.frame_ns));
}

int64_t other_work(const Totals& t) {
  int64_t all = 0;
  for (int64_t ns : t.other_ns) all += ns;
  return all;
}

void report_cpu(const Totals& t) {
  char threads[400] = "", speed[32] = "";
  int used = 0;
  bool taken[kGroups] = {};
  uint64_t rest = 0;
  uint32_t rest_threads = 0;
  for (int pick = 0; pick < t.group_count; pick++) {
    int best = -1;
    for (int i = 0; i < t.group_count; i++) {
      if (!taken[i] && (best < 0 || t.groups[i].cpu > t.groups[best].cpu)) best = i;
    }
    taken[best] = true;
    const Group& g = t.groups[best];
    if (pick >= kShownGroups) {
      rest += g.cpu;
      rest_threads += g.threads;
      continue;
    }
    char count[16] = "";
    if (g.threads > 1) snprintf(count, sizeof count, " x%u", g.threads);
    used += snprintf(threads + used, sizeof threads - static_cast<size_t>(used), "%s %s%s %.0f%%", pick ? "," : "",
                     g.name, count, share(g.cpu, t.process_clock));
  }
  if (rest) {
    snprintf(threads + used, sizeof threads - static_cast<size_t>(used), ", %u more %.0f%%", rest_threads,
             share(rest, t.process_clock));
  }
  if (t.speed_probes && t.speed_min < 100) {
    snprintf(speed, sizeof speed, ", speed limit %llu%%", static_cast<unsigned long long>(t.speed_min));
  }
  char work[200] = "";
  const int64_t all = other_work(t);
  used = all ? snprintf(work, sizeof work, " | work on other threads:") : 0;
  for (int k = 0; all && k < kKinds && used < static_cast<int>(sizeof work) - 40; k++) {
    const double part = share(static_cast<uint64_t>(t.other_ns[k]), static_cast<uint64_t>(all));
    if (part < 0.5) continue;
    used += snprintf(work + used, sizeof work - static_cast<size_t>(used), " %s %.0f%%", kKindNames[k], part);
  }
  char children[48] = "";
  if (share(t.children_cpu, t.system_all) >= 0.5) {
    snprintf(children, sizeof children, ", blox7's other processes %.0f%%", share(t.children_cpu, t.system_all));
  }
  emit("[perf] cpu %.2f of %d, whole system %.0f%%, other programs %.0f%%%s%s | threads%s%s", cores_of(t), g_usable_cpus,
       share(t.system_busy, t.system_all), others_of(t), children, speed, threads, work);
}

void report_memory(const Totals& t) {
  char gpu[96] = "gpu n/a", told[64] = "";
  if (t.told_probes) {
    snprintf(told, sizeof told, ", roblox was told %llu MB (min %llu)",
             static_cast<unsigned long long>(t.told_sum / t.told_probes), static_cast<unsigned long long>(t.told_min));
  }
  if (g_adapter_count) {
    snprintf(gpu, sizeof gpu, "gpu %llu of %llu MB, shared %llu MB", static_cast<unsigned long long>(t.gpu_max),
             static_cast<unsigned long long>(t.gpu_budget), static_cast<unsigned long long>(t.shared_max));
  }
  emit("[perf] memory free %llu MB (min %llu)%s, commit %llu of %llu MB, private %llu MB, working set %llu MB, faults "
       "%.0f/s, pc page reads %.0f/s, %s | fs refaults %.0f/s, emulated fs reads %.0f/s, syscall traps %llu, isa "
       "traps %llu, yield loops in sleeps %.2f ms/s and futex waits %.2f ms/s, maps reads %llu (%.0f ms, longest "
       "%.1f ms), log writes %llu (%.0f ms), mapping table peak %llu",
       static_cast<unsigned long long>(t.probes ? t.free_sum / t.probes : 0),
       static_cast<unsigned long long>(t.free_min), told, static_cast<unsigned long long>(t.commit_max),
       static_cast<unsigned long long>(t.commit_limit), static_cast<unsigned long long>(t.private_max),
       static_cast<unsigned long long>(t.working_max), per_second(t.faults, t), per_second(t.page_reads, t), gpu,
       per_second(t.fs_refaults, t), per_second(t.fs_emulated, t), static_cast<unsigned long long>(t.syscall_traps),
       static_cast<unsigned long long>(t.isa_traps), per_second(t.sleep_spin_ns, t) / 1e6,
       per_second(t.futex_spin_ns, t) / 1e6, static_cast<unsigned long long>(t.maps_reads),
       static_cast<double>(t.maps_ns) / 1e6, static_cast<double>(t.maps_max_ns) / 1e6,
       static_cast<unsigned long long>(t.log_writes), static_cast<double>(t.log_ns) / 1e6,
       static_cast<unsigned long long>(t.runs_peak));
  if (t.runs_dropped) {
    emit("[perf] the mapping table was full: %llu mappings were not kept, memory calls on them take the slow path",
         static_cast<unsigned long long>(t.runs_dropped));
  }
}

void report_input(const Totals& t) {
  if (!t.pump_turns && !t.jni_objects) return;
  static const char* const kSteps[] = {"", " (window work)", " (Windows messages)", " (input delivery)",
                                       " (stuck in window work)", " (stuck in Windows messages)",
                                       " (stuck in input delivery)"};
  char jni[96] = "";
  if (t.jni_objects) {
    snprintf(jni, sizeof jni, " | jni objects %lld, largest local frame %lld",
             static_cast<long long>(t.jni_objects), static_cast<long long>(t.jni_locals));
  }
  emit("[perf] input pump %.0f turns/s, %.0f/s with input, taking %.2f ms/s, longest %.1f ms%s, mouse moves %.0f/s%s",
       per_second(t.pump_turns, t), per_second(t.pump_input, t), per_second(t.pump_busy_ns, t) / 1e6,
       static_cast<double>(t.pump_longest >> 3) / 1e6, kSteps[t.pump_longest & 7], per_second(t.pump_moves, t), jni);
}

void report_worst(const Totals& t) {
  if (!t.worst_count) return;
  char line[400];
  int used = snprintf(line, sizeof line, "[perf] longest frames:");
  bool taken[kWorst] = {};
  for (int pick = 0; pick < t.worst_count && used < static_cast<int>(sizeof line) - 96; pick++) {
    int best = -1;
    for (int i = 0; i < t.worst_count; i++) {
      if (!taken[i] && (best < 0 || t.worst[i].frame_ns > t.worst[best].frame_ns)) best = i;
    }
    taken[best] = true;
    const Hitch& h = t.worst[best];
    char at[24];
    clock_text(h.end_ns - g_start_ns, true, at, sizeof at);
    used += snprintf(line + used, sizeof line - static_cast<size_t>(used), "%s %s %.0f ms", pick ? "," : "", at,
                     static_cast<double>(h.frame_ns) / 1e6);
    if (h.present_ns * 4 >= h.frame_ns) {
      used += snprintf(line + used, sizeof line - static_cast<size_t>(used), " present %.0f ms",
                       static_cast<double>(h.present_ns) / 1e6);
    }
    for (int i = 0; i < 2; i++) {
      const int cause = i ? h.second : h.cause;
      if (cause < 0) continue;
      used += snprintf(line + used, sizeof line - static_cast<size_t>(used), " %s %u%%", kKindNames[cause],
                       i ? h.second_pct : h.cause_pct);
    }
  }
  emit("%s", line);
}

void report(const Totals& t, const char* label) {
  report_frames(t, label);
  report_render(t);
  report_cpu(t);
  report_memory(t);
  report_input(t);
  report_worst(t);
}

double refresh_hz() {
  const uint64_t period = get(&g_refresh_ns);
  return period ? 1e9 / static_cast<double>(period) : 0;
}

double frame_cap() {
  double cap = g_limit_display ? refresh_hz() : g_limit;
  if (g_saved > 0 && g_saved < 9999 && (cap <= 0 || g_saved < cap)) cap = g_saved;
  return cap > 0 ? cap : 0;
}

bool at_multiple(double p50_ms, uint64_t period) {
  const double ratio = period ? p50_ms * 1e6 / static_cast<double>(period) : 0;
  const int k = static_cast<int>(ratio + 0.5);
  return k >= 1 && k <= 4 && ratio > 0.96 * k && ratio < 1.04 * k;
}

int refresh_multiple(double p50_ms) {
  const uint64_t window = get(&g_refresh_ns), primary = get(&g_primary_ns);
  if (at_multiple(p50_ms, window) || at_multiple(p50_ms, primary)) return 1;
  const bool one_rate = !primary || (primary > window - window / 100 && primary < window + window / 100);
  return window && one_rate ? 0 : -1;
}

void verdict(const Totals& t) {
  if (!t.frames || t.sampled_ns <= 0) return;
  char text[896];
  int used = 0;
  const auto add = [&](const char* format, double value) {
    if (used >= static_cast<int>(sizeof text) - 128) return;
    if (used) used += snprintf(text + used, sizeof text - static_cast<size_t>(used), "; ");
    used += snprintf(text + used, sizeof text - static_cast<size_t>(used), format, value);
  };
  const double fps = 1e9 * static_cast<double>(t.frames) / static_cast<double>(t.frame_ns);
  const double p50 = percentile(t, 0.5), display = share(t.present_ns + t.pacing_ns, t.frame_ns) + sampled(t, bGpu);
  const double scheduled = sampled(t, bWait);
  const int64_t elsewhere = other_work(t);
  const double ours_elsewhere = share(static_cast<uint64_t>(t.other_ns[bOurs]), static_cast<uint64_t>(elsewhere));
  const bool may_wait_on_ours = ours_elsewhere >= 25 && 10 * t.other_ns[bOurs] >= t.sampled_ns;
  const double cap = frame_cap();
  const bool capped = cap > 0 && fps >= 0.95 * cap && fps <= 1.05 * cap;
  const bool pinned = !capped && fps >= 20 && percentile(t, 0.9) <= 1.1 * p50 && display + scheduled >= 40;
  const int refresh = refresh_multiple(p50);
  if (capped) {
    add("held at the %.0f fps limit", cap);
  } else if (pinned && display >= scheduled) {
    add(refresh > 0    ? "held at about %.0f fps by vsync or the display"
        : refresh == 0 ? "held at about %.0f fps by the gpu, presents wait for it"
                       : "held at about %.0f fps by the gpu or the display",
        1000 / p50);
  } else if (pinned) {
    add(may_wait_on_ours ? "held at about %.0f fps by Roblox's frame cap or by waits on other threads"
                         : "held at about %.0f fps by Roblox's own frame cap or scheduling",
        1000 / p50);
  } else if (display >= 40) {
    add("waiting on the gpu or the display %.0f%% of the time", display);
  }
  if (busy_of(t) >= 85) add("the render thread is busy %.0f%% of the time", busy_of(t));
  if (sampled(t, bRoblox) >= 25) add("Roblox's own code takes %.0f%% of the render thread", sampled(t, bRoblox));
  if (!capped && !pinned && scheduled >= 30) {
    add(may_wait_on_ours ? "the render thread waits on Roblox's frame cap or on other threads %.0f%% of the time"
                         : "the render thread waits on Roblox's own frame cap or scheduling %.0f%% of the time",
        scheduled);
  }
  if (sampled(t, bIo) >= 10) {
    add("file and network i/o Roblox asked for takes %.0f%% of the render thread", sampled(t, bIo));
  }
  if (sampled(t, bDriver) >= 25) add("graphics driver code takes %.0f%% of the render thread", sampled(t, bDriver));
  if (sampled(t, bAngle) >= 10) add("ANGLE and Direct3D take %.0f%% of the render thread", sampled(t, bAngle));
  if (sampled(t, bReady) >= 10) add("the render thread waited for a cpu %.0f%% of the time", sampled(t, bReady));
  if (share(t.system_busy, t.system_all) >= 90 && others_of(t) >= 25) {
    add("other programs used %.0f%% of the cpu", others_of(t));
  }
  if (share(t.children_cpu, t.system_all) >= 10) {
    add("Blox7's other processes, such as a background update, used %.0f%% of the cpu",
        share(t.children_cpu, t.system_all));
  }
  if (t.speed_probes && t.speed_sum < 90 * t.speed_probes) {
    add("the cpu was held to %.0f%% of its top speed", static_cast<double>(t.speed_sum) / t.speed_probes);
  }
  if (t.probes && (t.free_min < 256 || t.free_min < g_ram_mb / 16)) {
    add("free memory went down to %.0f MB", static_cast<double>(t.free_min));
  }
  if (t.told_probes && t.told_min < t.free_min && (t.told_min < 256 || t.told_min < g_ram_mb / 16)) {
    add("the free memory Roblox was told went down to %.0f MB", static_cast<double>(t.told_min));
  }
  add("Blox7's own code takes %.0f%% of the render thread", sampled(t, bOurs));
  if (elsewhere) add("Blox7's own code takes %.0f%% of the work on the other threads", ours_elsewhere);
  emit("[perf] verdict: %s", text);
}

void frame_cap_text(char* out, size_t size) {
  const char* limit = getenv("BLOX7_FRAME_RATE_LIMIT");
  const char* saved = getenv("BLOX7_ROBLOX_FRAMERATE_CAP");
  g_limit_display = limit && strcmp(limit, "display") == 0;
  g_limit = limit && !g_limit_display ? atof(limit) : 0;
  g_saved = saved ? atof(saved) : 0;
  put(&g_unlimited, g_saved >= 9999);
  const bool unlimited = limit && strcmp(limit, "unlimited") == 0;
  if (frame_cap() > 0) snprintf(out, size, "%.0f", frame_cap());
  else snprintf(out, size, "%s", unlimited ? "none" : g_limit_display ? "display" : "roblox default");
}

void hypervisor(char* out, size_t cap) {
  unsigned a = 0, b = 0, c = 0, d = 0, vendor[4] = {};
  out[0] = 0;
  __cpuid(1, a, b, c, d);
  if (!(c >> 31 & 1)) return;
  __cpuid(0x40000000, a, vendor[0], vendor[1], vendor[2]);
  if (memcmp(vendor, "Microsoft Hv", 12) == 0 && a >= 0x40000003) {
    __cpuid(0x40000003, a, b, c, d);
    if (b & 1) return;
  }
  snprintf(out, cap, ", vm %.12s", reinterpret_cast<const char*>(vendor));
}

void report_system() {
  W32_MEMORYSTATUSEX status{};
  status.length = sizeof status;
  w32.GlobalMemoryStatusEx(&status);
  g_ram_mb = status.total_phys >> 20;
  const uint64_t page_file = status.total_page > status.total_phys ? status.total_page - status.total_phys : 0;
  char os[96] = "Windows ?";
  W32_OSVERSIONINFOW version{};
  version.size = sizeof version;
  if (w32.RtlGetVersion(&version) >= 0) {
    char service[64] = "";
    if (w32_utf16_to_utf8(version.service, service, sizeof service) < 0) service[0] = 0;
    snprintf(os, sizeof os, "Windows %lu.%lu.%lu%s%s", static_cast<unsigned long>(version.major),
             static_cast<unsigned long>(version.minor), static_cast<unsigned long>(version.build), *service ? " " : "",
             service);
  }
  unsigned brand[13] = {}, top = 0, unused;
  __cpuid(0x80000000, top, unused, unused, unused);
  for (unsigned i = 0; top >= 0x80000004 && i < 3; i++) {
    __cpuid(0x80000002 + i, brand[i * 4], brand[i * 4 + 1], brand[i * 4 + 2], brand[i * 4 + 3]);
  }
  const char* cpu = reinterpret_cast<const char*>(brand);
  while (*cpu == ' ') cpu++;
  char vm[32];
  hypervisor(vm, sizeof vm);
  int cores = 0, threads = 0;
  W32_LOGICAL_PROCESSOR_INFORMATION list[256];
  DWORD bytes = sizeof list;
  if (w32.GetLogicalProcessorInformation(list, &bytes)) {
    for (DWORD i = 0; i < bytes / sizeof list[0]; i++) {
      if (list[i].relationship != W32_RELATION_PROCESSOR_CORE) continue;
      cores++;
      threads += __builtin_popcountll(list[i].mask);
    }
  }
  char power[48] = "";
  uint8_t battery[12] = {};
  if (w32.GetSystemPowerStatus(battery) && battery[1] != 128 && battery[1] != 255) {
    if (battery[0] == 1) snprintf(power, sizeof power, ", on mains");
    else snprintf(power, sizeof power, ", on battery %u%%%s", battery[2], battery[3] & 1 ? " saver on" : "");
  }
  DWORD coarse = 0, fine = 0, current = 0;
  const bool timer = w32.NtQueryTimerResolution(&coarse, &fine, &current) >= 0;
  int64_t qpc = 0;
  w32.QueryPerformanceFrequency(&qpc);
  const int64_t clock_begin = w32_monotonic_ns();
  for (int i = 0; i < 1000; i++) w32_monotonic_ns();
  const int64_t clock_ns = (w32_monotonic_ns() - clock_begin) / 1001;
  const bool has_mode = w32_boot->size >= sizeof(struct w32boot);
  const volatile uint32_t* nt = reinterpret_cast<const volatile uint32_t*>(uintptr_t{W32BOOT_NT_VERSION});
  const char* fs = "trap";
  if (g_w32_fs_modern) fs = "wrfsbase";
  else if (has_mode && w32_boot->fs_mode == W32BOOT_FS_GS) fs = "gs";
  else if (!(has_mode && w32_boot->fs_mode == W32BOOT_FS_TRAP) && W32BOOT_BEFORE_WINDOWS_8(nt)) fs = "region";
  const char* backend = getenv("BLOX7_GRAPHICS_BACKEND");
  char renderer[96];
  snprintf(renderer, sizeof renderer, "%s", backend ? backend : "?");
  if (module_handle(u"libGLESv2.dll")) {
    const char* mode = getenv("BLOX7_ANGLE");
    snprintf(renderer, sizeof renderer, "angle%s", mode && strcmp(mode, "warp") == 0 ? " warp" : "");
  }
  char cap[24];
  frame_cap_text(cap, sizeof cap);
  const char* vsync = getenv("BLOX7_VSYNC");
  char usable[24] = "";
  if (g_usable_cpus < g_logical_cpus) snprintf(usable, sizeof usable, ", %d usable", g_usable_cpus);
  emit("[perf] system: %s, %s%s, %d cores %d threads%s, RAM %llu MB, page file %llu MB%s, timer %.1f ms, qpc %.3g MHz, "
       "clock %lld ns, fs %s | renderer %s, frame cap %s, vsync %s",
       os, *cpu ? cpu : "cpu ?", vm, cores, threads ? threads : g_logical_cpus, usable,
       static_cast<unsigned long long>(g_ram_mb), static_cast<unsigned long long>(page_file >> 20), power,
       timer ? current / 10000.0 : 0.0, static_cast<double>(qpc) / 1e6, static_cast<long long>(clock_ns), fs,
       renderer, cap, vsync ? vsync : "auto");
  if (!g_state_at) emit("[perf] no thread slot for the render thread's state");
}

int64_t next_tick(bool fast) {
  const int64_t tick = fast ? kHitchTickNs : kTickNs;
  return tick * 3 / 4 + static_cast<int64_t>(next_random() % static_cast<uint64_t>(tick / 2));
}

void off_tick(int64_t period) {
  if (period <= 0) return;
  const int64_t until = w32_monotonic_ns() + static_cast<int64_t>(next_random() % static_cast<uint64_t>(period));
  while (w32_monotonic_ns() < until) _mm_pause();
}

bool wait_until(HANDLE timer, int64_t due) {
  const int64_t left = due - w32_monotonic_ns();
  const int64_t when = -((left + 99) / 100);
  HANDLE both[2] = {g_wake, timer};
  if (left > 0 && timer && w32.SetWaitableTimer(timer, &when, 0, nullptr, nullptr, 0)) {
    w32.WaitForMultipleObjects(2, both, 0, 0xffffffff);
  } else if (left > 0) {
    w32.WaitForSingleObject(g_wake, static_cast<DWORD>((left + kMs - 1) / kMs));
  }
  return __atomic_load_n(&g_finish, __ATOMIC_ACQUIRE);
}

DWORD WINAPI reporter(void*) {
  __w32_attach_thread();
  w32.SetThreadPriority(w32.GetCurrentThread(), kTimeCritical);
  uint8_t info[0x50];
  g_thread_states = w32.NtQueryInformationThread(w32.GetCurrentThread(), 40, info, sizeof info, nullptr) >= 0;
  init_api();
  report_system();
  open_adapters();
  load_modules();
  probe();
  walk_threads();
  list_others();
  int64_t now = w32_monotonic_ns();
  take_frames(now);
  g_start_ns = now;
  g_interval = Totals{};
  g_session = Totals{};
  g_interval.begin_ns = g_session.begin_ns = now;
  const uint64_t clock_begin = cpu_clock();
  const HANDLE timer = w32_hires_timer();
  const int64_t period = g_usable_cpus < 3 ? 0 : kMs;
  int64_t next_sample = now + next_tick(false), next_probe = now + kProbeNs, next_report = now + kFirstReportNs;
  int64_t hidden_since = 0, next_list = now + kListNs;
  bool was_fast = false, was_in_game = get(&g_in_game);
  for (;;) {
    const int64_t beat = __atomic_load_n(&g_last_ns, __ATOMIC_ACQUIRE);
    const int64_t average = get(&g_average_ns);
    const int64_t slow = 3 * average / 2 > kHitchFloorNs / 2 ? 3 * average / 2 : kHitchFloorNs / 2;
    const bool watch = beat && !get(&g_hidden) && w32_monotonic_ns() - beat < slow;
    if (wait_until(timer, watch && beat + slow < next_sample ? beat + slow : next_sample)) break;
    now = w32_monotonic_ns();
    const int64_t offset = awake_offset(now), slept = offset - g_awake_offset;
    if (slept > kSleptNs) {
      both([&](Totals& t) { t.asleep_ns += slept; });
      __atomic_add_fetch(&g_shown_epoch, 1, __ATOMIC_RELEASE);
      g_busy_clock = g_last_process_clock = g_last_all = 0;
      g_last_sample_ns = 0;
      if (hidden_since) hidden_since += slept;
    }
    __atomic_store_n(&g_awake_offset, offset, __ATOMIC_RELEASE);
    const bool hidden = get(&g_hidden), quiet = hidden || get(&g_idle);
    if (quiet) {
      g_busy_clock = 0;
      g_last_sample_ns = 0;
    }
    if (hidden && !hidden_since) {
      hidden_since = now;
    } else if (!hidden && hidden_since) {
      both([&](Totals& t) { t.hidden_ns += now - hidden_since; });
      hidden_since = 0;
    }
    if (const int64_t blocked = __atomic_exchange_n(&g_blocked_ns, 0, __ATOMIC_RELAXED)) {
      if (!g_said_blocked) {
        emit("[perf] one present call held the render thread %.0f ms", static_cast<double>(blocked) / 1e6);
      }
      g_said_blocked = true;
    }
    load_modules();
    take_hitches();
    const int64_t current = __atomic_load_n(&g_last_ns, __ATOMIC_ACQUIRE);
    const bool fast = current && !quiet && now - current >= slow && now - current < slow + kFastSamplingNs;
    if (fast && !was_fast) next_sample = now;
    was_fast = fast;
    if (now >= next_sample) {
      if (!quiet && !fast) off_tick(period);
      const int64_t at = fast ? now : w32_monotonic_ns();
      bool waiting = false;
      const Other* other = quiet || fast ? nullptr : pick_other(&waiting);
      const bool other_first = g_thread_states && g_usable_cpus > 1;
      if (other_first) sample_other(at, other, waiting);
      if (!quiet) sample(at);
      if (!other_first) sample_other(at, other, waiting);
      next_sample += next_tick(fast);
      if (next_sample <= now) next_sample = now + next_tick(fast);
    }
    if (now >= next_probe) {
      probe();
      next_probe = now + kProbeNs;
    }
    if (now >= next_list) {
      list_others();
      next_list = now + kListNs;
    }
    const bool in_game = get(&g_in_game), changed = in_game != was_in_game;
    was_in_game = in_game;
    if (now < next_report && !(changed && now - g_interval.begin_ns >= kShortestTailNs)) continue;
    if (hidden_since) {
      both([&](Totals& t) { t.hidden_ns += now - hidden_since; });
      hidden_since = now;
    }
    take_frames(now);
    walk_threads();
    report(g_interval, "");
    g_interval = Totals{};
    g_interval.begin_ns = now;
    g_said_blocked = false;
    if (!g_dll_cookie) __atomic_store_n(&g_dlls_changed, true, __ATOMIC_RELEASE);
    next_report = now + kReportNs;
  }
  now = w32_monotonic_ns();
  if (hidden_since) both([&](Totals& t) { t.hidden_ns += now - hidden_since; });
  probe();
  take_hitches();
  take_frames(now);
  walk_threads();
  if (g_session.begin_ns != g_interval.begin_ns && now - g_interval.begin_ns >= kShortestTailNs) report(g_interval, "");
  report(g_session, "session ");
  verdict(g_session);
  uint64_t spent = 0;
  if (g_samples && cpu_clock() > clock_begin && thread_cpu(w32.GetCurrentThread(), &spent)) {
    const double ns = static_cast<double>(spent) * static_cast<double>(w32_monotonic_ns() - g_start_ns) /
                      static_cast<double>(cpu_clock() - clock_begin);
    emit("[perf] sampler: %llu samples, %.1f us of cpu each", static_cast<unsigned long long>(g_samples),
         ns / 1e3 / static_cast<double>(g_samples));
  }
  close_adapters();
  for (int i = 0; i < g_other_count; i++) w32.CloseHandle(g_others[i].handle);
  if (timer) w32.CloseHandle(timer);
  w32.SetEvent(g_done);
  return 0;
}

}  // namespace

void w32_perf_start() {
  void* kernel32 = w32_boot->GetModuleHandleW(reinterpret_cast<const uint16_t*>(u"kernel32.dll"));
  resolve(kernel32, "QueryUnbiasedInterruptTime", &g_unbiased);
  g_awake_offset = awake_offset(w32_monotonic_ns());
  const DWORD state = w32.TlsAlloc(), frame = w32.TlsAlloc();
  if (state >= 64 || frame >= 64) return;
  g_state_at = W32BOOT_TEB_TLS_SLOTS + state * sizeof(void*);
  g_frame_at = W32BOOT_TEB_TLS_SLOTS + frame * sizeof(void*);
}

__attribute__((noinline)) void w32_perf_wait(bool on, bool io) {
  if (!g_state_at) return;
  uint64_t* state = own_slot(g_state_at);
  uint64_t value = *state;
  if (on && !(value & kDepth)) {
    put(own_slot(g_frame_at), *static_cast<uint64_t*>(__builtin_frame_address(0)));
    if (io) value |= kIo;
  }
  value += on ? kWaitStep : 0 - kWaitStep;
  __atomic_store_n(state, value & kDepth ? value : value & ~kIo, __ATOMIC_RELEASE);
}

void w32_perf_frame() {
  const int64_t now = w32_monotonic_ns();
  const int64_t present = g_present_begin_ns ? now - g_present_begin_ns : 0;
  const int64_t pacing = g_frame_pacing_ns;
  const int64_t last = g_last_ns;
  g_present_begin_ns = 0;
  g_frame_pacing_ns = 0;
  set_phase(kRun);
  if (present > kBlockedNs) {
    put(&g_log.blocked, g_log.blocked + 1);
    if (present > get(&g_blocked_ns)) put(&g_blocked_ns, present);
  }
  const bool slept = last && now - last > kSleptNs &&
                     awake_offset(now) - __atomic_load_n(&g_awake_offset, __ATOMIC_ACQUIRE) > kSleptNs;
  const uint32_t epoch = __atomic_load_n(&g_shown_epoch, __ATOMIC_ACQUIRE);
  const int64_t frame = now - last;
  const bool counts = last && !slept && epoch == g_frame_epoch && !get(&g_hidden);
  const bool idle = counts && !get(&g_in_game) && present < kHitchFloorNs && frame <= kIdleFrameEndNs &&
                    (frame >= kIdleFrameNs || (g_idle && frame > kHitchFloorNs));
  put(&g_idle, idle);
  if (idle) put(&g_log.idle_ns, g_log.idle_ns + static_cast<uint64_t>(frame));
  else if (counts) note_frame(now, frame, present, pacing);
  g_frame_epoch = epoch;
  if (last) put(&g_pace_ns, g_pace_ns + (frame - g_pace_ns) / (frame < g_pace_ns ? 4 : 32));
  __atomic_store_n(&g_last_ns, now, __ATOMIC_RELEASE);
  if (!get(&g_started) && !__atomic_exchange_n(&g_started, true, __ATOMIC_ACQ_REL)) start_reporter();
}

int64_t w32_unlimited_frame_ns() {
  if (!get(&g_unlimited)) return 0;
  const int64_t pace = get(&g_pace_ns), since = w32_monotonic_ns() - get(&g_last_ns);
  return since > pace ? since : pace;
}

extern "C" __attribute__((visibility("default"))) void __w32_present_begin() {
  g_present_begin_ns = w32_monotonic_ns();
  set_phase(kPresent);
}

extern "C" __attribute__((visibility("default"))) void __w32_present_pacing(int on) {
  const int64_t now = w32_monotonic_ns();
  if (on) {
    g_pacing_begin_ns = now;
    set_phase(kPacing);
    return;
  }
  if (g_pacing_begin_ns) g_frame_pacing_ns += now - g_pacing_begin_ns;
  g_pacing_begin_ns = 0;
  set_phase(kRun);
}

extern "C" __attribute__((visibility("default"))) void __w32_perf_refresh(uint64_t period_ns, uint64_t primary_ns) {
  put(&g_refresh_ns, period_ns);
  put(&g_primary_ns, primary_ns);
}

extern "C" __attribute__((visibility("default"))) void __w32_perf_shown(int shown) {
  if (get(&g_hidden) == !shown) return;
  put(&g_hidden, !shown);
  __atomic_add_fetch(&g_shown_epoch, 1, __ATOMIC_RELEASE);
}

extern "C" __attribute__((visibility("default"))) void __w32_perf_in_game(int on) { put(&g_in_game, on != 0); }

extern "C" __attribute__((visibility("default"))) void __w32_perf_pump(int64_t ns, int events, int moves, int step) {
  put(&g_pump_turns, g_pump_turns + 1);
  if (events) put(&g_pump_input, g_pump_input + 1);
  put(&g_pump_busy_ns, g_pump_busy_ns + static_cast<uint64_t>(ns));
  put(&g_pump_moves, g_pump_moves + static_cast<uint64_t>(moves));
  const int64_t longest = ns << 3 | (step >= 0 && step < 6 ? step + 1 : 0);
  if (longest > get(&g_pump_longest)) put(&g_pump_longest, longest);
}

extern "C" __attribute__((visibility("default"))) uint64_t __w32_perf_thread_cycles() {
  uint64_t cycles = 0;
  return g_w32_invariant_tsc && w32.QueryThreadCycleTime(w32.GetCurrentThread(), &cycles) ? cycles : 0;
}

extern "C" __attribute__((visibility("default"))) void __w32_perf_jni(const int64_t* objects, const int64_t* locals) {
  __atomic_store_n(&g_jni_locals, locals, __ATOMIC_RELEASE);
  __atomic_store_n(&g_jni_objects, objects, __ATOMIC_RELEASE);
}

extern "C" __attribute__((visibility("default"))) void __w32_perf_finish() {
  HANDLE done = __atomic_load_n(&g_done, __ATOMIC_ACQUIRE);
  if (!done) return;
  __atomic_store_n(&g_finish, true, __ATOMIC_RELEASE);
  w32.SetEvent(g_wake);
  w32.WaitForSingleObject(done, kFinishWaitMs);
}
