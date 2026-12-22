#include <errno.h>
#include <linux/sched.h>
#include <sched.h>
#include <string.h>

#include "pthread_internal.h"
#include "w32_exception.h"
#include "w32_kernel.h"
#include "w32_syscalls.h"

extern "C" void w32_run_on_stack(void* stack_top, void (*fn)(void*, void*), void* a, void* b, void** saved_rsp);
extern "C" __noreturn void w32_leave_stack(void* saved_rsp, void (*fn)(void*, void*, size_t), void* a, void* b,
                                           size_t c);
extern "C" const uint8_t w32_covered_syscall[], w32_covered_syscall_end[];
extern "C" __LIBC_HIDDEN__ void __start_thread(int (*fn)(void*), void* arg);
extern "C" uintptr_t __stack_chk_guard;

namespace {

constexpr DWORD MEM_COMMIT = 0x1000;
constexpr DWORD MEM_RESERVE = 0x2000;
constexpr DWORD PAGE_READWRITE = 0x04;
constexpr DWORD PAGE_EXECUTE_READ = 0x20;
constexpr DWORD PAGE_EXECUTE_WRITECOPY = 0x80;
constexpr DWORD CREATE_SUSPENDED = 0x4;
constexpr size_t kWindowsStack = 256 * 1024;

struct W32Thread {
  void* windows_rsp;
  int* child_tid;
  void* stack_base;
  void* stack_limit;
  void* stack_end;
  char comm[16];
};

struct Start {
  int (*fn)(void*);
  void* arg;
  void* tls;
  int* child_tid;
  uint32_t flags;
  char comm[16];
};

DWORD g_thread_slot;
DWORD g_main_thread_id;
constexpr char kAndroidProcessName[] = "com.roblox.client";
char g_main_comm[16];
char g_host_comm[16];

inline void** teb() {
  void** t;
  __asm__("mov %%gs:0x30, %0" : "=r"(t));
  return t;
}

constexpr size_t kTlsSlots = 0x1480 / sizeof(void*);
constexpr size_t kStackEnd = 0x1478 / sizeof(void*);
constexpr size_t kStackGuarantee = 0x1748;
constexpr size_t kFsBlock = 256;
constexpr size_t kFsChunk = 64 * 1024;

static_assert(kTlsSlots * sizeof(void*) == W32BOOT_TEB_TLS_SLOTS && W32_TLS_SLOT == W32BOOT_TLS_SLOT);
static_assert(TLS_SLOT_SELF * sizeof(void*) == W32BOOT_FS_SELF);
static_assert(TLS_SLOT_THREAD_ID * sizeof(void*) == W32BOOT_FS_THREAD_ID);
static_assert(TLS_SLOT_STACK_GUARD * sizeof(void*) == W32BOOT_FS_STACK_GUARD);

DWORD g_fs_block_slot, g_fs_rip_slot, g_fs_save_slot;
bool g_fs_region, g_fs_gs;
const uint8_t* g_fs_rearm;
W32_SRWLOCK g_fs_lock;
uintptr_t* g_fs_free;

inline uintptr_t read_fs_base() {
  uintptr_t value;
  __asm__ volatile(".byte 0xf3, 0x48, 0x0f, 0xae, 0xc0" : "=a"(value));
  return value;
}

inline void write_fs_base(uintptr_t value) {
  __asm__ volatile(".byte 0xf3, 0x48, 0x0f, 0xae, 0xd0" : : "a"(value) : "memory");
}

uint8_t* put_gs(uint8_t* p, const uint8_t* op, size_t size, DWORD slot) {
  *p++ = 0x65;
  memcpy(p, op, size);
  p += size;
  const uint32_t disp = static_cast<uint32_t>((kTlsSlots + slot) * sizeof(void*));
  memcpy(p, &disp, sizeof disp);
  return p + sizeof disp;
}

// windows wipes %fs on every nap, so the first canary read after faults in here and we just put it back lol
bool init_fs_modern() {
  const uint32_t mode = w32_boot->size >= sizeof(struct w32boot) ? w32_boot->fs_mode : uint32_t{W32BOOT_FS_AUTO};
  g_fs_gs = mode == W32BOOT_FS_GS;
  if (mode != W32BOOT_FS_AUTO) return false;
  const volatile uint32_t* nt = reinterpret_cast<const volatile uint32_t*>(uintptr_t{W32BOOT_NT_VERSION});
  if (W32BOOT_BEFORE_WINDOWS_8(nt)) {
    g_fs_region = true;
    return false;
  }
  if (!w32.IsProcessorFeaturePresent(22)) return false;
  g_fs_block_slot = w32.TlsAlloc();
  g_fs_rip_slot = w32.TlsAlloc();
  g_fs_save_slot = w32.TlsAlloc();
  if (g_fs_block_slot >= 64 || g_fs_rip_slot >= 64 || g_fs_save_slot >= 64) return false;
  auto* code = static_cast<uint8_t*>(w32.VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
  if (!code) return false;
  static const uint8_t store_rax[] = {0x48, 0x89, 0x04, 0x25}, load_rax[] = {0x48, 0x8b, 0x04, 0x25},
                       jump[] = {0xff, 0x24, 0x25}, wrfsbase_rax[] = {0xf3, 0x48, 0x0f, 0xae, 0xd0};
  uint8_t* p = put_gs(code, store_rax, sizeof store_rax, g_fs_save_slot);
  p = put_gs(p, load_rax, sizeof load_rax, g_fs_block_slot);
  memcpy(p, wrfsbase_rax, sizeof wrfsbase_rax);
  p += sizeof wrfsbase_rax;
  p = put_gs(p, load_rax, sizeof load_rax, g_fs_save_slot);
  put_gs(p, jump, sizeof jump, g_fs_rip_slot);
  DWORD old;
  if (!w32.VirtualProtect(code, 4096, PAGE_EXECUTE_READ, &old)) return false;
  w32.FlushInstructionCache(w32.GetCurrentProcess(), code, 4096);
  g_fs_rearm = code;
  return true;
}

uintptr_t* take_fs_block() {
  w32.AcquireSRWLockExclusive(&g_fs_lock);
  uintptr_t* block = g_fs_free;
  if (block) g_fs_free = reinterpret_cast<uintptr_t*>(block[0]);
  w32.ReleaseSRWLockExclusive(&g_fs_lock);
  if (block) return block;
  auto* chunk = static_cast<uint8_t*>(w32.VirtualAlloc(nullptr, kFsChunk, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
  if (!chunk) return nullptr;
  w32.AcquireSRWLockExclusive(&g_fs_lock);
  for (size_t at = kFsBlock; at < kFsChunk; at += kFsBlock) {
    auto* spare = reinterpret_cast<uintptr_t*>(chunk + at);
    spare[0] = reinterpret_cast<uintptr_t>(g_fs_free);
    g_fs_free = spare;
  }
  w32.ReleaseSRWLockExclusive(&g_fs_lock);
  return reinterpret_cast<uintptr_t*>(chunk);
}

void give_fs_block(uintptr_t* block) {
  w32.AcquireSRWLockExclusive(&g_fs_lock);
  block[0] = reinterpret_cast<uintptr_t>(g_fs_free);
  g_fs_free = block;
  w32.ReleaseSRWLockExclusive(&g_fs_lock);
}

bool memory_calls_check_stack() {
  W32_OSVERSIONINFOW version{};
  version.size = sizeof version;
  return w32.RtlGetVersion(&version) >= 0 && version.major == 6 && version.minor == 2 && version.build < 8250;
}

void cover_memory_calls() {
  static const char* const kCalls[] = {"NtAllocateVirtualMemory", "NtProtectVirtualMemory", "NtMapViewOfSection",
                                       "NtQueryInformationProcess", "NtSetInformationThread"};
  constexpr uint64_t kSyscallRet = 0x0000441f0fc3050f, kJumpOverRet = 0xe9c301eb;
  constexpr size_t kStep = 64 * 1024, kReach = size_t{1} << 30;
  auto* ntdll = static_cast<uint8_t*>(w32_boot->GetModuleHandleW(reinterpret_cast<const uint16_t*>(u"ntdll.dll")));
  uint8_t* code = nullptr;
  for (size_t above = kStep; !code && above < kReach; above += kStep)
    code = static_cast<uint8_t*>(w32.VirtualAlloc(ntdll + above, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
  if (!code) return;
  memcpy(code, w32_covered_syscall, static_cast<size_t>(w32_covered_syscall_end - w32_covered_syscall));
  DWORD old;
  if (!w32.VirtualProtect(code, 4096, PAGE_EXECUTE_READ, &old)) return;
  for (const char* name : kCalls) {
    auto* stub = static_cast<uint64_t*>(w32_boot->GetProcAddress(ntdll, name));
    if (!stub || stub[1] != kSyscallRet || !w32.VirtualProtect(stub, 16, PAGE_EXECUTE_WRITECOPY, &old)) continue;
    const auto distance = static_cast<uint32_t>(code - reinterpret_cast<uint8_t*>(stub + 2));
    __atomic_store_n(&stub[1], uint64_t{distance} << 32 | kJumpOverRet, __ATOMIC_SEQ_CST);
    w32.VirtualProtect(stub, 16, old, &old);
  }
  w32.FlushInstructionCache(w32.GetCurrentProcess(), nullptr, 0);
}

}  // namespace

bool g_w32_fs_modern;
uint64_t g_w32_fs_emulated, g_w32_fs_refaults;

uintptr_t w32_fs_rearm_code() { return reinterpret_cast<uintptr_t>(g_fs_rearm); }

void w32_fs_rearm_now() {
  const auto block = reinterpret_cast<uintptr_t>(teb()[kTlsSlots + g_fs_block_slot]);
  if (block && read_fs_base() != block) write_fs_base(block);
}

bool w32_fs_redirect(WinContext* c) {
  if (!g_w32_fs_modern) return false;
  const uint8_t* p = reinterpret_cast<const uint8_t*>(c->rip);
  size_t i = 0;
  bool fs = false;
  for (; i < 6; ++i) {
    const uint8_t b = p[i];
    if (b == 0x64) fs = true;
    else if (b != 0x66 && b != 0x67 && b != 0xf2 && b != 0xf3 && b != 0x2e && b != 0x3e && b != 0x26 && b != 0x36 &&
             b != 0x65)
      break;
  }
  if (!fs) return false;
  if ((p[i] & 0xf0) == 0x40) ++i;
  if (p[i] == 0x0f) i += (p[i + 1] == 0x38 || p[i + 1] == 0x3a) ? 3 : 2;
  else ++i;
  if ((p[i] >> 6) != 0 || (p[i] & 7) != 4 || p[i + 1] != 0x25) return false;
  int32_t disp;
  memcpy(&disp, p + i + 2, sizeof disp);
  if (disp < 0 || static_cast<size_t>(disp) >= kFsBlock) return false;
  void** t = teb();
  if (!t[kTlsSlots + g_fs_block_slot]) w32_thread_attach_fs();
  if (!t[kTlsSlots + g_fs_block_slot]) return false;
  t[kTlsSlots + g_fs_rip_slot] = reinterpret_cast<void*>(c->rip);
  c->rip = reinterpret_cast<uint64_t>(g_fs_rearm);
  __atomic_add_fetch(&g_w32_fs_refaults, 1, __ATOMIC_RELAXED);
  return true;
}

__attribute__((no_stack_protector)) void w32_thread_attach_fs() {
  if (g_fs_gs) {
    void** slots = teb() + kTlsSlots;
    void** tls = __get_tls();
    slots[w32_boot->fs_thread_slot] = tls[TLS_SLOT_THREAD_ID];
    slots[w32_boot->fs_guard_slot] = tls[TLS_SLOT_STACK_GUARD];
    return;
  }
  if (g_w32_fs_modern) {
    void** t = teb();
    auto* block = static_cast<uintptr_t*>(t[kTlsSlots + g_fs_block_slot]);
    if (!block) {
      block = take_fs_block();
      if (!block) return;
      t[kTlsSlots + g_fs_block_slot] = block;
    }
    volatile uintptr_t* slots = block;
    slots[TLS_SLOT_SELF] = reinterpret_cast<uintptr_t>(block);
    slots[TLS_SLOT_THREAD_ID] = reinterpret_cast<uintptr_t>(__get_tls()[TLS_SLOT_THREAD_ID]);
    slots[TLS_SLOT_STACK_GUARD] = __stack_chk_guard;
    write_fs_base(reinterpret_cast<uintptr_t>(block));
    return;
  }
  if (!g_fs_region) return;
  uintptr_t base = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(teb()) + 0x2000);
  if (base >= W32BOOT_FS_REGION_START && base + 4096 <= W32BOOT_FS_REGION_END &&
      w32.VirtualAlloc(reinterpret_cast<void*>(base), 4096, MEM_COMMIT, PAGE_READWRITE)) {
    volatile uintptr_t* slots = reinterpret_cast<volatile uintptr_t*>(base);
    slots[TLS_SLOT_SELF] = base;
    slots[TLS_SLOT_THREAD_ID] = reinterpret_cast<uintptr_t>(__get_tls()[TLS_SLOT_THREAD_ID]);
    slots[TLS_SLOT_STACK_GUARD] = __stack_chk_guard;
    return;
  }
}

static void guard_stack(char* low, const char* high) {
  constexpr size_t kPage = 4096, kLeft = 8 * kPage, kSmallest = 32 * kPage;
  W32_MEMORY_BASIC_INFORMATION m;
  if (!w32.VirtualQuery(low, &m, sizeof m)) return;
  if (m.state != 0x1000 || m.protect != PAGE_READWRITE) low = static_cast<char*>(m.base) + m.region_size;
  if (low >= high || static_cast<size_t>(high - low) < kSmallest) return;
  DWORD old;
  if (!w32.VirtualProtect(low + kLeft + kPage, kPage, PAGE_READWRITE | 0x100, &old)) return;
  teb()[kStackEnd] = low;
  memcpy(reinterpret_cast<char*>(teb()) + kStackGuarantee, &kLeft, sizeof(uint32_t));
}

__attribute__((no_stack_protector)) void w32_init_threads() {
  g_thread_slot = w32.TlsAlloc();
  g_main_thread_id = w32.GetCurrentThreadId();
  // zygote cuts com.roblox.client down to m.roblox.client, so we do too
  constexpr size_t kCommLen = 15;
  const size_t name_len = sizeof(kAndroidProcessName) - 1;
  const size_t comm_len = name_len > kCommLen ? kCommLen : name_len;
  memcpy(g_main_comm, kAndroidProcessName + (name_len - comm_len), comm_len + 1);
  uint16_t cw = 0x37f;
  __asm__ volatile("fldcw %0" : : "m"(cw));
  g_w32_fs_modern = init_fs_modern();
  if (memory_calls_check_stack()) cover_memory_calls();
  if (w32_before_vista()) guard_stack(static_cast<char*>(teb()[kStackEnd]), static_cast<char*>(teb()[1]));
}

long sys_gettid(long, long, long, long, long, long) {
  DWORD id = w32.GetCurrentThreadId();
  return id == g_main_thread_id ? static_cast<long>(w32.GetCurrentProcessId()) : static_cast<long>(id);
}

long sys_getpid(long, long, long, long, long, long) { return static_cast<long>(w32.GetCurrentProcessId()); }
long sys_getppid(long, long, long, long, long, long) { return 1; }

long sys_set_tid_address(long tidptr, long, long, long, long, long) {
  if (W32Thread* self = static_cast<W32Thread*>(w32.TlsGetValue(g_thread_slot))) self->child_tid = reinterpret_cast<int*>(tidptr);
  return sys_gettid(0, 0, 0, 0, 0, 0);
}

// windows priorities are strict and linux nice is a suggestion. fmod asks for nice 19 and starved
namespace {

constexpr int kSchedFifo = 1, kSchedRr = 2, kSchedBatch = 3, kSchedIdle = 5, kResetOnFork = 0x40000000;

int nice_level(int nice) {
  if (nice <= -11) return 2;   // THREAD_PRIORITY_HIGHEST
  if (nice < 0) return 1;      // THREAD_PRIORITY_ABOVE_NORMAL
  return 0;                    // THREAD_PRIORITY_NORMAL
}

int level_nice(int level) {
  return level >= 2 ? -11 : level == 1 ? -1 : 0;
}

struct ThreadNote {
  DWORD id;
  int nice, level;
  char comm[16];
};
constexpr size_t kNotes = 1024;
constexpr DWORD kFreed = ~DWORD{0};
ThreadNote g_notes[kNotes];
W32_SRWLOCK g_notes_lock;

ThreadNote* note_of(DWORD id, bool add) {
  ThreadNote* spare = nullptr;
  for (size_t i = id / 4 % kNotes, probes = 0; probes < kNotes; i = (i + 1) % kNotes, probes++) {
    ThreadNote& note = g_notes[i];
    const DWORD seen = __atomic_load_n(&note.id, __ATOMIC_ACQUIRE);
    if (seen == id) return &note;
    if (!spare && (seen == 0 || seen == kFreed)) spare = &note;
    if (seen == 0) break;
  }
  if (!add || !spare) return nullptr;
  spare->nice = spare->level = 0;
  spare->comm[0] = 0;
  __atomic_store_n(&spare->id, id, __ATOMIC_RELEASE);
  return spare;
}

void forget_thread() {
  w32.AcquireSRWLockExclusive(&g_notes_lock);
  if (ThreadNote* note = note_of(w32.GetCurrentThreadId(), false)) __atomic_store_n(&note->id, kFreed, __ATOMIC_RELEASE);
  w32.ReleaseSRWLockExclusive(&g_notes_lock);
}

DWORD windows_thread_id(long who) {
  if (who == 0) return w32.GetCurrentThreadId();
  if (who == static_cast<long>(w32.GetCurrentProcessId())) return g_main_thread_id;
  return static_cast<DWORD>(who);
}

HANDLE thread_handle(DWORD tid, DWORD access, bool* own) {
  *own = false;
  if (tid == w32.GetCurrentThreadId()) return w32.GetCurrentThread();
  *own = true;
  return w32.OpenThread(access, 0, tid);
}

}  // namespace

long sys_setpriority(long which, long who, long prio, long, long, long) {
  if (which != 0) return 0;
  const int nice = prio < -20 ? -20 : prio > 19 ? 19 : static_cast<int>(prio);
  const DWORD tid = windows_thread_id(who);
  bool own;
  HANDLE h = thread_handle(tid, 0x0020 | 0x0040 /* SET_INFORMATION | QUERY_INFORMATION */, &own);
  if (!h) return -ESRCH;
  const BOOL ok = w32.SetThreadPriority(h, nice_level(nice));
  if (own) w32.CloseHandle(h);
  if (!ok) return -ESRCH;
  w32.AcquireSRWLockExclusive(&g_notes_lock);
  if (ThreadNote* note = note_of(tid, true)) {
    note->nice = nice;
    note->level = nice_level(nice);
  }
  w32.ReleaseSRWLockExclusive(&g_notes_lock);
  w32_debug("sched: thread %lu '%s' nice %d, level %d", static_cast<unsigned long>(tid),
            tid == w32.GetCurrentThreadId() ? w32_thread_comm() : "?", nice, nice_level(nice));
  return 0;
}

long sys_getpriority(long which, long who, long, long, long, long) {
  if (which != 0) return 20;
  const DWORD tid = windows_thread_id(who);
  bool own;
  HANDLE h = thread_handle(tid, 0x0040 /* QUERY_INFORMATION */, &own);
  if (!h) return -ESRCH;
  const int level = w32.GetThreadPriority(h);
  if (own) w32.CloseHandle(h);
  if (level == 0x7fffffff /* THREAD_PRIORITY_ERROR_RETURN */) return -ESRCH;
  int nice = level_nice(level);
  w32.AcquireSRWLockExclusive(&g_notes_lock);
  if (const ThreadNote* note = note_of(tid, false); note && note->level == level) nice = note->nice;
  w32.ReleaseSRWLockExclusive(&g_notes_lock);
  return 20 - nice;
}

long sys_sched_setscheduler(long, long policy_l, long param, long, long, long) {
  const int policy = static_cast<int>(policy_l) & ~kResetOnFork;
  if (policy == kSchedFifo || policy == kSchedRr) return -EPERM;
  if (policy != 0 && policy != kSchedBatch && policy != kSchedIdle) return -EINVAL;
  if (!param || *reinterpret_cast<const int*>(param) != 0) return -EINVAL;
  return 0;
}

long sys_sched_setparam(long, long param, long, long, long, long) {
  if (!param) return -EINVAL;
  return *reinterpret_cast<const int*>(param) == 0 ? 0 : -EINVAL;
}

long sys_sched_get_priority_max(long policy, long, long, long, long, long) {
  if (policy == kSchedFifo || policy == kSchedRr) return 99;
  return policy == 0 || policy == kSchedBatch || policy == kSchedIdle ? 0 : -EINVAL;
}

long sys_sched_get_priority_min(long policy, long, long, long, long, long) {
  if (policy == kSchedFifo || policy == kSchedRr) return 1;
  return policy == 0 || policy == kSchedBatch || policy == kSchedIdle ? 0 : -EINVAL;
}

long sys_sched_yield(long, long, long, long, long, long) {
  if (__builtin_expect(g_w32_stats, 0)) w32_stats_yield(w32_stats_caller());
  w32.SwitchToThread();
  return 0;
}

static void run_thread(void* start_ptr, void*) {
  Start s = *static_cast<Start*>(start_ptr);
  __start_thread(s.fn, s.arg);
}

__attribute__((no_stack_protector)) static DWORD WINAPI thread_entry(void* param) {
  Start* start = static_cast<Start*>(param);
  W32Thread self{};
  self.child_tid = (start->flags & CLONE_CHILD_CLEARTID) ? start->child_tid : nullptr;
  memcpy(self.comm, start->comm, sizeof self.comm);
  w32.TlsSetValue(g_thread_slot, &self);
  w32_note_thread_name(self.comm);
  uint16_t cw = 0x37f;
  __asm__ volatile("fldcw %0" : : "m"(cw));
  if (start->flags & CLONE_SETTLS) __set_tls(start->tls);
  w32_thread_attach_fs();

  void** t = teb();
  self.stack_base = t[1];
  self.stack_limit = t[2];
  self.stack_end = t[kStackEnd];
  pthread_internal_t* thread = static_cast<pthread_internal_t*>(__get_tls()[TLS_SLOT_THREAD_ID]);
  if ((start->flags & CLONE_SETTLS) && thread && thread->attr.stack_base) {
    t[2] = thread->attr.stack_base;
    t[1] = static_cast<char*>(thread->attr.stack_base) + thread->attr.stack_size;
    if (w32_before_vista()) guard_stack(static_cast<char*>(t[2]), static_cast<char*>(t[1]));
  }
  w32_run_on_stack(start, run_thread, start, nullptr, &self.windows_rsp);
  return 0;
}

void w32_note_thread_name(const char* comm) {
  w32.AcquireSRWLockExclusive(&g_notes_lock);
  if (ThreadNote* note = note_of(w32.GetCurrentThreadId(), true)) {
    memcpy(note->comm, comm, 15);
    note->comm[15] = 0;
  }
  w32.ReleaseSRWLockExclusive(&g_notes_lock);
}

const char* w32_thread_name_of(DWORD id) {
  const ThreadNote* note = note_of(id, false);
  if (note && note->comm[0]) return note->comm;
  return id == g_main_thread_id ? g_main_comm : "";
}

char* w32_thread_comm() {
  if (W32Thread* self = static_cast<W32Thread*>(w32.TlsGetValue(g_thread_slot))) return self->comm;
  return w32.GetCurrentThreadId() == g_main_thread_id ? g_main_comm : g_host_comm;
}

const char* w32_process_name() { return kAndroidProcessName; }

const char* w32_process_comm() { return g_main_comm; }

volatile int g_live_threads = 1;

int w32_thread_count() { return __atomic_load_n(&g_live_threads, __ATOMIC_RELAXED); }

extern "C" __LIBC_HIDDEN__ pid_t __bionic_clone(uint32_t flags, void* child_stack, int* parent_tid, void* tls,
                                                int* child_tid, int (*fn)(void*), void* arg) {
  if (!(flags & CLONE_VM) || !(flags & CLONE_THREAD)) {
    errno = ENOSYS;
    return -1;
  }
  uintptr_t top = (reinterpret_cast<uintptr_t>(child_stack) - sizeof(Start)) & ~uintptr_t{15};
  Start* start = reinterpret_cast<Start*>(top);
  *start = Start{fn, arg, tls, child_tid, flags, {}};
  memcpy(start->comm, w32_thread_comm(), sizeof start->comm);
  DWORD id;
  HANDLE h = w32.CreateThread(nullptr, kWindowsStack, thread_entry, start, CREATE_SUSPENDED | 0x10000 /* reservation */, &id);
  if (h == nullptr) {
    const DWORD error = w32.GetLastError();
    w32_mem_refused(kWindowsStack, error);
    errno = w32_errno_from_win32(error) == ENOMEM ? ENOMEM : EAGAIN;
    return -1;
  }
  if (flags & CLONE_PARENT_SETTID) *parent_tid = static_cast<int>(id);
  if (flags & CLONE_CHILD_SETTID) *child_tid = static_cast<int>(id);
  __atomic_add_fetch(&g_live_threads, 1, __ATOMIC_RELAXED);
  w32.ResumeThread(h);
  w32.CloseHandle(h);
  return static_cast<pid_t>(id);
}

static void finish_thread(void* self_ptr, void* unmap_base, size_t unmap_size) {
  W32Thread* self = static_cast<W32Thread*>(self_ptr);
  forget_thread();
  __set_tls(nullptr);
  if (g_w32_fs_modern) {
    void** t = teb();
    if (auto* block = static_cast<uintptr_t*>(t[kTlsSlots + g_fs_block_slot])) {
      t[kTlsSlots + g_fs_block_slot] = nullptr;
      write_fs_base(0);
      give_fs_block(block);
    }
  }
  if (unmap_base) sys_munmap(reinterpret_cast<long>(unmap_base), static_cast<long>(unmap_size), 0, 0, 0, 0);
  if (self && self->child_tid) {
    __atomic_store_n(self->child_tid, 0, __ATOMIC_SEQ_CST);
    w32_futex_wake(self->child_tid, 0x7fffffff);
  }
  if (self) __atomic_sub_fetch(&g_live_threads, 1, __ATOMIC_RELAXED);
  w32.ExitThread(0);
}

static __noreturn void end_thread(void* unmap_base, size_t unmap_size) {
  W32Thread* self = static_cast<W32Thread*>(w32.TlsGetValue(g_thread_slot));
  if (self == nullptr) {
    finish_thread(nullptr, nullptr, 0);
    __builtin_unreachable();
  }
  void** t = teb();
  t[1] = self->stack_base;
  t[2] = self->stack_limit;
  t[kStackEnd] = self->stack_end;
  w32_leave_stack(self->windows_rsp, finish_thread, self, unmap_base, unmap_size);
}

extern "C" __LIBC_HIDDEN__ __noreturn void _exit_with_stack_teardown(void* base, size_t size) {
  end_thread(base, size);
}

long sys_exit(long, long, long, long, long, long) { end_thread(nullptr, 0); }

long sys_exit_group(long status, long, long, long, long, long) {
  if (status != 0) w32_mem_report();
  w32_before_exit(1000);
  w32.ExitProcess(static_cast<DWORD>(status));
  __builtin_unreachable();
}
