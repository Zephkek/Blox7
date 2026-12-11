#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <x86intrin.h>

#include "w32_kernel.h"

extern "C" void* __w32_attach_thread();

namespace {

constexpr int64_t kMs = 1000000;
constexpr int64_t kFirstReportNs = 60000 * kMs, kReportNs = 300000 * kMs, kShortestTailNs = 10000 * kMs;
constexpr int64_t kHitchFloorNs = 25 * kMs, kProbeNs = 1000 * kMs;
constexpr DWORD kTickMs = 50, kFinishWaitMs = 3000;
constexpr int kBuckets = 640, kRing = 64, kWorst = 4;
constexpr int kThreads = 1024, kGroups = 48, kShownGroups = 6, kAdapters = 8, kCpus = 256;
constexpr DWORD kQueryThread = 0x0040 | 0x0800;

struct Hitch {
  int64_t end_ns, frame_ns;
};

struct FrameLog {
  uint64_t frames, frame_ns, hitches;
  uint32_t histogram[kBuckets];
};

int64_t g_last_ns, g_average_ns, g_longest_ns;
uint32_t g_ring_head;
bool g_started, g_finish;
FrameLog g_log;
Hitch g_ring[kRing];
HANDLE g_wake, g_done;

template <typename T>
void put(T* at, T value) {
  __atomic_store_n(at, value, __ATOMIC_RELAXED);
}

template <typename T>
T get(const T* at) {
  return __atomic_load_n(at, __ATOMIC_RELAXED);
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

void note_frame(int64_t now, int64_t frame) {
  put(&g_log.frames, g_log.frames + 1);
  put(&g_log.frame_ns, g_log.frame_ns + static_cast<uint64_t>(frame));
  uint32_t* slot = &g_log.histogram[bucket_of(frame)];
  put(slot, *slot + 1);
  if (frame > get(&g_longest_ns)) put(&g_longest_ns, frame);
  const int64_t average = g_average_ns;
  put(&g_average_ns, average ? average + (frame - average) / 16 : frame);
  if (frame <= kHitchFloorNs || frame <= 2 * average) return;
  put(&g_log.hitches, g_log.hitches + 1);
  g_ring[g_ring_head % kRing] = Hitch{now, frame};
  __atomic_store_n(&g_ring_head, g_ring_head + 1, __ATOMIC_RELEASE);
}

void emit(const char* format, ...) __printflike(1, 2);

void emit(const char* format, ...) {
  char line[640];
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

struct Api {
  int(WINAPI* next_thread)(HANDLE, HANDLE, DWORD, DWORD, DWORD, HANDLE*);
  DWORD(WINAPI* thread_id)(HANDLE);
  BOOL(WINAPI* process_cycles)(HANDLE, uint64_t*);
  BOOL(WINAPI* system_times)(W32_FILETIME*, W32_FILETIME*, W32_FILETIME*);
  int(WINAPI* system_info)(unsigned, void*, unsigned, unsigned*);
  int(WINAPI* power_info)(int, void*, unsigned, void*, unsigned);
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

struct CpuPower {
  uint32_t number, max_mhz, current_mhz, limit_mhz, max_idle, current_idle;
};
static_assert(sizeof(CpuPower) == 24);

struct ThreadCycles {
  DWORD id;
  uint64_t cycles;
};

struct Group {
  char name[24];
  uint32_t threads;
  uint64_t cycles;
};

struct Totals {
  int64_t begin_ns, end_ns;
  uint64_t frames, frame_ns, hitches;
  int64_t longest_ns;
  uint32_t histogram[kBuckets];
  uint64_t process_cycles, process_ticks, system_busy, system_all;
  uint64_t probes, free_sum, free_min, commit_max, commit_limit, private_max, working_max;
  uint64_t gpu_max, gpu_budget, shared_max, faults, page_reads, speed_probes, speed_min;
  Hitch worst[kWorst];
  int worst_count;
  Group groups[kGroups];
  int group_count;
};

Api g_api;
CpuPower g_cpus[kCpus];
ThreadCycles g_seen[kThreads], g_next_seen[kThreads];
int g_seen_count;
uint32_t g_adapters[kAdapters];
int g_adapter_count;
Totals g_interval, g_session;
FrameLog g_taken;
uint32_t g_ring_tail;
int64_t g_start_ns;
int g_logical_cpus;
uint64_t g_last_process_cycles, g_last_process_tsc, g_last_idle, g_last_all, g_last_faults, g_last_reads;

template <typename Fn>
void both(Fn fn) {
  fn(g_interval);
  fn(g_session);
}

template <typename Fn>
void resolve(void* module, const char* name, Fn* fn) {
  *fn = module ? reinterpret_cast<Fn>(w32_boot->GetProcAddress(module, name)) : nullptr;
}

void* module_handle(const char16_t* name) {
  return w32_boot->GetModuleHandleW(reinterpret_cast<const uint16_t*>(name));
}

void* load(const char16_t* name) { return w32_boot->LoadLibraryW(reinterpret_cast<const uint16_t*>(name)); }

void init_api() {
  void* ntdll = module_handle(u"ntdll.dll");
  void* kernel32 = module_handle(u"kernel32.dll");
  void* gdi32 = load(u"gdi32.dll");
  resolve(ntdll, "NtGetNextThread", &g_api.next_thread);
  resolve(kernel32, "GetThreadId", &g_api.thread_id);
  resolve(kernel32, "QueryProcessCycleTime", &g_api.process_cycles);
  resolve(kernel32, "GetSystemTimes", &g_api.system_times);
  resolve(ntdll, "NtQuerySystemInformation", &g_api.system_info);
  resolve(load(u"powrprof.dll"), "CallNtPowerInformation", &g_api.power_info);
  resolve(gdi32, "D3DKMTEnumAdapters2", &g_api.enum_adapters);
  resolve(gdi32, "D3DKMTQueryVideoMemoryInfo", &g_api.video_memory);
  resolve(gdi32, "D3DKMTCloseAdapter", &g_api.close_adapter);
  W32_SYSTEM_INFO si;
  w32.GetSystemInfo(&si);
  g_logical_cpus = static_cast<int>(si.processor_count);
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

void take_hitches() {
  const uint32_t head = __atomic_load_n(&g_ring_head, __ATOMIC_ACQUIRE);
  if (head - g_ring_tail > kRing) g_ring_tail = head - kRing;
  for (; g_ring_tail != head; g_ring_tail++) {
    Hitch h = g_ring[g_ring_tail % kRing];
    both([&](Totals& t) { keep_worst(t, h); });
  }
}

uint64_t filetime(W32_FILETIME t) { return static_cast<uint64_t>(t.hi) << 32 | t.lo; }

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
    t.speed_probes++;
  });
}

void probe() {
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
  if (g_api.system_info && g_api.system_info(2, performance, sizeof performance, nullptr) >= 0) {
    const uint32_t reads = performance[0x54 / 4];
    if (g_last_reads && reads >= g_last_reads) both([&](Totals& t) { t.page_reads += reads - g_last_reads; });
    g_last_reads = reads;
  }
  uint64_t cycles = 0;
  const uint64_t tsc = __rdtsc();
  if (g_api.process_cycles && g_api.process_cycles(w32.GetCurrentProcess(), &cycles)) {
    if (g_last_process_tsc && cycles >= g_last_process_cycles) {
      both([&](Totals& t) {
        t.process_cycles += cycles - g_last_process_cycles;
        t.process_ticks += tsc - g_last_process_tsc;
      });
    }
    g_last_process_cycles = cycles;
    g_last_process_tsc = tsc;
  }
  W32_FILETIME idle, kernel, user;
  if (g_api.system_times && g_api.system_times(&idle, &kernel, &user)) {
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
  probe_speed();
  KmtVideoMemory best{}, best_shared{};
  for (int i = 0; i < g_adapter_count; i++) {
    KmtVideoMemory local{nullptr, g_adapters[i], 0, 0, 0, 0, 0, 0};
    KmtVideoMemory shared{nullptr, g_adapters[i], 1, 0, 0, 0, 0, 0};
    if (g_api.video_memory(&local) < 0 || g_api.video_memory(&shared) < 0) continue;
    if (local.usage > best.usage || (local.usage == best.usage && local.budget > best.budget)) {
      best = local;
      best_shared = shared;
    }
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

void walk_threads() {
  if (!g_api.next_thread || !g_api.thread_id) return;
  Totals walk{};
  const DWORD self = w32.GetCurrentThreadId();
  int seen = 0;
  HANDLE thread = nullptr, next = nullptr;
  while (g_api.next_thread(w32.GetCurrentProcess(), thread, kQueryThread, 0, 0, &next) >= 0) {
    if (thread) w32.CloseHandle(thread);
    thread = next;
    const DWORD tid = g_api.thread_id(thread);
    uint64_t cycles = 0, before = 0;
    if (tid == self || !w32.QueryThreadCycleTime(thread, &cycles)) continue;
    for (int i = 0; i < g_seen_count; i++) {
      if (g_seen[i].id == tid) before = g_seen[i].cycles;
    }
    if (seen < kThreads) g_next_seen[seen++] = ThreadCycles{tid, cycles};
    if (cycles <= before) continue;
    char name[24];
    snprintf(name, sizeof name, "%s", w32_thread_name_of(tid));
    Group& group = add_group(walk, *name ? name : "other");
    group.threads++;
    group.cycles += cycles - before;
  }
  if (thread) w32.CloseHandle(thread);
  memcpy(g_seen, g_next_seen, static_cast<size_t>(seen) * sizeof(ThreadCycles));
  g_seen_count = seen;
  for (int i = 0; i < walk.group_count; i++) {
    both([&](Totals& t) {
      Group& group = add_group(t, walk.groups[i].name);
      group.cycles += walk.groups[i].cycles;
      if (walk.groups[i].threads > group.threads) group.threads = walk.groups[i].threads;
    });
  }
}

void take_frames(int64_t now) {
  FrameLog current;
  current.frames = get(&g_log.frames);
  current.frame_ns = get(&g_log.frame_ns);
  current.hitches = get(&g_log.hitches);
  for (int b = 0; b < kBuckets; b++) current.histogram[b] = get(&g_log.histogram[b]);
  const int64_t longest = __atomic_exchange_n(&g_longest_ns, 0, __ATOMIC_RELAXED);
  both([&](Totals& t) {
    t.frames += current.frames - g_taken.frames;
    t.frame_ns += current.frame_ns - g_taken.frame_ns;
    t.hitches += current.hitches - g_taken.hitches;
    for (int b = 0; b < kBuckets; b++) t.histogram[b] += current.histogram[b] - g_taken.histogram[b];
    if (longest > t.longest_ns) t.longest_ns = longest;
    t.end_ns = now;
  });
  g_taken = current;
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

double per_second(uint64_t count, const Totals& t) {
  return t.end_ns > t.begin_ns ? 1e9 * static_cast<double>(count) / static_cast<double>(t.end_ns - t.begin_ns) : 0;
}

double cores_of(const Totals& t) { return share(t.process_cycles, t.process_ticks) / 100; }

double others_of(const Totals& t) {
  const double others = g_logical_cpus ? share(t.system_busy, t.system_all) - 100.0 * cores_of(t) / g_logical_cpus : 0;
  return others > 0 ? others : 0;
}

void report_frames(const Totals& t, const char* label) {
  char from[24], to[24];
  clock_text(t.begin_ns - g_start_ns, false, from, sizeof from);
  clock_text(t.end_ns - g_start_ns, false, to, sizeof to);
  if (!t.frames) {
    emit("[perf] %s%s-%s no frames", label, from, to);
    return;
  }
  emit("[perf] %s%s-%s fps %.1f, frame ms p50 %.1f p90 %.1f p99 %.1f p99.9 %.1f max %.1f, %llu hitches", label, from,
       to, 1e9 * static_cast<double>(t.frames) / static_cast<double>(t.frame_ns), percentile(t, 0.5),
       percentile(t, 0.9), percentile(t, 0.99), percentile(t, 0.999), static_cast<double>(t.longest_ns) / 1e6,
       static_cast<unsigned long long>(t.hitches));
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
      if (!taken[i] && (best < 0 || t.groups[i].cycles > t.groups[best].cycles)) best = i;
    }
    taken[best] = true;
    const Group& g = t.groups[best];
    if (pick >= kShownGroups) {
      rest += g.cycles;
      rest_threads += g.threads;
      continue;
    }
    char count[16] = "";
    if (g.threads > 1) snprintf(count, sizeof count, " x%u", g.threads);
    used += snprintf(threads + used, sizeof threads - static_cast<size_t>(used), "%s %s%s %.0f%%", pick ? "," : "",
                     g.name, count, share(g.cycles, t.process_ticks));
  }
  if (rest) {
    snprintf(threads + used, sizeof threads - static_cast<size_t>(used), ", %u more %.0f%%", rest_threads,
             share(rest, t.process_ticks));
  }
  if (t.speed_probes && t.speed_min < 100) {
    snprintf(speed, sizeof speed, ", speed limit %llu%%", static_cast<unsigned long long>(t.speed_min));
  }
  emit("[perf] cpu %.2f of %d, whole system %.0f%%, other programs %.0f%%%s | threads%s", cores_of(t), g_logical_cpus,
       share(t.system_busy, t.system_all), others_of(t), speed, threads);
}

void report_memory(const Totals& t) {
  char gpu[96] = "gpu n/a";
  if (g_adapter_count) {
    snprintf(gpu, sizeof gpu, "gpu %llu of %llu MB, shared %llu MB", static_cast<unsigned long long>(t.gpu_max),
             static_cast<unsigned long long>(t.gpu_budget), static_cast<unsigned long long>(t.shared_max));
  }
  emit("[perf] memory free %llu MB (min %llu), commit %llu of %llu MB, private %llu MB, working set %llu MB, faults "
       "%.0f/s, paging %.0f reads/s, %s",
       static_cast<unsigned long long>(t.probes ? t.free_sum / t.probes : 0),
       static_cast<unsigned long long>(t.free_min), static_cast<unsigned long long>(t.commit_max),
       static_cast<unsigned long long>(t.commit_limit), static_cast<unsigned long long>(t.private_max),
       static_cast<unsigned long long>(t.working_max), per_second(t.faults, t), per_second(t.page_reads, t), gpu);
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
  }
  emit("%s", line);
}

void report(const Totals& t, const char* label) {
  report_frames(t, label);
  report_cpu(t);
  report_memory(t);
  report_worst(t);
}

DWORD WINAPI reporter(void*) {
  __w32_attach_thread();
  init_api();
  open_adapters();
  probe();
  walk_threads();
  int64_t now = w32_monotonic_ns();
  take_frames(now);
  g_start_ns = now;
  g_interval = Totals{};
  g_session = Totals{};
  g_interval.begin_ns = g_session.begin_ns = now;
  int64_t next_probe = now + kProbeNs, next_report = now + kFirstReportNs;
  for (;;) {
    if (w32.WaitForSingleObject(g_wake, kTickMs) == 0 && __atomic_load_n(&g_finish, __ATOMIC_ACQUIRE)) break;
    now = w32_monotonic_ns();
    take_hitches();
    if (now >= next_probe) {
      probe();
      next_probe = now + kProbeNs;
    }
    if (now < next_report) continue;
    take_frames(now);
    walk_threads();
    report(g_interval, "");
    g_interval = Totals{};
    g_interval.begin_ns = now;
    next_report = now + kReportNs;
  }
  now = w32_monotonic_ns();
  probe();
  take_hitches();
  take_frames(now);
  walk_threads();
  if (g_session.begin_ns != g_interval.begin_ns && now - g_interval.begin_ns >= kShortestTailNs) report(g_interval, "");
  report(g_session, "session ");
  close_adapters();
  w32.SetEvent(g_done);
  return 0;
}

}  // namespace

void w32_perf_frame() {
  const int64_t now = w32_monotonic_ns();
  const int64_t last = g_last_ns;
  if (last) note_frame(now, now - last);
  __atomic_store_n(&g_last_ns, now, __ATOMIC_RELEASE);
  if (!get(&g_started) && !__atomic_exchange_n(&g_started, true, __ATOMIC_ACQ_REL)) start_reporter();
}

extern "C" __attribute__((visibility("default"))) void __w32_perf_finish() {
  HANDLE done = __atomic_load_n(&g_done, __ATOMIC_ACQUIRE);
  if (!done) return;
  __atomic_store_n(&g_finish, true, __ATOMIC_RELEASE);
  w32.SetEvent(g_wake);
  w32.WaitForSingleObject(done, kFinishWaitMs);
}
