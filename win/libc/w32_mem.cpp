// linux maps 4 KB pages anywhere, windows reserves 64 KB at a time and commits 4 KB inside

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "platform/bionic/tls.h"
#include "w32_fd.h"
#include "w32_kernel.h"
#include "w32_syscalls.h"

namespace {

constexpr DWORD MEM_COMMIT = 0x1000, MEM_RESERVE = 0x2000, MEM_DECOMMIT = 0x4000, MEM_RELEASE = 0x8000;
constexpr DWORD MEM_FREE = 0x10000, MEM_RESET = 0x80000, MEM_PRIVATE = 0x20000, MEM_MAPPED = 0x40000;
constexpr DWORD PAGE_NOACCESS = 0x01, PAGE_READONLY = 0x02, PAGE_READWRITE = 0x04, PAGE_GUARD = 0x100;
constexpr DWORD PAGE_WRITECOPY = 0x08, PAGE_EXECUTE_READ = 0x20, PAGE_EXECUTE_WRITECOPY = 0x80;
constexpr DWORD FILE_MAP_COPY = 0x1, FILE_MAP_WRITE = 0x2, FILE_MAP_READ = 0x4, FILE_MAP_EXECUTE = 0x20;
constexpr DWORD GENERIC_READ = 0x80000000, GENERIC_WRITE = 0x40000000, GENERIC_EXECUTE = 0x20000000;
constexpr DWORD FILE_SHARE_READ = 1, FILE_SHARE_DELETE = 4, FILE_SHARE_ALL = 7, OPEN_EXISTING = 3;
constexpr DWORD FILE_FLAG_BACKUP_SEMANTICS = 0x02000000, VOLUME_NAME_NT = 0x2;
constexpr uintptr_t kPage = 4096, kGranularity = 65536;

DWORD protection(int prot) {
  bool r = prot & PROT_READ, w = prot & PROT_WRITE, x = prot & PROT_EXEC;
  if (x) return w ? 0x40 : (r ? 0x20 : 0x10);
  if (w) return 0x04;
  if (r) return 0x02;
  return PAGE_NOACCESS;
}

int prot_of(DWORD protect) {
  switch (protect & 0xff) {
    case 0x02: return PROT_READ;
    case 0x04: case 0x08: return PROT_READ | PROT_WRITE;
    case 0x10: return PROT_EXEC;
    case 0x20: return PROT_READ | PROT_EXEC;
    case 0x40: case 0x80: return PROT_READ | PROT_WRITE | PROT_EXEC;
    default: return PROT_NONE;
  }
}

uintptr_t page_up(uintptr_t v) { return (v + kPage - 1) & ~(kPage - 1); }

bool region_at(uintptr_t a, W32_MEMORY_BASIC_INFORMATION* m);

template <typename Fn>
bool for_regions(uintptr_t start, uintptr_t end, Fn fn) {
  uintptr_t a = start;
  while (a < end) {
    W32_MEMORY_BASIC_INFORMATION mbi;
    if (!region_at(a, &mbi)) return false;
    uintptr_t rend = reinterpret_cast<uintptr_t>(mbi.base) + mbi.region_size;
    uintptr_t e = rend < end ? rend : end;
    if (!fn(a, e, mbi)) return false;
    a = e;
  }
  return true;
}

uintptr_t allocation_end(void* allocation_base) {
  uintptr_t a = reinterpret_cast<uintptr_t>(allocation_base);
  for (;;) {
    W32_MEMORY_BASIC_INFORMATION mbi;
    if (!w32.VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof(mbi)) || mbi.allocation_base != allocation_base) return a;
    a = reinterpret_cast<uintptr_t>(mbi.base) + mbi.region_size;
  }
}

bool all_free(uintptr_t start, uintptr_t end) {
  return for_regions(start, end, [](uintptr_t, uintptr_t, const W32_MEMORY_BASIC_INFORMATION& m) { return !m.allocation_base; });
}

bool none_free_in(uintptr_t start, uintptr_t end, uintptr_t* allocation) {
  uintptr_t base = 0;
  bool one = true;
  const bool ok = for_regions(start, end, [&](uintptr_t, uintptr_t, const W32_MEMORY_BASIC_INFORMATION& m) {
    const uintptr_t b = reinterpret_cast<uintptr_t>(m.allocation_base);
    if (base == 0) base = b; else if (b != base) one = false;
    return b != 0;
  });
  *allocation = ok && one ? base : 0;
  return ok;
}

// runs of pages we know are committed. VirtualQuery walks page tables and ate a quarter of roblox's workers
struct Run {
  uintptr_t start, end;
  uintptr_t allocation;
  DWORD protect;
  DWORD state;
};
struct Span {
  uintptr_t start, end;
};
constexpr size_t kMaxRuns = 65536;
constexpr uint64_t kForgotten = 256;
Run* g_runs;
size_t g_run_count, g_run_cap;
Span g_forgotten[kForgotten];
uint64_t g_run_generation;
W32_SRWLOCK g_runs_lock;

size_t run_index_locked(uintptr_t a) {
  size_t lo = 0, hi = g_run_count;
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;
    if (g_runs[mid].end <= a) lo = mid + 1;
    else hi = mid;
  }
  return lo;
}

const Run* find_run_locked(uintptr_t start, uintptr_t end) {
  const size_t i = run_index_locked(start);
  return i < g_run_count && g_runs[i].start <= start && end <= g_runs[i].end ? &g_runs[i] : nullptr;
}

bool cached_run(uintptr_t start, uintptr_t end, DWORD* protect) {
  w32.AcquireSRWLockShared(&g_runs_lock);
  const Run* r = find_run_locked(start, end);
  const bool committed = r && r->state == MEM_COMMIT;
  if (committed) *protect = r->protect;
  w32.ReleaseSRWLockShared(&g_runs_lock);
  return committed;
}

bool known_reservation(uintptr_t start, uintptr_t end, uintptr_t* allocation, bool* unmapped) {
  w32.AcquireSRWLockShared(&g_runs_lock);
  const Run* r = find_run_locked(start, end);
  if (r) {
    *allocation = r->allocation;
    *unmapped = r->state == MEM_FREE;
  }
  w32.ReleaseSRWLockShared(&g_runs_lock);
  return r != nullptr;
}

bool region_at(uintptr_t a, W32_MEMORY_BASIC_INFORMATION* m) {
  w32.AcquireSRWLockShared(&g_runs_lock);
  const Run* r = find_run_locked(a, a + 1);
  if (r)
    *m = W32_MEMORY_BASIC_INFORMATION{reinterpret_cast<void*>(a), reinterpret_cast<void*>(r->allocation), 0, 0, r->end - a,
                                      r->state, r->protect, MEM_PRIVATE, 0};
  w32.ReleaseSRWLockShared(&g_runs_lock);
  return r || w32.VirtualQuery(reinterpret_cast<void*>(a), m, sizeof *m);
}

uint64_t run_generation() { return __atomic_load_n(&g_run_generation, __ATOMIC_ACQUIRE); }

bool same_kind(const Run& a, const Run& b) {
  return a.allocation == b.allocation && a.protect == b.protect && a.state == b.state;
}

void drop_runs_locked(size_t from, size_t to) {
  if (from == to) return;
  memmove(g_runs + from, g_runs + to, (g_run_count - to) * sizeof(Run));
  g_run_count -= to - from;
}

void put_run_locked(size_t at, const Run& r) {
  if (g_run_count == g_run_cap) {
    if (g_run_cap == kMaxRuns) {
      __atomic_add_fetch(&g_w32_runs_dropped, 1, __ATOMIC_RELAXED);
      return;
    }
    if (!g_runs) g_runs = static_cast<Run*>(w32.VirtualAlloc(nullptr, kMaxRuns * sizeof(Run), MEM_RESERVE, PAGE_NOACCESS));
    const size_t want = g_run_cap ? g_run_cap * 2 : 1024;
    if (!g_runs || !w32.VirtualAlloc(g_runs, want * sizeof(Run), MEM_COMMIT, PAGE_READWRITE)) {
      __atomic_add_fetch(&g_w32_runs_dropped, 1, __ATOMIC_RELAXED);
      return;
    }
    g_run_cap = want;
  }
  memmove(g_runs + at + 1, g_runs + at, (g_run_count - at) * sizeof(Run));
  g_runs[at] = r;
  g_run_count++;
  if (g_run_count > g_w32_runs_peak) __atomic_store_n(&g_w32_runs_peak, g_run_count, __ATOMIC_RELAXED);
}

void insert_run_locked(const Run& r) {
  if (r.start >= r.end || r.allocation == 0) return;
  const size_t at = run_index_locked(r.start);
  const bool left = at > 0 && g_runs[at - 1].end == r.start && same_kind(g_runs[at - 1], r);
  const bool right = at < g_run_count && g_runs[at].start == r.end && same_kind(g_runs[at], r);
  if (left && right) {
    g_runs[at - 1].end = g_runs[at].end;
    drop_runs_locked(at, at + 1);
  } else if (left) {
    g_runs[at - 1].end = r.end;
  } else if (right) {
    g_runs[at].start = r.start;
  } else {
    put_run_locked(at, r);
  }
}

bool forgotten_since_locked(uintptr_t start, uintptr_t end, uint64_t seen) {
  if (g_run_generation - seen > kForgotten) return true;
  for (uint64_t at = seen; at < g_run_generation; at++)
    if (g_forgotten[at % kForgotten].start < end && start < g_forgotten[at % kForgotten].end) return true;
  return false;
}

void forget_runs_locked(uintptr_t start, uintptr_t end) {
  g_forgotten[g_run_generation % kForgotten] = Span{start, end};
  __atomic_store_n(&g_run_generation, g_run_generation + 1, __ATOMIC_RELEASE);
  size_t first = run_index_locked(start);
  if (first < g_run_count && g_runs[first].start < start) {
    const Run tail{end, g_runs[first].end, g_runs[first].allocation, g_runs[first].protect, g_runs[first].state};
    g_runs[first++].end = start;
    if (tail.start < tail.end) {
      put_run_locked(first, tail);
      return;
    }
  }
  const size_t last = run_index_locked(end);
  if (last < g_run_count && g_runs[last].start < end) g_runs[last].start = end;
  drop_runs_locked(first, last);
}

void remember_run(uintptr_t start, uintptr_t end, uintptr_t allocation, DWORD protect, uint64_t seen) {
  const Run run{start, end, allocation, protect, MEM_COMMIT};
  w32.AcquireSRWLockExclusive(&g_runs_lock);
  const Run* known = find_run_locked(start, end);
  if (!(known && same_kind(*known, run)) && !forgotten_since_locked(start, end, seen)) {
    forget_runs_locked(start, end);
    insert_run_locked(run);
  }
  w32.ReleaseSRWLockExclusive(&g_runs_lock);
}

void set_run(uintptr_t start, uintptr_t end, uintptr_t allocation, DWORD protect, DWORD state) {
  w32.AcquireSRWLockExclusive(&g_runs_lock);
  forget_runs_locked(start, end);
  if (allocation != 0 && (state != MEM_COMMIT || protect != 0))
    insert_run_locked(Run{start, end, allocation, state == MEM_COMMIT ? protect : 0, state});
  w32.ReleaseSRWLockExclusive(&g_runs_lock);
}

void release_if_unmapped(uintptr_t allocation, uintptr_t end) {
  w32.AcquireSRWLockExclusive(&g_runs_lock);
  const Run* r = find_run_locked(allocation, end);
  if (r && r->state == MEM_FREE && r->allocation == allocation) {
    forget_runs_locked(allocation, end);
    w32.VirtualFree(reinterpret_cast<void*>(allocation), 0, MEM_RELEASE);
  }
  w32.ReleaseSRWLockExclusive(&g_runs_lock);
}

struct ForgetRuns {
  uintptr_t start, end;
  ~ForgetRuns() {
    if (end > start) w32_mem_forget_runs(start, end);
  }
};

struct FilePut {
  W32File* f;
  ~FilePut() {
    if (f) w32_file_put(f);
  }
};

bool copy_on_write(uintptr_t start, uintptr_t end, int prot) {
  DWORD old;
  void* p = reinterpret_cast<void*>(start);
  return ((prot & PROT_EXEC) && w32.VirtualProtect(p, end - start, PAGE_EXECUTE_WRITECOPY, &old)) ||
         w32.VirtualProtect(p, end - start, PAGE_WRITECOPY, &old);
}

bool replace_pages(uintptr_t start, uintptr_t end, int prot) {
  size_t len = end - start;
  w32.VirtualFree(reinterpret_cast<void*>(start), len, MEM_DECOMMIT);
  if (prot == PROT_NONE) return true;
  return w32.VirtualAlloc(reinterpret_cast<void*>(start), len, MEM_COMMIT, protection(prot)) != nullptr;
}

long map_fixed(uintptr_t addr, size_t len, int prot, bool replace, uintptr_t* allocation) {
  const uintptr_t end = addr + len, base = addr & ~(kGranularity - 1);
  bool unmapped = false, taken = known_reservation(addr, end, allocation, &unmapped);
  if (!taken && !all_free(addr, end)) {
    if (!none_free_in(addr, end, allocation)) return -ENOMEM;
    taken = true;
  }
  if (taken) {
    if (!replace && !unmapped) return -EEXIST;
    if (replace_pages(addr, end, prot)) return 0;
    const long failed = w32_fail();
    if (!all_free(addr, end)) return failed;
  }
  void* at = reinterpret_cast<void*>(addr);
  if (!w32.VirtualAlloc(reinterpret_cast<void*>(base), end - base, MEM_RESERVE, PAGE_NOACCESS)) return -ENOMEM;
  if (prot != PROT_NONE && !w32.VirtualAlloc(at, len, MEM_COMMIT, protection(prot))) {
    w32.VirtualFree(reinterpret_cast<void*>(base), 0, MEM_RELEASE);
    return -ENOMEM;
  }
  if (base < addr) set_run(base, addr, base, 0, MEM_FREE);
  *allocation = base;
  return 0;
}

constexpr DWORD kNotEnoughMemory = 8, kOutOfMemory = 14, kCommitmentLimit = 1455;
constexpr uint64_t kRefusalMatters = 30000;
constexpr size_t kNothingLeft = 64 << 20;

bool no_memory(DWORD error) {
  return error == kCommitmentLimit || error == kNotEnoughMemory || error == kOutOfMemory;
}

decltype(w32.VirtualAlloc) g_allocate;
uint64_t g_refused_at, g_refused_bytes;

bool refused_lately(uint64_t sane) {
  const uint64_t at = __atomic_load_n(&g_refused_at, __ATOMIC_ACQUIRE);
  return at != 0 && w32.GetTickCount64() - at <= kRefusalMatters &&
         __atomic_load_n(&g_refused_bytes, __ATOMIC_RELAXED) < sane;
}

void* WINAPI allocate(void* at, size_t size, DWORD type, DWORD protect) {
  void* p = g_allocate(at, size, type, protect);
  if (!p && (type & MEM_COMMIT)) w32_mem_refused(size, w32.GetLastError());
  return p;
}

bool commit_or_wait(uintptr_t start, size_t len, DWORD protect) {
  for (DWORD wait = 1;; wait *= 2) {
    if (w32.VirtualAlloc(reinterpret_cast<void*>(start), len, MEM_COMMIT, protect)) return true;
    const DWORD error = w32.GetLastError();
    if (!no_memory(error) || wait > 1024) return false;
    w32.Sleep(wait);
  }
}

[[noreturn]] void out_of_memory() {
  static int told;
  if (__atomic_exchange_n(&told, 1, __ATOMIC_ACQ_REL))
    for (;;) w32.Sleep(0xffffffff);
  w32_fatal("Windows ran out of memory. Close other programs or make the page file bigger, then try again.");
}

void zero_pages(uintptr_t start, uintptr_t end, DWORD protect) {
  w32.VirtualFree(reinterpret_cast<void*>(start), end - start, MEM_DECOMMIT);
  if (!commit_or_wait(start, end - start, protect)) out_of_memory();
}

struct Sections {
  HANDLE(WINAPI* create)(HANDLE, void*, DWORD, DWORD, DWORD, const WCHAR*);
  void*(WINAPI* map)(HANDLE, DWORD, DWORD, DWORD, size_t, void*);
  BOOL(WINAPI* unmap)(const void*);
  BOOL(WINAPI* flush)(const void*, size_t);
  HANDLE(WINAPI* reopen)(HANDLE, DWORD, DWORD, DWORD);
  BOOL(WINAPI* prefetch)(HANDLE, uintptr_t, void*, DWORD);
};
Sections g_sections;
int g_sections_state;

bool sections() {
  const int state = __atomic_load_n(&g_sections_state, __ATOMIC_ACQUIRE);
  if (state) return state > 0;
  void* k = w32_boot->LoadLibraryW(reinterpret_cast<const uint16_t*>(u"kernel32.dll"));
  Sections s{};
  if (k) {
    s.create = reinterpret_cast<decltype(s.create)>(w32_boot->GetProcAddress(k, "CreateFileMappingW"));
    s.map = reinterpret_cast<decltype(s.map)>(w32_boot->GetProcAddress(k, "MapViewOfFileEx"));
    s.unmap = reinterpret_cast<decltype(s.unmap)>(w32_boot->GetProcAddress(k, "UnmapViewOfFile"));
    s.flush = reinterpret_cast<decltype(s.flush)>(w32_boot->GetProcAddress(k, "FlushViewOfFile"));
    s.reopen = reinterpret_cast<decltype(s.reopen)>(w32_boot->GetProcAddress(k, "ReOpenFile"));
    s.prefetch = reinterpret_cast<decltype(s.prefetch)>(w32_boot->GetProcAddress(k, "PrefetchVirtualMemory"));
  }
  const bool ok = s.create && s.map && s.unmap && s.flush && s.reopen;
  if (ok) g_sections = s;
  __atomic_store_n(&g_sections_state, ok ? 1 : -1, __ATOMIC_RELEASE);
  return ok;
}

// nothing under g_views_lock may malloc, scudo mmaps while holding its own locks (deadlocked once, fun)
enum : uint8_t { kCopy, kView, kSharedCopy };
struct FileView {
  uintptr_t start, end;
  uint64_t offset;
  uint64_t id;
  uint64_t dev, inode;
  uintptr_t base;
  size_t size;
  HANDLE file;
  uint64_t* hashes;
  uint8_t kind;
  bool writable;
  char path[430];
};
constexpr size_t kMaxViews = 16384;
FileView* g_views;
size_t g_view_count, g_view_cap;
uint64_t g_view_ids;
int g_shared_copies, g_view_pieces;
W32_SRWLOCK g_views_lock;
W32_SRWLOCK g_copies_lock;  // taken before g_views_lock

bool reserve_views_locked() {
  if (g_view_count < g_view_cap) return true;
  if (g_view_count >= kMaxViews) return false;
  if (!g_views) {
    g_views = static_cast<FileView*>(w32.VirtualAlloc(nullptr, kMaxViews * sizeof(FileView), MEM_RESERVE, PAGE_NOACCESS));
    if (!g_views) return false;
  }
  size_t want = g_view_cap ? g_view_cap * 2 : 64;
  if (want > kMaxViews) want = kMaxViews;
  if (!w32.VirtualAlloc(g_views, want * sizeof(FileView), MEM_COMMIT, PAGE_READWRITE)) return false;
  g_view_cap = want;
  return true;
}

uint64_t new_view_id() { return __atomic_add_fetch(&g_view_ids, 1, __ATOMIC_RELAXED); }

void identify(FileView& v, HANDLE file) {
  W32_BY_HANDLE_FILE_INFORMATION info;
  if (!w32.GetFileInformationByHandle(file, &info)) return;
  v.dev = info.volume_serial;
  v.inode = (static_cast<uint64_t>(info.index_hi) << 32) | info.index_lo;
}

bool add_view(const FileView& v) {
  w32.AcquireSRWLockExclusive(&g_views_lock);
  const bool ok = reserve_views_locked();
  if (ok) {
    g_views[g_view_count++] = v;
    if (v.kind == kSharedCopy) g_shared_copies++;
    if (v.kind == kView) g_view_pieces++;
  }
  w32.ReleaseSRWLockExclusive(&g_views_lock);
  return ok;
}

bool cut_view_locked(size_t i, uintptr_t start, uintptr_t end) {
  FileView& v = g_views[i];
  if (v.start >= start && v.end <= end) {
    if (v.kind == kSharedCopy) g_shared_copies--;
    if (v.kind == kView) g_view_pieces--;
    g_views[i] = g_views[--g_view_count];
    return false;
  }
  if (v.start < start && v.end > end) {
    if (reserve_views_locked()) {
      FileView& tail = g_views[g_view_count++];
      tail = g_views[i];
      tail.offset += end - tail.start;
      tail.start = end;
      if (tail.kind == kSharedCopy) g_shared_copies++;
      if (tail.kind == kView) g_view_pieces++;
    }
    g_views[i].end = start;
  } else if (v.start < start) {
    v.end = start;
  } else {
    v.offset += end - v.start;
    v.start = end;
  }
  return true;
}

bool last_piece_locked(uint64_t id) {
  for (size_t i = 0; i < g_view_count; i++)
    if (g_views[i].id == id) return false;
  return true;
}

void forget_views(uintptr_t start, uintptr_t end) {
  if (__atomic_load_n(&g_view_count, __ATOMIC_RELAXED) == 0) return;
  w32.AcquireSRWLockExclusive(&g_views_lock);
  for (size_t i = 0; i < g_view_count;) {
    const FileView& v = g_views[i];
    if (v.end <= start || v.start >= end) {
      i++;
      continue;
    }
    const uint64_t id = v.id;
    HANDLE file = v.file;
    uint64_t* hashes = v.hashes;
    if (cut_view_locked(i, start, end)) i++;
    if ((file || hashes) && last_piece_locked(id)) {
      if (file) w32.CloseHandle(file);
      if (hashes) w32.VirtualFree(hashes, 0, MEM_RELEASE);
    }
  }
  w32.ReleaseSRWLockExclusive(&g_views_lock);
}

void remember_view(uintptr_t start, uintptr_t end, uint64_t offset, const char* path, HANDLE file) {
  FileView v{};
  v.start = start;
  v.end = end;
  v.offset = offset;
  v.id = new_view_id();
  identify(v, file);
  v.kind = kCopy;
  snprintf(v.path, sizeof v.path, "%s", path);
  add_view(v);
}

bool overlaps_shared_copy(uintptr_t start, uintptr_t end) {
  if (__atomic_load_n(&g_shared_copies, __ATOMIC_RELAXED) == 0) return false;
  bool found = false;
  w32.AcquireSRWLockShared(&g_views_lock);
  for (size_t i = 0; i < g_view_count && !found; i++)
    found = g_views[i].kind == kSharedCopy && g_views[i].start < end && g_views[i].end > start;
  w32.ReleaseSRWLockShared(&g_views_lock);
  return found;
}

uint64_t page_hash(uintptr_t page) {
  const uint64_t* w = reinterpret_cast<const uint64_t*>(page);
  uint64_t h = 0x9e3779b97f4a7c15ull;
  for (size_t i = 0; i < kPage / 8; i++) {
    h = (h ^ w[i]) * 0xff51afd7ed558ccdull;
    h ^= h >> 32;
  }
  return h;
}

bool write_run(HANDLE file, uint64_t* hashes, uintptr_t base, uint64_t base_offset, uintptr_t start, uintptr_t end,
               uint64_t size) {
  const uint64_t offset = base_offset + (start - base);
  const size_t n = offset + (end - start) > size ? static_cast<size_t>(size - offset) : end - start;
  for (size_t done = 0; done < n;) {
    W32_OVERLAPPED o{};
    o.offset = static_cast<DWORD>(offset + done);
    o.offset_high = static_cast<DWORD>((offset + done) >> 32);
    const DWORD chunk = n - done < (1u << 30) ? static_cast<DWORD>(n - done) : (1u << 30);
    DWORD wrote = 0;
    if (!w32.WriteFile(file, reinterpret_cast<const void*>(start + done), chunk, &wrote, &o) || wrote == 0) return false;
    done += wrote;
  }
  for (uintptr_t p = start; p < end; p += kPage)
    if (base_offset + (p - base) + kPage <= size) hashes[(p - base) / kPage] = page_hash(p);
  return true;
}

__attribute__((noinline)) bool write_back(HANDLE file, uint64_t* hashes, uintptr_t base, uint64_t base_offset, uintptr_t start, uintptr_t end) {
  int64_t size;
  if (!w32.GetFileSizeEx(file, &size)) return false;
  bool ok = true;
  for_regions(start, end, [&](uintptr_t s, uintptr_t e, const W32_MEMORY_BASIC_INFORMATION& m) {
    if (m.state != MEM_COMMIT) return true;
    DWORD old = 0;
    const bool lift = (m.protect & 0xff) == PAGE_NOACCESS || (m.protect & PAGE_GUARD);
    if (lift && !w32.VirtualProtect(reinterpret_cast<void*>(s), e - s, PAGE_READONLY, &old)) return true;
    uintptr_t run = 0;
    for (uintptr_t p = s;; p += kPage) {
      const bool dirty = p < e && base_offset + (p - base) < static_cast<uint64_t>(size) &&
                         page_hash(p) != hashes[(p - base) / kPage];
      if (dirty && !run) run = p;
      if (!dirty && run) {
        ok = write_run(file, hashes, base, base_offset, run, p, static_cast<uint64_t>(size)) && ok;
        run = 0;
      }
      if (p >= e) break;
    }
    if (lift) w32.VirtualProtect(reinterpret_cast<void*>(s), e - s, old, &old);
    return true;
  });
  return ok;
}

long fill_from_handle(HANDLE h, uintptr_t addr, size_t len, uint64_t offset) {
  for (size_t done = 0; done < len;) {
    W32_OVERLAPPED o{};
    o.offset = static_cast<DWORD>(offset + done);
    o.offset_high = static_cast<DWORD>((offset + done) >> 32);
    const DWORD want = len - done < (1u << 30) ? static_cast<DWORD>(len - done) : (1u << 30);
    DWORD got = 0;
    if (!w32.ReadFile(h, reinterpret_cast<void*>(addr + done), want, &got, &o)) {
      if (w32.GetLastError() == W32_ERROR_HANDLE_EOF) break;
      return w32_fail();
    }
    if (got == 0) break;
    done += got;
  }
  return 0;
}

bool cached(const volatile uint8_t* start, size_t bytes) {
  constexpr int kProbes = 64, kSlow = 3;
  int64_t rate = 0, before = 0, after = 0;
  w32.QueryPerformanceFrequency(&rate);
  const int64_t limit = rate * 30 / 1000000;
  int slow = 0;
  for (int i = 0; i < kProbes && slow < kSlow; i++) {
    w32.QueryPerformanceCounter(&before);
    (void)start[(bytes / kProbes * i) & ~(kPage - 1)];
    w32.QueryPerformanceCounter(&after);
    slow += after - before > limit;
  }
  return slow < kSlow;
}

void read_ahead(HANDLE file, void* start, size_t bytes) {
  if (cached(static_cast<const uint8_t*>(start), bytes)) return;
  struct {
    void* start;
    size_t bytes;
  } range{start, bytes};
  if (g_sections.prefetch && g_sections.prefetch(w32.GetCurrentProcess(), 1, &range, 0)) return;
  constexpr size_t kChunk = 1 << 20;
  void* scratch = w32.VirtualAlloc(nullptr, kChunk, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
  for (size_t at = 0; scratch && at < bytes; at += kChunk)
    if (fill_from_handle(file, reinterpret_cast<uintptr_t>(scratch), bytes - at < kChunk ? bytes - at : kChunk, at) < 0) break;
  if (scratch) w32.VirtualFree(scratch, 0, MEM_RELEASE);
}

struct Image {
  uintptr_t start, end;
  HANDLE file;
  uint8_t* both;
  bool rigid;
};
Image g_images[4];
unsigned g_tables_version;
W32_SRWLOCK g_both_lock;
int g_both_images;

struct Rewrite {
  Rewrite() { __atomic_add_fetch(&g_tables_version, 1, __ATOMIC_SEQ_CST); }
  ~Rewrite() { __atomic_add_fetch(&g_tables_version, 1, __ATOMIC_SEQ_CST); }
};

template <typename Fn>
auto settled(Fn read) {
  for (;;) {
    const unsigned version = __atomic_load_n(&g_tables_version, __ATOMIC_SEQ_CST);
    const auto result = read();
    if (!(version & 1) && version == __atomic_load_n(&g_tables_version, __ATOMIC_SEQ_CST)) return result;
    __builtin_ia32_pause();
  }
}

bool on_local_disk(HANDLE file) {
  struct {
    uintptr_t status, information;
  } io{};
  struct {
    DWORD type, characteristics;
  } device{};
  constexpr unsigned kFileFsDeviceInformation = 4;
  constexpr DWORD kRemovableMedia = 0x1, kRemoteDevice = 0x10;
  return w32.NtQueryVolumeInformationFile(file, &io, &device, sizeof device, kFileFsDeviceInformation) >= 0 &&
         !(device.characteristics & (kRemovableMedia | kRemoteDevice));
}

bool can_patch(uint8_t* view) {
  DWORD old;
  return w32.VirtualProtect(view, kPage, PAGE_EXECUTE_WRITECOPY, &old) && w32.VirtualProtect(view, kPage, old, &old);
}

uint8_t* place(HANDLE section, DWORD access, size_t view, size_t span) {
  for (int tries = 0; tries < 64; tries++) {
    auto* room = static_cast<uint8_t*>(w32.VirtualAlloc(nullptr, span, MEM_RESERVE, PAGE_NOACCESS));
    if (!room) break;
    w32.VirtualFree(room, 0, MEM_RELEASE);
    if (!g_sections.map(section, access, 0, 0, view, room)) continue;
    if (w32.VirtualAlloc(room + view, span - view, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)) return room;
    g_sections.unmap(room);
  }
  return nullptr;
}

void displace(uint8_t* base, size_t view) {
  g_sections.unmap(base);
  w32.VirtualFree(base + view, 0, MEM_RELEASE);
}

void touch(const volatile uint8_t* p, size_t bytes) {
  for (size_t at = 0; at < bytes; at += kPage) (void)p[at];
}

void claim(Image* slot, HANDLE file, uint8_t* base, size_t view, bool rigid) {
  Rewrite rewrite;
  slot->file = file;
  slot->both = nullptr;
  __atomic_store_n(&slot->rigid, rigid, __ATOMIC_RELAXED);
  __atomic_store_n(&slot->start, reinterpret_cast<uintptr_t>(base), __ATOMIC_RELAXED);
  __atomic_store_n(&slot->end, reinterpret_cast<uintptr_t>(base) + view, __ATOMIC_RELAXED);
}

void disclaim(Image* slot) {
  Rewrite rewrite;
  __atomic_store_n(&slot->end, 0, __ATOMIC_RELAXED);
}

Image* rigid_at(uintptr_t a) {
  return settled([a]() -> Image* {
    for (Image& i : g_images)
      if (a >= __atomic_load_n(&i.start, __ATOMIC_RELAXED) && a < __atomic_load_n(&i.end, __ATOMIC_RELAXED))
        return __atomic_load_n(&i.rigid, __ATOMIC_RELAXED) ? &i : nullptr;
    return nullptr;
  });
}

bool both_at(const Image* i, uintptr_t a) {
  const size_t page = (a - i->start) / kPage;
  return i->both && (i->both[page / 8] >> (page % 8) & 1);
}

bool writable_turn(uintptr_t start, size_t len) {
  bool any = false;
  DWORD old;
  w32.AcquireSRWLockShared(&g_both_lock);
  for (Image& i : g_images) {
    if (!i.end || !i.both) continue;
    const uintptr_t lo = start > i.start ? start & ~(kPage - 1) : i.start, hi = start + len < i.end ? start + len : i.end;
    for (uintptr_t page = lo; page < hi; page += kPage)
      if (both_at(&i, page) && w32.VirtualProtect(reinterpret_cast<void*>(page), kPage, PAGE_WRITECOPY, &old)) any = true;
  }
  w32.ReleaseSRWLockShared(&g_both_lock);
  return any;
}

bool writable_turn(const W32_WSABUF* list, DWORD count) {
  bool any = false;
  for (DWORD k = 0; k < count; k++) any |= writable_turn(reinterpret_cast<uintptr_t>(list[k].buf), list[k].len);
  return any;
}

constexpr DWORD kNoAccess = 998, kWsaFault = 10014;
constexpr int kTurns = 8;
decltype(w32.ReadFile) g_read_file;
decltype(w32.recv) g_recv;
decltype(w32.WSARecv) g_wsa_recv;
decltype(w32.WSARecvFrom) g_wsa_recv_from;

BOOL WINAPI read_file(HANDLE h, void* buf, DWORD len, DWORD* got, W32_OVERLAPPED* ov) {
  for (int tries = 0;; tries++) {
    if (g_read_file(h, buf, len, got, ov)) return 1;
    if (w32.GetLastError() != kNoAccess) return 0;
    if (tries == kTurns || !writable_turn(reinterpret_cast<uintptr_t>(buf), len)) break;
  }
  w32.SetLastError(kNoAccess);
  return 0;
}

int WINAPI recv_into(SOCKET s, char* buf, int len, int flags) {
  for (int tries = 0;; tries++) {
    const int r = g_recv(s, buf, len, flags);
    if (r >= 0 || static_cast<DWORD>(w32.WSAGetLastError()) != kWsaFault) return r;
    if (tries == kTurns || len <= 0 || !writable_turn(reinterpret_cast<uintptr_t>(buf), static_cast<size_t>(len))) break;
  }
  w32.SetLastError(kWsaFault);
  return -1;
}

int WINAPI wsa_recv(SOCKET s, W32_WSABUF* list, DWORD count, DWORD* got, DWORD* flags, void* ov, void* done) {
  for (int tries = 0;; tries++) {
    const int r = g_wsa_recv(s, list, count, got, flags, ov, done);
    if (r == 0 || static_cast<DWORD>(w32.WSAGetLastError()) != kWsaFault) return r;
    if (tries == kTurns || !writable_turn(list, count)) break;
  }
  w32.SetLastError(kWsaFault);
  return -1;
}

int WINAPI wsa_recv_from(SOCKET s, W32_WSABUF* list, DWORD count, DWORD* got, DWORD* flags, void* from, int* from_len, void* ov,
                         void* done) {
  for (int tries = 0;; tries++) {
    const int r = g_wsa_recv_from(s, list, count, got, flags, from, from_len, ov, done);
    if (r == 0 || static_cast<DWORD>(w32.WSAGetLastError()) != kWsaFault) return r;
    if (tries == kTurns || !writable_turn(list, count)) break;
  }
  w32.SetLastError(kWsaFault);
  return -1;
}

void fill_through_turns() {
  g_read_file = w32.ReadFile;
  g_recv = w32.recv;
  g_wsa_recv = w32.WSARecv;
  g_wsa_recv_from = w32.WSARecvFrom;
  __atomic_store_n(&w32.ReadFile, &read_file, __ATOMIC_RELEASE);
  __atomic_store_n(&w32.recv, &recv_into, __ATOMIC_RELEASE);
  __atomic_store_n(&w32.WSARecv, &wsa_recv, __ATOMIC_RELEASE);
  __atomic_store_n(&w32.WSARecvFrom, &wsa_recv_from, __ATOMIC_RELEASE);
}

long protect_rigid(Image* i, uintptr_t s, uintptr_t e, int prot) {
  const bool both = (prot & PROT_WRITE) && (prot & PROT_EXEC);
  DWORD old;
  w32.AcquireSRWLockExclusive(&g_both_lock);
  if (both && !i->both) {
    i->both = static_cast<uint8_t*>(
        w32.VirtualAlloc(nullptr, ((i->end - i->start) / kPage + 7) / 8, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (i->both && __atomic_add_fetch(&g_both_images, 1, __ATOMIC_RELAXED) == 1) fill_through_turns();
  }
  long result = both && !i->both ? -ENOMEM : 0;
  if (!result &&
      !w32.VirtualProtect(reinterpret_cast<void*>(s), e - s, (prot & PROT_WRITE) ? PAGE_WRITECOPY : protection(prot), &old))
    result = -EACCES;
  for (size_t page = (s - i->start) / kPage; !result && i->both && page < (e - i->start) / kPage; page++) {
    if (both) i->both[page / 8] |= static_cast<uint8_t>(1 << (page % 8));
    else i->both[page / 8] &= static_cast<uint8_t>(~(1 << (page % 8)));
  }
  w32.ReleaseSRWLockExclusive(&g_both_lock);
  return result;
}

struct Turn {
  DWORD thread;
  int rounds;
  uintptr_t rip, page;
  bool wrote;
};
Turn g_turns[64];

bool stuck(bool write, uintptr_t rip, uintptr_t page) {
  const DWORD thread = w32.GetCurrentThreadId();
  Turn& t = g_turns[thread % 64];
  const bool same = t.thread == thread && t.rip == rip && t.page == page;
  if (write) {
    if (!same) t = Turn{thread, 0, rip, page, false};
    t.wrote = true;
    return false;
  }
  if (!same) return false;
  if (!t.wrote) {
    t.rounds = 0;
    return false;
  }
  t.wrote = false;
  return ++t.rounds >= 16;
}

constexpr int kKept = 2048;
Span g_kept[kKept];
int g_kept_count;
uintptr_t g_kept_lo = UINTPTR_MAX, g_kept_hi;

void next_kept(uintptr_t addr, uintptr_t end, uintptr_t* s, uintptr_t* e) {
  if (addr >= __atomic_load_n(&g_kept_hi, __ATOMIC_RELAXED) || end <= __atomic_load_n(&g_kept_lo, __ATOMIC_RELAXED)) return;
  const Span lowest = settled([addr, end, first = Span{*s, *e}] {
    Span found = first;
    const int n = __atomic_load_n(&g_kept_count, __ATOMIC_RELAXED);
    for (int i = 0; i < n; i++) {
      const uintptr_t ks = __atomic_load_n(&g_kept[i].start, __ATOMIC_RELAXED);
      const uintptr_t ke = __atomic_load_n(&g_kept[i].end, __ATOMIC_RELAXED);
      const uintptr_t from = ks > addr ? ks : addr;
      if (ke > addr && ks < end && from < found.start) found = Span{from, ke < end ? ke : end};
    }
    return found;
  });
  *s = lowest.start;
  *e = lowest.end;
}

// GLOBALROOT + the mapped name finds the file even after a rename
constexpr size_t kGlobalRoot = 14;
bool view_file(uintptr_t base, WCHAR* out, size_t cap) {
  memcpy(out, u"\\\\?\\GLOBALROOT", kGlobalRoot * sizeof(WCHAR));
  const DWORD n = w32_mapped_name(base, out + kGlobalRoot, static_cast<DWORD>(cap - kGlobalRoot));
  return n > 0 && n < cap - kGlobalRoot - 1;
}

WCHAR g_trash[W32_PATH_MAX];
size_t g_trash_len;
int g_trash_state;

__attribute__((noinline)) bool in_trash(const WCHAR* nt) {
  int state = __atomic_load_n(&g_trash_state, __ATOMIC_ACQUIRE);
  if (!state) {
    WCHAR win[W32_PATH_MAX];
    DWORD n = 0;
    if (w32_path(AT_FDCWD, "/.deleted", win, W32_PATH_MAX) == 0) {
      HANDLE d = w32.CreateFileW(win, 0, FILE_SHARE_ALL, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
      if (d != INVALID_HANDLE_VALUE) {
        n = w32.GetFinalPathNameByHandleW(d, g_trash, W32_PATH_MAX, VOLUME_NAME_NT);
        w32.CloseHandle(d);
      }
    }
    if (n > 0 && n < W32_PATH_MAX) g_trash_len = n;
    state = n > 0 && n < W32_PATH_MAX ? 1 : -1;
    __atomic_store_n(&g_trash_state, state, __ATOMIC_RELEASE);
  }
  return state > 0 && memcmp(nt, g_trash, g_trash_len * sizeof(WCHAR)) == 0 && nt[g_trash_len] == '\\';
}

__attribute__((noinline)) void unmap_view(uintptr_t base) {
  WCHAR name[W32_PATH_MAX];
  const bool trashed = __atomic_load_n(&g_w32_trashed, __ATOMIC_ACQUIRE) && view_file(base, name, W32_PATH_MAX) &&
                       in_trash(name + kGlobalRoot);
  g_sections.unmap(reinterpret_cast<void*>(base));
  if (trashed) w32.DeleteFileW(name);  // win7 won't delete a mapped file, so unlink left it in the trash
}

// views keep no handle: an open one blocks renames over the file
__attribute__((noinline)) bool sync_view_file(uintptr_t base) {
  WCHAR name[W32_PATH_MAX];
  if (!view_file(base, name, W32_PATH_MAX)) return true;
  HANDLE h = w32.CreateFileW(name, GENERIC_WRITE, FILE_SHARE_ALL, nullptr, OPEN_EXISTING, 0, nullptr);
  if (h == INVALID_HANDLE_VALUE) return true;
  const bool ok = w32.FlushFileBuffers(h);
  w32.CloseHandle(h);
  return ok;
}

long note_shared_copy(HANDLE h, bool writable, const char* path, uintptr_t start, size_t len, uint64_t offset) {
  FileView v{};
  v.start = start;
  v.end = start + len;
  v.offset = offset;
  v.id = new_view_id();
  identify(v, h);
  v.base = start;
  v.size = len;
  v.kind = kSharedCopy;
  snprintf(v.path, sizeof v.path, "%s", path ? path : "");
  if (writable && sections()) {
    // a dup would share the fd's file pointer, which ftruncate moves
    v.file = g_sections.reopen(h, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_ALL, 0);
    if (v.file == INVALID_HANDLE_VALUE) return w32_fail();
    v.hashes = static_cast<uint64_t*>(w32.VirtualAlloc(nullptr, len / kPage * sizeof(uint64_t), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!v.hashes) {
      w32.CloseHandle(v.file);
      return -ENOMEM;
    }
    for (size_t i = 0; i < len / kPage; i++) v.hashes[i] = page_hash(start + i * kPage);
    v.writable = true;
  }
  if (!add_view(v)) {
    if (v.file) w32.CloseHandle(v.file);
    if (v.hashes) w32.VirtualFree(v.hashes, 0, MEM_RELEASE);
    return -ENOMEM;
  }
  return 0;
}

void forget_names(uintptr_t start, uintptr_t end);

long map_view(HANDLE h, bool rw, const char* path, uintptr_t addr, size_t len, int prot, bool fixed, uint64_t offset) {
  if ((prot & PROT_EXEC) || !sections()) return 0;
  int64_t size;
  if (!w32.GetFileSizeEx(h, &size)) return 0;
  const uint64_t aligned = offset & ~uint64_t{kGranularity - 1}, rem = offset - aligned;
  if (static_cast<uint64_t>(size) <= aligned) return 0;
  const uint64_t avail = static_cast<uint64_t>(size) - aligned;
  if (rem + len > page_up(avail)) return 0;
  const size_t bytes = static_cast<size_t>(rem + len < avail ? rem + len : avail);
  void* want = nullptr;
  if (addr >= rem && addr && !((addr - rem) & (kGranularity - 1))) want = reinterpret_cast<void*>(addr - rem);
  if (fixed && !want) return 0;
  HANDLE s = g_sections.create(h, nullptr, rw ? PAGE_READWRITE : PAGE_READONLY, 0, 0, nullptr);
  if (!s) return 0;
  const DWORD access = rw ? (FILE_MAP_READ | FILE_MAP_WRITE) : FILE_MAP_READ;
  void* p = g_sections.map(s, access, static_cast<DWORD>(aligned >> 32), static_cast<DWORD>(aligned), bytes, want);
  if (!p && want && !fixed) p = g_sections.map(s, access, static_cast<DWORD>(aligned >> 32), static_cast<DWORD>(aligned), bytes, nullptr);
  w32.CloseHandle(s);
  if (!p) return 0;
  const uintptr_t base = reinterpret_cast<uintptr_t>(p), result = base + rem;
  DWORD old;
  if (rem) w32.VirtualProtect(p, rem, PAGE_NOACCESS, &old);
  if (protection(prot) != (rw ? PAGE_READWRITE : PAGE_READONLY) &&
      !w32.VirtualProtect(reinterpret_cast<void*>(result), len, protection(prot), &old)) {
    g_sections.unmap(p);
    return -EACCES;
  }
  forget_views(base, result + len);
  forget_names(result, result + len);
  w32_mem_forget_runs(base, result + len);
  FileView v{};
  v.start = result;
  v.end = result + len;
  v.offset = offset;
  v.id = new_view_id();
  identify(v, h);
  v.base = base;
  v.size = rem + len;
  v.kind = kView;
  v.writable = rw;
  snprintf(v.path, sizeof v.path, "%s", path ? path : "");
  if (!add_view(v)) {
    g_sections.unmap(p);
    return -ENOMEM;
  }
  return static_cast<long>(result);
}

long shared_fd(int fd, int prot, W32File** out) {
  W32File* f = w32_fd_get(fd);
  if (!f) return -EBADF;
  if (f->kind == W32Kind::kFile) {
    const int access = f->flags & O_ACCMODE;
    long r = 0;
    if (f->flags & O_PATH) r = -EBADF;
    else if (access == O_WRONLY || ((prot & PROT_WRITE) && access != O_RDWR)) r = -EACCES;
    if (r < 0) {
      w32_file_put(f);
      return r;
    }
  }
  *out = f;
  return 0;
}

struct Released {
  uintptr_t start, end, base;
  uint64_t base_offset;
  HANDLE file;
  uint64_t* hashes;
  uint8_t kind;
  bool writable, last;
};

void finish_release(const Released& r, uintptr_t* later, int* later_count, int cap) {
  if (r.kind == kView) {
    if (!r.last) return;
    if (later && *later_count < cap) later[(*later_count)++] = r.base;
    else unmap_view(r.base);
  } else if (r.kind == kSharedCopy && r.writable) {
    write_back(r.file, r.hashes, r.base, r.base_offset, r.start, r.end);
    if (r.last) {
      w32.CloseHandle(r.file);
      w32.VirtualFree(r.hashes, 0, MEM_RELEASE);
    }
  }
}

void release_views(uintptr_t start, uintptr_t end, bool views, uintptr_t* later = nullptr, int* later_count = nullptr,
                   int later_cap = 0) {
  if (views ? __atomic_load_n(&g_view_pieces, __ATOMIC_RELAXED) == 0 : __atomic_load_n(&g_view_count, __ATOMIC_RELAXED) == 0) return;
  const bool copies = !views && overlaps_shared_copy(start, end);
  if (copies) w32.AcquireSRWLockExclusive(&g_copies_lock);
  for (bool more = true; more;) {
    Released r[16];
    int n = 0;
    more = false;
    w32.AcquireSRWLockExclusive(&g_views_lock);
    for (size_t i = 0; i < g_view_count;) {
      const FileView& v = g_views[i];
      if (v.end <= start || v.start >= end || (v.kind == kView) != views) {
        i++;
        continue;
      }
      if (n == 16) {
        more = true;
        break;
      }
      Released& x = r[n++];
      x.start = v.start > start ? v.start : start;
      x.end = v.end < end ? v.end : end;
      x.base = v.base;
      x.base_offset = v.offset - (v.start - v.base);
      x.file = v.file;
      x.hashes = v.hashes;
      x.kind = v.kind;
      x.writable = v.writable;
      const uint64_t id = v.id;
      if (cut_view_locked(i, start, end)) i++;
      x.last = last_piece_locked(id);
      DWORD old;
      if (x.kind == kView && !x.last)
        w32.VirtualProtect(reinterpret_cast<void*>(x.start), x.end - x.start, PAGE_NOACCESS, &old);
    }
    w32.ReleaseSRWLockExclusive(&g_views_lock);
    for (int k = 0; k < n; k++) finish_release(r[k], later, later_count, later_cap);
  }
  if (copies) w32.ReleaseSRWLockExclusive(&g_copies_lock);
}

void put_back_views(const FileView* pieces, size_t n) {
  w32.AcquireSRWLockExclusive(&g_views_lock);
  for (size_t i = 0; i < n && reserve_views_locked(); i++) {
    g_views[g_view_count++] = pieces[i];
    g_view_pieces++;
  }
  w32.ReleaseSRWLockExclusive(&g_views_lock);
}

__attribute__((noinline)) bool view_to_copies(const FileView* pieces, size_t n) {
  const uintptr_t base = pieces[0].base;
  const size_t size = pieces[0].size;
  size_t total = 0;
  for (size_t i = 0; i < n; i++) total += pieces[i].end - pieces[i].start;
  auto* keep = static_cast<uint8_t*>(
      w32.VirtualAlloc(nullptr, total + total / kPage * sizeof(DWORD), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
  HANDLE file = nullptr;
  WCHAR name[W32_PATH_MAX];
  if (keep && pieces[0].writable && view_file(base, name, W32_PATH_MAX)) {
    file = w32.CreateFileW(name, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_ALL, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) file = nullptr;
  }
  auto* hashes = file ? static_cast<uint64_t*>(w32.VirtualAlloc(nullptr, size / kPage * sizeof(uint64_t),
                                                                MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE))
                      : nullptr;
  if (!keep || (file && !hashes)) {
    if (file) w32.CloseHandle(file);
    if (keep) w32.VirtualFree(keep, 0, MEM_RELEASE);
    put_back_views(pieces, n);
    return false;
  }
  auto* protects = reinterpret_cast<DWORD*>(keep + total);
  for (size_t i = 0, at = 0; i < n; i++) {
    const FileView& p = pieces[i];
    for_regions(p.start, p.end, [&](uintptr_t s, uintptr_t e, const W32_MEMORY_BASIC_INFORMATION& m) {
      for (uintptr_t q = s; q < e; q += kPage) protects[(at + q - p.start) / kPage] = m.protect;
      DWORD old;
      if ((m.protect & 0xff) == PAGE_NOACCESS) w32.VirtualProtect(reinterpret_cast<void*>(s), e - s, PAGE_READONLY, &old);
      return true;
    });
    memcpy(keep + at, reinterpret_cast<void*>(p.start), p.end - p.start);
    at += p.end - p.start;
  }
  unmap_view(base);
  size_t live = n;
  const bool kept = w32.VirtualAlloc(reinterpret_cast<void*>(base), size, MEM_RESERVE, PAGE_NOACCESS) != nullptr;
  if (!kept) {
    w32_debug("mmap: lost the address space of the view at %p to another thread", reinterpret_cast<void*>(base));
    live = 0;
  }
  w32_mem_forget_runs(base, base + size);
  const uint64_t id = new_view_id();
  bool taken = false;
  for (size_t i = 0, at = 0; i < live; i++) {
    const FileView& p = pieces[i];
    const size_t len = p.end - p.start;
    if (!commit_or_wait(p.start, len, PAGE_READWRITE)) out_of_memory();
    memcpy(reinterpret_cast<void*>(p.start), keep + at, len);
    at += len;
    for (uintptr_t q = p.start; hashes && q < p.end; q += kPage) hashes[(q - base) / kPage] = page_hash(q);
    FileView v = p;
    v.id = id;
    v.file = hashes ? file : nullptr;
    v.hashes = hashes;
    v.kind = kSharedCopy;
    v.writable = hashes != nullptr;
    if (add_view(v)) taken = true;
  }
  for (size_t i = 0, page = 0; i < live; i++) {
    for (uintptr_t q = pieces[i].start; q < pieces[i].end;) {
      const DWORD protect = protects[page];
      uintptr_t r = q;
      for (; r < pieces[i].end && protects[page] == protect; r += kPage) page++;
      DWORD old;
      w32.VirtualProtect(reinterpret_cast<void*>(q), r - q, protect, &old);
      q = r;
    }
  }
  w32.VirtualFree(keep, 0, MEM_RELEASE);
  if (!taken || !hashes) {
    if (file) w32.CloseHandle(file);
    if (hashes) w32.VirtualFree(hashes, 0, MEM_RELEASE);
  }
  return kept;
}

// windows can't put pages into a view, so MAP_FIXED over one turns it into copies
bool vacate_views(uintptr_t start, uintptr_t end) {
  for (;;) {
    if (__atomic_load_n(&g_view_pieces, __ATOMIC_RELAXED) == 0) return true;
    FileView* pieces = nullptr;
    size_t count = 0, n = 0;
    uintptr_t base = 0;
    w32.AcquireSRWLockExclusive(&g_views_lock);
    for (size_t i = 0; i < g_view_count && !base; i++) {
      const FileView& v = g_views[i];
      if (v.kind == kView && v.base < end && v.base + v.size > start) base = v.base;
    }
    for (size_t i = 0; base && i < g_view_count; i++) count += g_views[i].kind == kView && g_views[i].base == base;
    if (count)
      pieces = static_cast<FileView*>(
          w32.VirtualAlloc(nullptr, count * sizeof(FileView), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    for (size_t i = 0; pieces && i < g_view_count;) {
      if (g_views[i].kind != kView || g_views[i].base != base) {
        i++;
        continue;
      }
      pieces[n++] = g_views[i];
      g_views[i] = g_views[--g_view_count];
      g_view_pieces--;
    }
    w32.ReleaseSRWLockExclusive(&g_views_lock);
    if (!base) return true;
    if (!pieces) return false;
    const bool converted = view_to_copies(pieces, n);
    w32.VirtualFree(pieces, 0, MEM_RELEASE);
    if (!converted) return false;
  }
}

struct AnonName {
  uintptr_t start, end;
  char name[80];
};
constexpr size_t kMaxNames = 65536;
AnonName* g_names;
size_t g_name_count, g_name_cap;
W32_SRWLOCK g_names_lock;

bool reserve_names_locked(size_t more) {
  if (g_name_count + more <= g_name_cap) return true;
  if (g_name_count + more > kMaxNames) return false;
  if (!g_names) {
    g_names = static_cast<AnonName*>(w32.VirtualAlloc(nullptr, kMaxNames * sizeof(AnonName), MEM_RESERVE, PAGE_NOACCESS));
    if (!g_names) return false;
  }
  size_t want = g_name_cap ? g_name_cap * 2 : 64;
  while (want < g_name_count + more) want *= 2;
  if (want > kMaxNames) want = kMaxNames;
  if (!w32.VirtualAlloc(g_names, want * sizeof(AnonName), MEM_COMMIT, 0x04 /* PAGE_READWRITE */)) return false;
  g_name_cap = want;
  return true;
}

void forget_names_locked(uintptr_t start, uintptr_t end) {
  for (size_t i = 0; i < g_name_count;) {
    AnonName& v = g_names[i];
    if (v.end <= start || v.start >= end) {
      i++;
    } else if (v.start >= start && v.end <= end) {
      g_names[i] = g_names[--g_name_count];
    } else if (v.start < start && v.end > end) {
      if (reserve_names_locked(1)) {
        g_names[g_name_count] = g_names[i];
        g_names[g_name_count].start = end;
        g_name_count++;
      }
      g_names[i].end = start;
      i++;
    } else if (v.start < start) {
      v.end = start;
      i++;
    } else {
      v.start = end;
      i++;
    }
  }
}

void forget_names(uintptr_t start, uintptr_t end) {
  if (__atomic_load_n(&g_name_count, __ATOMIC_RELAXED) == 0) return;
  w32.AcquireSRWLockExclusive(&g_names_lock);
  forget_names_locked(start, end);
  w32.ReleaseSRWLockExclusive(&g_names_lock);
}

void add_name_locked(uintptr_t start, uintptr_t end, const char* name) {
  if (start >= end || !reserve_names_locked(1)) return;
  AnonName& n = g_names[g_name_count++];
  n.start = start;
  n.end = end;
  snprintf(n.name, sizeof n.name, "%s", name);
}

bool overlaps_view(uintptr_t start, uintptr_t end) {
  bool found = false;
  w32.AcquireSRWLockExclusive(&g_views_lock);
  for (size_t i = 0; i < g_view_count && !found; i++) found = g_views[i].start < end && g_views[i].end > start;
  w32.ReleaseSRWLockExclusive(&g_views_lock);
  return found;
}

long fill_from_file(uintptr_t addr, size_t len, int fd, off_t offset) {
  size_t done = 0;
  while (done < len) {
    ssize_t n = pread64(fd, reinterpret_cast<void*>(addr + done), len - done, offset + static_cast<off_t>(done));
    if (n < 0) return -errno;
    if (n == 0) break;
    done += static_cast<size_t>(n);
  }
  return 0;
}

long copy_shared(HANDLE h, bool writable, const char* path, size_t len, int prot, uint64_t offset) {
  void* p = w32.VirtualAlloc(nullptr, len, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
  if (!p) return -ENOMEM;
  const uintptr_t a = reinterpret_cast<uintptr_t>(p);
  forget_views(a, a + len);
  forget_names(a, a + len);
  long r = fill_from_handle(h, a, len, offset);
  if (r == 0) r = note_shared_copy(h, writable, path, a, len, offset);
  DWORD old;
  if (r == 0 && protection(prot) != PAGE_READWRITE && !w32.VirtualProtect(p, len, protection(prot), &old)) r = w32_fail();
  if (r < 0) {
    sys_munmap(static_cast<long>(a), static_cast<long>(len), 0, 0, 0, 0);
    return r;
  }
  set_run(a, a + len, a, protection(prot), MEM_COMMIT);
  return static_cast<long>(a);
}

constexpr long kNotShared = 1;

__attribute__((noinline)) long remap_shared(uintptr_t old_addr, size_t old_len, size_t new_len, long flags) {
  FileView v;
  bool found = false;
  w32.AcquireSRWLockShared(&g_views_lock);
  for (size_t i = 0; i < g_view_count && !found; i++) {
    const FileView& p = g_views[i];
    if (p.start <= old_addr && old_addr < p.end && (p.kind == kView || (p.kind == kSharedCopy && p.writable))) {
      v = p;
      found = true;
    }
  }
  w32.ReleaseSRWLockShared(&g_views_lock);
  if (!found) return kNotShared;
  if (old_addr + old_len > v.end) return -EFAULT;
  if (new_len <= old_len) {
    if (new_len < old_len) sys_munmap(static_cast<long>(old_addr + new_len), static_cast<long>(old_len - new_len), 0, 0, 0, 0);
    return static_cast<long>(old_addr);
  }
  if (!(flags & MREMAP_MAYMOVE)) return -ENOMEM;
  W32_MEMORY_BASIC_INFORMATION m;
  const int prot = w32.VirtualQuery(reinterpret_cast<void*>(old_addr), &m, sizeof m) ? prot_of(m.protect) : (PROT_READ | PROT_WRITE);
  const uint64_t offset = v.offset + (old_addr - v.start);
  HANDLE h = INVALID_HANDLE_VALUE;
  if (v.kind == kView) {
    WCHAR name[W32_PATH_MAX];
    if (view_file(v.base, name, W32_PATH_MAX))
      h = w32.CreateFileW(name, GENERIC_READ | (v.writable ? GENERIC_WRITE : 0), FILE_SHARE_ALL, nullptr, OPEN_EXISTING, 0, nullptr);
  } else {
    sys_msync(static_cast<long>(old_addr), static_cast<long>(old_len), MS_ASYNC, 0, 0, 0);
    w32.AcquireSRWLockExclusive(&g_copies_lock);
    if (sections()) h = g_sections.reopen(v.file, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_ALL, 0);
    w32.ReleaseSRWLockExclusive(&g_copies_lock);
  }
  if (h == INVALID_HANDLE_VALUE) return -ENOMEM;
  long r = map_view(h, v.writable, v.path, 0, new_len, prot, false, offset);
  if (r == 0) r = copy_shared(h, v.writable, v.path, new_len, prot, offset);
  w32.CloseHandle(h);
  if (r < 0) return r;
  sys_munmap(static_cast<long>(old_addr), static_cast<long>(old_len), 0, 0, 0, 0);
  return r;
}

bool all_mapped(uintptr_t start, uintptr_t end) {
  for (uintptr_t a = start; a < end;) {
    uintptr_t next = 0;
    bool ours = false;
    W32_MEMORY_BASIC_INFORMATION m;
    if (!w32.VirtualQuery(reinterpret_cast<void*>(a), &m, sizeof m) || m.state == MEM_FREE) return false;
    if (__atomic_load_n(&g_view_count, __ATOMIC_RELAXED)) {
      w32.AcquireSRWLockShared(&g_views_lock);
      for (size_t i = 0; i < g_view_count; i++) {
        const FileView& v = g_views[i];
        if (v.start <= a && a < v.end && v.end > next) next = v.end;
        if (v.kind == kView && v.base == reinterpret_cast<uintptr_t>(m.allocation_base)) ours = true;
      }
      w32.ReleaseSRWLockShared(&g_views_lock);
    }
    if (!next) {
      if (ours && m.type == MEM_MAPPED) return false;
      next = reinterpret_cast<uintptr_t>(m.base) + m.region_size;
    }
    a = next;
  }
  return true;
}

__attribute__((destructor)) void write_back_at_exit() {
  if (__atomic_load_n(&g_shared_copies, __ATOMIC_RELAXED) == 0) return;
  w32.AcquireSRWLockExclusive(&g_copies_lock);
  for (size_t next = 0;;) {
    Released r[16];
    int n = 0;
    w32.AcquireSRWLockShared(&g_views_lock);
    size_t i = next;
    for (; i < g_view_count && n < 16; i++) {
      const FileView& v = g_views[i];
      if (v.kind == kSharedCopy && v.writable)
        r[n++] = Released{v.start, v.end, v.base, v.offset - (v.start - v.base), v.file, v.hashes, v.kind, true, false};
    }
    const bool more = i < g_view_count;
    next = i;
    w32.ReleaseSRWLockShared(&g_views_lock);
    for (int k = 0; k < n; k++) write_back(r[k].file, r[k].hashes, r[k].base, r[k].base_offset, r[k].start, r[k].end);
    if (!more) break;
  }
  w32.ReleaseSRWLockExclusive(&g_copies_lock);
}

void advise(uintptr_t addr, uintptr_t end, long advice) {
  if (advice == MADV_DONTNEED || advice == MADV_REMOVE) {
    // linux hands out zero pages on the next touch: decommit and commit again
    DWORD protect;
    if (cached_run(addr, end, &protect)) {
      zero_pages(addr, end, protect);
      return;
    }
    const uint64_t seen = run_generation();
    for_regions(addr, end, [seen](uintptr_t s, uintptr_t e, const W32_MEMORY_BASIC_INFORMATION& m) {
      if (m.state == MEM_COMMIT && m.type != MEM_MAPPED) {
        zero_pages(s, e, m.protect);
        if (m.type == MEM_PRIVATE)
          remember_run(s, reinterpret_cast<uintptr_t>(m.base) + m.region_size,
                       reinterpret_cast<uintptr_t>(m.allocation_base), m.protect, seen);
      }
      return true;
    });
  } else if (advice == MADV_FREE) {
    DWORD protect;
    if (cached_run(addr, end, &protect)) {
      if (protect != PAGE_NOACCESS) w32.VirtualAlloc(reinterpret_cast<void*>(addr), end - addr, MEM_RESET, protect);
      return;
    }
    const uint64_t seen = run_generation();
    for_regions(addr, end, [seen](uintptr_t s, uintptr_t e, const W32_MEMORY_BASIC_INFORMATION& m) {
      if (m.state == MEM_COMMIT && m.type != MEM_MAPPED) {
        if (m.protect != PAGE_NOACCESS) w32.VirtualAlloc(reinterpret_cast<void*>(s), e - s, MEM_RESET, m.protect);
        if (m.type == MEM_PRIVATE)
          remember_run(s, reinterpret_cast<uintptr_t>(m.base) + m.region_size,
                       reinterpret_cast<uintptr_t>(m.allocation_base), m.protect, seen);
      }
      return true;
    });
  }
}

}  // namespace

void w32_mem_note_run(uintptr_t start, uintptr_t end, uintptr_t allocation, DWORD protect) {
  set_run(start, end, allocation, protect, MEM_COMMIT);
}

void w32_mem_forget_runs(uintptr_t start, uintptr_t end) {
  w32.AcquireSRWLockExclusive(&g_runs_lock);
  forget_runs_locked(start, end);
  w32.ReleaseSRWLockExclusive(&g_runs_lock);
}

bool w32_mem_run_at(uintptr_t a, uintptr_t* end, DWORD* protect, DWORD* state) {
  w32.AcquireSRWLockShared(&g_runs_lock);
  const Run* r = find_run_locked(a, a + 1);
  if (r) {
    *end = r->end;
    *protect = r->protect;
    *state = r->state;
  }
  w32.ReleaseSRWLockShared(&g_runs_lock);
  return r != nullptr;
}

size_t w32_mem_runs(W32Run* out, size_t cap) {
  w32.AcquireSRWLockShared(&g_runs_lock);
  const size_t n = g_run_count;
  for (size_t i = 0; i < n && i < cap; i++) out[i] = W32Run{g_runs[i].start, g_runs[i].end, g_runs[i].protect, g_runs[i].state};
  w32.ReleaseSRWLockShared(&g_runs_lock);
  return n;
}

void w32_mem_watch() {
  g_allocate = w32.VirtualAlloc;
  w32.VirtualAlloc = allocate;
}

void w32_mem_refused(size_t bytes, DWORD error) {
  if (!no_memory(error)) return;
  __atomic_store_n(&g_refused_bytes, bytes, __ATOMIC_RELAXED);
  __atomic_store_n(&g_refused_at, w32.GetTickCount64(), __ATOMIC_RELEASE);
}

void w32_mem_report() {
  static bool told;
  if (__get_tls() == nullptr || __atomic_load_n(&told, __ATOMIC_ACQUIRE)) return;
  W32_MEMORYSTATUSEX m{};
  m.length = sizeof m;
  if (!w32.GlobalMemoryStatusEx(&m)) return;
  if (!refused_lately(m.total_page)) {
    if (void* block = w32.VirtualAlloc(nullptr, kNothingLeft, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE))
      w32.VirtualFree(block, 0, MEM_RELEASE);
    if (!refused_lately(m.total_page)) return;
  }
  if (__atomic_exchange_n(&told, true, __ATOMIC_ACQ_REL)) return;
  const uint64_t bytes = __atomic_load_n(&g_refused_bytes, __ATOMIC_RELAXED);
  const uint64_t page_file = m.total_page > m.total_phys ? m.total_page - m.total_phys : 0;
  char line[192];
  const int n = snprintf(line, sizeof line,
                         "[memory] Windows ran out of memory: it refused %llu KB with %llu MB left, "
                         "%llu MB of RAM and a page file of %llu MB\n",
                         static_cast<unsigned long long>(bytes >> 10),
                         static_cast<unsigned long long>(m.avail_page >> 20),
                         static_cast<unsigned long long>(m.total_phys >> 20),
                         static_cast<unsigned long long>(page_file >> 20));
  write(2, line, static_cast<size_t>(n));
}

void* w32_mem_map_image(int fd, size_t view, size_t span, bool patched) {
  if (!sections()) return nullptr;
  Image* slot = nullptr;
  for (Image& i : g_images)
    if (!i.end && !slot) slot = &i;
  W32File* f = w32_fd_get(fd);
  FilePut put{f};
  if (!slot || !f || f->kind != W32Kind::kFile) return nullptr;
  HANDLE file = g_sections.reopen(f->handle, GENERIC_READ | GENERIC_EXECUTE, FILE_SHARE_READ | FILE_SHARE_DELETE, 0);
  if (file == INVALID_HANDLE_VALUE) return nullptr;
  HANDLE section = on_local_disk(file) ? g_sections.create(file, nullptr, PAGE_EXECUTE_WRITECOPY, 0, 0, nullptr) : nullptr;
  uint8_t* base = section ? place(section, FILE_MAP_READ | FILE_MAP_EXECUTE, view, span) : nullptr;
  bool rigid = base && !can_patch(base);
  if (rigid && patched) {
    displace(base, view);
    base = place(section, FILE_MAP_COPY | FILE_MAP_EXECUTE, view, span);
    if (base) {
      DWORD old;
      claim(slot, file, base, view, false);
      read_ahead(file, base, view);
      touch(base, view);
      if (!w32.VirtualProtect(base, view, PAGE_EXECUTE_READ, &old) || !can_patch(base)) {
        disclaim(slot);
        displace(base, view);
        base = nullptr;
      }
    }
    rigid = false;
  }
  if (section) w32.CloseHandle(section);
  if (!base) {
    w32.CloseHandle(file);
    return nullptr;
  }
  if (!slot->end) {
    claim(slot, file, base, view, rigid);
    read_ahead(file, base, view);
  }
  return base;
}

void w32_mem_unmap_image(void* base, size_t view) {
  for (Image& i : g_images) {
    if (!i.end || i.start != reinterpret_cast<uintptr_t>(base)) continue;
    disclaim(&i);
    w32.CloseHandle(i.file);
  }
  displace(static_cast<uint8_t*>(base), view);
}

bool w32_mem_in_image(uintptr_t a) {
  return settled([a] {
    for (const Image& i : g_images)
      if (a >= __atomic_load_n(&i.start, __ATOMIC_RELAXED) && a < __atomic_load_n(&i.end, __ATOMIC_RELAXED)) return true;
    return false;
  });
}

bool w32_mem_image_fault(uintptr_t a, bool write, uintptr_t rip) {
  if (!__atomic_load_n(&g_both_images, __ATOMIC_RELAXED)) return false;
  Image* i = rigid_at(a);
  if (!i) return false;
  const uintptr_t page = a & ~(kPage - 1);
  DWORD old;
  w32.AcquireSRWLockShared(&g_both_lock);
  const bool ours = both_at(i, a) &&
                    w32.VirtualProtect(reinterpret_cast<void*>(page), kPage, write ? PAGE_WRITECOPY : PAGE_EXECUTE_READ, &old);
  w32.ReleaseSRWLockShared(&g_both_lock);
  if (ours && stuck(write, rip, page))
    w32_fatal("Roblox rewrote the page of code it was running from (BLOX7_W32_IMAGE=copy allows it)");
  return ours;
}

bool w32_mem_both(uintptr_t a, uintptr_t end, uintptr_t* until) {
  *until = end;
  if (!__atomic_load_n(&g_both_images, __ATOMIC_RELAXED)) return false;
  Image* i = rigid_at(a);
  if (!i) return false;
  w32.AcquireSRWLockShared(&g_both_lock);
  const bool both = both_at(i, a);
  uintptr_t at = a + kPage;
  while (at < end && at < i->end && both_at(i, at) == both) at += kPage;
  w32.ReleaseSRWLockShared(&g_both_lock);
  if (at < end) *until = at;
  return both;
}

void w32_mem_keep(uintptr_t start, uintptr_t end) {
  const int n = g_kept_count;
  int at = 0;
  while (at < n && g_kept[at].end) at++;
  if (start >= end || at == kKept) return;
  Rewrite rewrite;
  __atomic_store_n(&g_kept[at].start, start, __ATOMIC_RELAXED);
  __atomic_store_n(&g_kept[at].end, end, __ATOMIC_RELAXED);
  if (start < g_kept_lo) __atomic_store_n(&g_kept_lo, start, __ATOMIC_RELAXED);
  if (end > g_kept_hi) __atomic_store_n(&g_kept_hi, end, __ATOMIC_RELAXED);
  if (at == n) __atomic_store_n(&g_kept_count, n + 1, __ATOMIC_RELAXED);
}

void w32_mem_unkeep(uintptr_t start, uintptr_t end) {
  Rewrite rewrite;
  for (int i = 0; i < g_kept_count; i++)
    if (g_kept[i].end && g_kept[i].start >= start && g_kept[i].end <= end) __atomic_store_n(&g_kept[i].end, 0, __ATOMIC_RELAXED);
}

DWORD w32_mapped_name(uintptr_t a, WCHAR* out, DWORD cap) {
  struct {
    uint16_t length, maximum_length;
    WCHAR* buffer;
    WCHAR text[W32_PATH_MAX];
  } name;
  constexpr unsigned kMemoryMappedFilenameInformation = 2;
  if (w32.NtQueryVirtualMemory(w32.GetCurrentProcess(), reinterpret_cast<const void*>(a), kMemoryMappedFilenameInformation,
                               &name, sizeof name, nullptr) < 0)
    return 0;
  const DWORD n = name.length / sizeof(WCHAR);
  if (n == 0 || n >= cap) return 0;
  memcpy(out, name.buffer, n * sizeof(WCHAR));
  out[n] = 0;
  return n;
}

long sys_mmap(long addr_l, long length, long prot_l, long flags_l, long fd_l, long offset) {
  uintptr_t addr = static_cast<uintptr_t>(addr_l);
  int prot = static_cast<int>(prot_l), flags = static_cast<int>(flags_l), fd = static_cast<int>(fd_l);
  if (length <= 0 || (offset & (kPage - 1))) return -EINVAL;
  size_t len = page_up(static_cast<size_t>(length));
  bool anonymous = flags & MAP_ANONYMOUS;
  bool fixed = flags & (MAP_FIXED | MAP_FIXED_NOREPLACE);
  if (fixed && (addr & (kPage - 1))) return -EINVAL;
  W32File* shared = nullptr;
  if (!anonymous && ((flags & MAP_TYPE) == MAP_SHARED || (flags & MAP_TYPE) == MAP_SHARED_VALIDATE)) {
    const long r = shared_fd(fd, prot, &shared);
    if (r < 0) return r;
  }
  FilePut put{shared};
  const bool shared_file = shared && shared->kind == W32Kind::kFile;
  const bool rw = shared_file && (shared->flags & O_ACCMODE) == O_RDWR;
  if (fixed && !(flags & MAP_FIXED_NOREPLACE)) {
    if (!vacate_views(addr, addr + len)) return -ENOMEM;
    release_views(addr, addr + len, false);
  }
  if (shared_file) {
    const long r = map_view(shared->handle, rw, shared->upath, addr, len, prot, fixed, static_cast<uint64_t>(offset));
    if (w32_log_wanted())
      w32_debug("mmap: MAP_SHARED %s, %zu bytes at %ld, prot %d: %s", shared->upath ? shared->upath : "?", len, offset, prot,
                r > 0 ? "view" : r == 0 ? "copy" : strerror(static_cast<int>(-r)));
    if (r != 0) return r;
  }
  int initial_prot = anonymous ? prot : (prot | PROT_READ | PROT_WRITE);
  uintptr_t result = 0;
  uintptr_t allocation = 0;
  ForgetRuns forget{0, 0};

  if (fixed) {
    forget.start = addr;
    forget.end = addr + len;
    if (const long r = map_fixed(addr, len, initial_prot, !(flags & MAP_FIXED_NOREPLACE), &allocation)) {
      if (r == -EEXIST) forget.end = forget.start;
      return r;
    }
    result = addr;
  } else {
    DWORD type = initial_prot == PROT_NONE ? MEM_RESERVE : (MEM_RESERVE | MEM_COMMIT);
    void* p = nullptr;
    if (addr && !(addr & (kGranularity - 1))) p = w32.VirtualAlloc(reinterpret_cast<void*>(addr), len, type, protection(initial_prot));
    if (!p) p = w32.VirtualAlloc(nullptr, len, type, protection(initial_prot));
    if (!p) return -ENOMEM;
    result = reinterpret_cast<uintptr_t>(p);
    allocation = result;
    forget.start = result;
    forget.end = result + len;
  }

  if (!fixed || (flags & MAP_FIXED_NOREPLACE)) forget_views(result, result + len);
  forget_names(result, result + len);
  if (!anonymous) {
    long r = fill_from_file(result, static_cast<size_t>(length), fd, static_cast<off_t>(offset));
    if (r == 0 && shared_file) r = note_shared_copy(shared->handle, rw, shared->upath, result, len, static_cast<uint64_t>(offset));
    DWORD old;
    if (r == 0 && initial_prot != prot && !w32.VirtualProtect(reinterpret_cast<void*>(result), len, protection(prot), &old)) r = w32_fail();
    if (r < 0) {
      sys_munmap(static_cast<long>(result), static_cast<long>(len), 0, 0, 0, 0);
      return r;
    }
    if (prot & PROT_EXEC) w32.FlushInstructionCache(w32.GetCurrentProcess(), reinterpret_cast<void*>(result), len);
    if (!shared_file) {
      if (W32File* f = w32_fd_get(fd)) {
        if (f->upath) remember_view(result, result + len, static_cast<uint64_t>(offset), f->upath, f->handle);
        w32_file_put(f);
      }
    }
  }
  if (prot == PROT_NONE && anonymous) set_run(result, result + len, allocation, 0, MEM_RESERVE);
  else set_run(result, result + len, allocation, protection(prot), MEM_COMMIT);
  forget.start = forget.end = 0;
  return static_cast<long>(result);
}

long sys_munmap(long addr_l, long length, long, long, long, long) {
  uintptr_t addr = static_cast<uintptr_t>(addr_l);
  if ((addr & (kPage - 1)) || length <= 0) return -EINVAL;
  uintptr_t end = addr + page_up(static_cast<size_t>(length));
  ForgetRuns forget{addr, end};
  uintptr_t later[64];
  int later_count = 0;
  release_views(addr, end, false);
  release_views(addr, end, true, later, &later_count, 64);
  forget_names(addr, end);
  struct Part {
    uintptr_t start, end, allocation, allocation_end;
  } parts[16];
  int part_count = 0;
  uintptr_t a = addr;
  while (a < end) {
    W32_MEMORY_BASIC_INFORMATION mbi;
    if (!w32.VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof(mbi))) break;
    uintptr_t rend = reinterpret_cast<uintptr_t>(mbi.base) + mbi.region_size;
    if (mbi.state == MEM_FREE || mbi.type == MEM_MAPPED) {
      a = rend;
      continue;
    }
    uintptr_t alloc = reinterpret_cast<uintptr_t>(mbi.allocation_base);
    uintptr_t alloc_end = allocation_end(mbi.allocation_base);
    if (alloc >= addr && alloc_end <= end) {
      w32.VirtualFree(mbi.allocation_base, 0, MEM_RELEASE);
      a = alloc_end;
    } else {
      uintptr_t e = alloc_end < end ? alloc_end : end;
      w32.VirtualFree(reinterpret_cast<void*>(a), e - a, MEM_DECOMMIT);
      if (part_count < 16) parts[part_count++] = Part{a, e, alloc, alloc_end};
      a = e;
    }
  }
  w32_mem_forget_runs(addr, end);
  for (int i = 0; i < part_count; i++) {
    set_run(parts[i].start, parts[i].end, parts[i].allocation, 0, MEM_FREE);
    release_if_unmapped(parts[i].allocation, parts[i].allocation_end);
  }
  // views last: once one's unmapped another thread can grab the hole
  for (int i = 0; i < later_count; i++) unmap_view(later[i]);
  forget.start = forget.end = 0;
  return 0;
}

long sys_mprotect(long addr_l, long length, long prot_l, long, long, long) {
  uintptr_t addr = static_cast<uintptr_t>(addr_l);
  int prot = static_cast<int>(prot_l);
  if (addr & (kPage - 1)) return -EINVAL;
  if (length == 0) return 0;
  uintptr_t end = addr + page_up(static_cast<size_t>(length));
  ForgetRuns forget{0, 0};
  long result = 0;
  for_regions(addr, end, [&](uintptr_t s, uintptr_t e, const W32_MEMORY_BASIC_INFORMATION& m) {
    DWORD old;
    if (m.state == MEM_FREE) {
      result = -ENOMEM;
      return false;
    }
    forget.start = s;
    forget.end = e;
    const bool committed = m.state == MEM_COMMIT || prot != PROT_NONE;
    if (m.state == MEM_RESERVE) {
      if (prot != PROT_NONE && !w32.VirtualAlloc(reinterpret_cast<void*>(s), e - s, MEM_COMMIT, protection(prot))) {
        result = -ENOMEM;
        return false;
      }
    } else if (Image* image = rigid_at(s)) {
      result = protect_rigid(image, s, e, prot);
      if (result) return false;
    } else if (!w32.VirtualProtect(reinterpret_cast<void*>(s), e - s, protection(prot), &old) &&
               !(w32_mem_in_image(s) && (prot & PROT_WRITE) && copy_on_write(s, e, prot)) &&
               !(m.type == MEM_PRIVATE && w32.VirtualAlloc(reinterpret_cast<void*>(s), e - s, MEM_COMMIT, protection(prot)))) {
      result = m.type == MEM_MAPPED ? -EACCES : w32_fail();
      return false;
    }
    if (m.type != MEM_MAPPED)
      set_run(s, e, reinterpret_cast<uintptr_t>(m.allocation_base), committed ? protection(prot) : 0, committed ? MEM_COMMIT : MEM_RESERVE);
    forget.end = forget.start;
    return true;
  });
  if (result == 0 && (prot & PROT_EXEC)) w32.FlushInstructionCache(w32.GetCurrentProcess(), reinterpret_cast<void*>(addr), end - addr);
  return result;
}

long sys_madvise(long addr_l, long length, long advice, long, long, long) {
  uintptr_t addr = static_cast<uintptr_t>(addr_l);
  if (addr & (kPage - 1)) return -EINVAL;
  if (length == 0) return 0;
  uintptr_t end = addr + page_up(static_cast<size_t>(length));
  if (__builtin_expect(g_w32_stats, 0)) w32_stats_madvise(static_cast<int>(advice), end - addr);
  if (advice != MADV_DONTNEED && advice != MADV_REMOVE && advice != MADV_FREE) return 0;
  while (addr < end) {
    uintptr_t s = end, e = end;
    if (__atomic_load_n(&g_shared_copies, __ATOMIC_RELAXED)) {
      w32.AcquireSRWLockShared(&g_views_lock);
      for (size_t i = 0; i < g_view_count; i++) {
        const FileView& v = g_views[i];
        const uintptr_t vs = v.start > addr ? v.start : addr;
        if (v.kind == kSharedCopy && v.end > addr && v.start < end && vs < s) {
          s = vs;
          e = v.end < end ? v.end : end;
        }
      }
      w32.ReleaseSRWLockShared(&g_views_lock);
    }
    next_kept(addr, end, &s, &e);
    if (s > addr) advise(addr, s, advice);
    addr = e;
  }
  return 0;
}

long sys_mremap(long old_l, long old_size, long new_size, long flags, long new_addr, long) {
  uintptr_t old_addr = static_cast<uintptr_t>(old_l);
  size_t old_len = page_up(static_cast<size_t>(old_size)), new_len = page_up(static_cast<size_t>(new_size));
  if ((old_addr & (kPage - 1)) || new_len == 0) return -EINVAL;
  if (flags & MREMAP_FIXED) return -EINVAL;
  if (__atomic_load_n(&g_view_count, __ATOMIC_RELAXED)) {
    const long r = remap_shared(old_addr, old_len, new_len, flags);
    if (r != kNotShared) return r;
  }
  if (new_len <= old_len) {
    if (new_len < old_len) sys_munmap(static_cast<long>(old_addr + new_len), static_cast<long>(old_len - new_len), 0, 0, 0, 0);
    return static_cast<long>(old_addr);
  }
  W32_MEMORY_BASIC_INFORMATION mbi;
  if (!w32.VirtualQuery(reinterpret_cast<void*>(old_addr), &mbi, sizeof(mbi))) return -EFAULT;
  uintptr_t allocation = 0;
  bool unmapped = false;
  if (known_reservation(old_addr + old_len, old_addr + new_len, &allocation, &unmapped) && unmapped &&
      allocation == reinterpret_cast<uintptr_t>(mbi.allocation_base) &&
      w32.VirtualAlloc(reinterpret_cast<void*>(old_addr + old_len), new_len - old_len, MEM_COMMIT, mbi.protect)) {
    set_run(old_addr + old_len, old_addr + new_len, allocation, mbi.protect, MEM_COMMIT);
    w32.AcquireSRWLockExclusive(&g_names_lock);
    for (size_t i = 0; i < g_name_count; i++)
      if (g_names[i].end == old_addr + old_len && g_names[i].start >= old_addr) g_names[i].end = old_addr + new_len;
    w32.ReleaseSRWLockExclusive(&g_names_lock);
    return static_cast<long>(old_addr);
  }
  if (!(flags & MREMAP_MAYMOVE)) return -ENOMEM;
  void* p = w32.VirtualAlloc(nullptr, new_len, MEM_RESERVE | MEM_COMMIT, mbi.protect == PAGE_NOACCESS ? 0x04 : mbi.protect);
  if (!p) return -ENOMEM;
  w32_mem_forget_runs(reinterpret_cast<uintptr_t>(p), reinterpret_cast<uintptr_t>(p) + new_len);
  memcpy(p, reinterpret_cast<void*>(old_addr), old_len);
  const uintptr_t moved = reinterpret_cast<uintptr_t>(p);
  w32.AcquireSRWLockExclusive(&g_names_lock);
  for (size_t i = 0, n = g_name_count; i < n; i++) {
    const AnonName v = g_names[i];
    const uintptr_t s = v.start > old_addr ? v.start : old_addr, e = v.end < old_addr + old_len ? v.end : old_addr + old_len;
    if (s < e) add_name_locked(moved + (s - old_addr), moved + (e - old_addr) + (e == old_addr + old_len ? new_len - old_len : 0), v.name);
  }
  w32.ReleaseSRWLockExclusive(&g_names_lock);
  sys_munmap(static_cast<long>(old_addr), static_cast<long>(old_len), 0, 0, 0, 0);
  (void)new_addr;
  return reinterpret_cast<long>(p);
}

long sys_msync(long addr_l, long length, long flags_l, long, long, long) {
  const uintptr_t addr = static_cast<uintptr_t>(addr_l);
  const int flags = static_cast<int>(flags_l);
  if ((addr & (kPage - 1)) || (flags & ~(MS_ASYNC | MS_INVALIDATE | MS_SYNC)) || ((flags & MS_ASYNC) && (flags & MS_SYNC)))
    return -EINVAL;
  const uintptr_t end = addr + page_up(static_cast<size_t>(length));
  if (end < addr || !all_mapped(addr, end)) return -ENOMEM;
  if (__atomic_load_n(&g_view_count, __ATOMIC_RELAXED) == 0) return 0;
  const bool copies = overlaps_shared_copy(addr, end);
  if (copies) w32.AcquireSRWLockExclusive(&g_copies_lock);
  bool ok = true;
  uintptr_t synced[8];
  int synced_count = 0;
  for (size_t next = 0;;) {
    Released r[16];
    int n = 0;
    w32.AcquireSRWLockShared(&g_views_lock);
    size_t i = next;
    for (; i < g_view_count && n < 16; i++) {
      const FileView& v = g_views[i];
      if (v.end <= addr || v.start >= end || v.kind == kCopy || !v.writable) continue;
      r[n++] = Released{v.start > addr ? v.start : addr, v.end < end ? v.end : end, v.base, v.offset - (v.start - v.base),
                        v.file, v.hashes, v.kind, true, false};
    }
    const bool more = i < g_view_count;
    next = i;
    w32.ReleaseSRWLockShared(&g_views_lock);
    for (int k = 0; k < n; k++) {
      if (r[k].kind == kView) {
        ok = g_sections.flush(reinterpret_cast<void*>(r[k].start), r[k].end - r[k].start) && ok;
        bool done = false;
        for (int j = 0; j < synced_count; j++) done = done || synced[j] == r[k].base;
        if ((flags & MS_SYNC) && !done) {
          ok = sync_view_file(r[k].base) && ok;
          if (synced_count < 8) synced[synced_count++] = r[k].base;
        }
      } else {
        ok = write_back(r[k].file, r[k].hashes, r[k].base, r[k].base_offset, r[k].start, r[k].end) && ok;
        if (flags & MS_SYNC) ok = w32.FlushFileBuffers(r[k].file) && ok;
      }
    }
    if (!more) break;
  }
  if (copies) w32.ReleaseSRWLockExclusive(&g_copies_lock);
  return ok ? 0 : -EIO;
}

long sys_mlock(long, long, long, long, long, long) { return 0; }
long sys_mlock2(long, long, long, long, long, long) { return 0; }
long sys_munlock(long, long, long, long, long, long) { return 0; }
long sys_mlockall(long, long, long, long, long, long) { return 0; }
long sys_munlockall(long, long, long, long, long, long) { return 0; }
long sys_brk(long, long, long, long, long, long) { return 0; }

long sys_mincore(long addr, long length, long vec, long, long, long) {
  size_t pages = page_up(static_cast<size_t>(length)) / kPage;
  memset(reinterpret_cast<void*>(vec), 1, pages);
  (void)addr;
  return 0;
}

long w32_mem_set_anon_name(uintptr_t start, size_t length, const char* name) {
  if (start & (kPage - 1)) return -EINVAL;
  const uintptr_t end = start + page_up(length);
  if (end < start) return -EINVAL;
  if (name) {
    size_t n = 0;
    for (; n < 80 && name[n]; n++) {
      const unsigned char c = static_cast<unsigned char>(name[n]);
      if (c < 0x20 || c > 0x7e || c == '\\' || c == '`' || c == '$' || c == '[' || c == ']') return -EINVAL;
    }
    if (n == 80) return -EINVAL;
  }
  if (end == start) return 0;
  if (overlaps_view(start, end)) return -EBADF;
  long result = 0;
  w32.AcquireSRWLockExclusive(&g_names_lock);
  forget_names_locked(start, end);
  for_regions(start, end, [&](uintptr_t s, uintptr_t e, const W32_MEMORY_BASIC_INFORMATION& m) {
    if (m.state == MEM_FREE) result = -ENOMEM;
    else if (name && *name) add_name_locked(s, e, name);
    return true;
  });
  w32.ReleaseSRWLockExclusive(&g_names_lock);
  return result;
}

size_t w32_mem_anon_names(W32AnonName* out, size_t cap) {
  w32.AcquireSRWLockExclusive(&g_names_lock);
  size_t n = g_name_count;
  for (size_t i = 0; i < n && i < cap; i++) {
    out[i].start = g_names[i].start;
    out[i].end = g_names[i].end;
    memcpy(out[i].name, g_names[i].name, sizeof out[i].name);
  }
  w32.ReleaseSRWLockExclusive(&g_names_lock);
  return n;
}

size_t w32_mem_file_views(W32FileView* out, size_t cap) {
  w32.AcquireSRWLockExclusive(&g_views_lock);
  size_t n = g_view_count;
  for (size_t i = 0; i < n && i < cap; i++) {
    out[i].start = g_views[i].start;
    out[i].end = g_views[i].end;
    out[i].offset = g_views[i].offset;
    out[i].dev = g_views[i].dev;
    out[i].inode = g_views[i].inode;
    snprintf(out[i].path, sizeof out[i].path, "%s", g_views[i].path);
  }
  w32.ReleaseSRWLockExclusive(&g_views_lock);
  return n;
}
