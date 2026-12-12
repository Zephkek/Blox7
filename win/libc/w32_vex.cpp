// Intercept syscalls by parking a ud2 on each one and cosplay as Linux yes

#include <emmintrin.h>
#include <fcntl.h>
#include <link.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "w32_exception.h"
#include "w32_kernel.h"
#include "w32_syscalls.h"


extern "C" {
extern int g_vex_site_count;
extern uint64_t g_vex_site_addr[64];
long WINAPI vex_handler(WinExceptionPointers*);
}

namespace {

constexpr long kContinueExecution = -1;
constexpr int kMaxSites = sizeof g_vex_site_addr / sizeof g_vex_site_addr[0];
constexpr int kSyscallLength = 2;
constexpr uint32_t kContextIntegerControl = 0x00100003u;
constexpr uint32_t kResumeFlag = 0x10000;
constexpr uintptr_t kPage = 4096;

bool g_installed;

struct Function {
  uintptr_t start, end;
};

struct Walk {
  const uint8_t* table;
  uint32_t functions;
  decltype(w32boot::isa_length) length;
  Function f;
  uintptr_t at, last;
  bool lost;
  int sites, odd;
  uintptr_t first_odd;
};

bool function_entry(const uint8_t* table, uint32_t i, Function* f) {
  int32_t loc, fde, begin;
  uint32_t length, range;
  memcpy(&loc, table + 12 + 8 * size_t{i}, 4);
  memcpy(&fde, table + 16 + 8 * size_t{i}, 4);
  memcpy(&length, table + fde, 4);
  memcpy(&begin, table + fde + 8, 4);
  memcpy(&range, table + fde + 12, 4);
  f->start = reinterpret_cast<uintptr_t>(table) + loc;
  f->end = f->start + range;
  return length != 0xFFFFFFFFu && length >= 12 && int64_t{fde} + 8 + begin == loc;
}

bool function_at(const Walk& w, uintptr_t at, Function* f) {
  uint32_t lo = 0, hi = w.functions;
  while (hi - lo > 1) {
    const uint32_t mid = lo + (hi - lo) / 2;
    int32_t loc;
    memcpy(&loc, w.table + 12 + 8 * size_t{mid}, 4);
    if (reinterpret_cast<uintptr_t>(w.table) + loc <= at) lo = mid;
    else hi = mid;
  }
  return function_entry(w.table, lo, f) && f->start <= at && at < f->end;
}

bool prefix(uint8_t b) {
  return (b & 0xF0) == 0x40 || b == 0x26 || b == 0x2E || b == 0x36 || b == 0x3E || b == 0x64 || b == 0x65 ||
         b == 0x66 || b == 0x67 || b == 0xF0 || b == 0xF2 || b == 0xF3;
}

void odd(Walk& w, uintptr_t at) {
  if (!w.odd++) w.first_odd = at;
}

void pair(Walk& w, uintptr_t p) {
  if (p < w.f.start || p >= w.f.end) {
    if (!function_at(w, p, &w.f)) {
      w.f = {};
      odd(w, p);
      return;
    }
    w.at = w.last = w.f.start;
    w.lost = false;
  }
  while (!w.lost && w.at < p) {
    const int n = w.length(reinterpret_cast<const uint8_t*>(w.at));
    w.lost = n <= 0 || w.at + n > w.f.end;
    if (!w.lost) {
      w.last = w.at;
      w.at += n;
    }
  }
  if (w.lost || w.at == p) {
    if (!w.lost && w.sites < kMaxSites) g_vex_site_addr[w.sites++] = p;
    else odd(w, p);
    return;
  }
  const uint8_t* b = reinterpret_cast<const uint8_t*>(w.last);
  while (b < reinterpret_cast<const uint8_t*>(p) && prefix(*b)) b++;
  if (w.at == p + kSyscallLength && b == reinterpret_cast<const uint8_t*>(p)) odd(w, p);
}

void scan(Walk& w, uintptr_t lo, uintptr_t hi) {
  const __m128i first = _mm_set1_epi8(0x0F), second = _mm_set1_epi8(0x05);
  uintptr_t p = lo;
  for (; p + 17 <= hi; p += 16) {
    const __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
    const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + 1));
    unsigned mask = static_cast<unsigned>(
        _mm_movemask_epi8(_mm_and_si128(_mm_cmpeq_epi8(a, first), _mm_cmpeq_epi8(b, second))));
    for (; mask; mask &= mask - 1) pair(w, p + __builtin_ctz(mask));
  }
  for (; p + 1 < hi; p++)
    if (reinterpret_cast<const uint8_t*>(p)[0] == 0x0F && reinterpret_cast<const uint8_t*>(p)[1] == 0x05) pair(w, p);
}

bool build_id(uintptr_t base, const ElfW(Phdr)* phdr, size_t phnum, char* out) {
  for (size_t i = 0; i < phnum; i++) {
    if (phdr[i].p_type != PT_NOTE) continue;
    for (uintptr_t at = base + phdr[i].p_vaddr, end = at + phdr[i].p_filesz; end - at >= sizeof(ElfW(Nhdr));) {
      ElfW(Nhdr) note;
      memcpy(&note, reinterpret_cast<const void*>(at), sizeof note);
      const uintptr_t name = at + sizeof note, desc = name + ((note.n_namesz + 3ull) & ~3ull);
      const uintptr_t next = desc + ((note.n_descsz + 3ull) & ~3ull);
      if (next > end) break;
      if (note.n_type == NT_GNU_BUILD_ID && note.n_namesz == 4 && note.n_descsz && note.n_descsz <= 64 &&
          memcmp(reinterpret_cast<const void*>(name), "GNU", 4) == 0) {
        for (uint32_t k = 0; k < note.n_descsz; k++)
          snprintf(out + 2 * k, 3, "%02x", reinterpret_cast<const uint8_t*>(desc)[k]);
        return true;
      }
      at = next;
    }
  }
  return false;
}

bool cached(Walk& w, uintptr_t base, const char* path, const char* key) {
  char text[2048];
  const int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  const ssize_t got = read(fd, text, sizeof text - 1);
  close(fd);
  if (got <= 0) return false;
  text[got] = 0;
  const size_t length = strlen(key);
  if (strncmp(text, key, length) != 0) return false;
  char* at = text + length;
  int listed = 0;
  uint64_t previous = 0;
  while (*at == ' ' && listed < kMaxSites) {
    const uint64_t rva = strtoull(at + 1, &at, 16);
    if (listed++ && rva <= previous) return false;
    previous = rva;
    pair(w, base + rva);
    if (w.sites != listed || memcmp(reinterpret_cast<const void*>(base + rva), "\x0f\x05", 2) != 0) return false;
  }
  return *at == '\n';
}

void remember(uintptr_t base, int sites, const char* path, const char* key) {
  char text[2048], temp[W32_PATH_MAX];
  int used = snprintf(text, sizeof text, "%s", key);
  for (int i = 0; i < sites; i++)
    used += snprintf(text + used, sizeof text - used, " %lx", static_cast<unsigned long>(g_vex_site_addr[i] - base));
  used += snprintf(text + used, sizeof text - used, "\n");
  if (snprintf(temp, sizeof temp, "%s.%d", path, getpid()) >= static_cast<int>(sizeof temp)) return;
  const int fd = open(temp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  if (fd < 0) return;
  const bool written = write(fd, text, static_cast<size_t>(used)) == used;
  close(fd);
  if (!written || rename(temp, path) != 0) unlink(temp);
}

uintptr_t page_of(uint64_t site) { return (site + 1) & ~(kPage - 1); }

bool trap(const uint64_t* sites, int count) {
  const long page = static_cast<long>(page_of(sites[0]));
  if (sys_mprotect(page, kPage, PROT_READ | PROT_WRITE, 0, 0, 0) != 0) return false;
  for (int i = 0; i < count; i++) reinterpret_cast<volatile uint8_t*>(sites[i])[1] = 0x0B;
  return sys_mprotect(page, kPage, PROT_READ | PROT_EXEC, 0, 0, 0) == 0;
}

} //nmspc

uint64_t g_w32_syscall_traps;

extern "C" {

long WINAPI w32_vex_hit(WinExceptionPointers* ep, long) {
  __atomic_add_fetch(&g_w32_syscall_traps, 1, __ATOMIC_RELAXED);
  WinContext* c = ep->context;
  const long nr = static_cast<int>(c->rax);
  c->rax = static_cast<uint64_t>(__w32_syscall_raw(nr, static_cast<long>(c->rdi), static_cast<long>(c->rsi),
                                                   static_cast<long>(c->rdx), static_cast<long>(c->r10),
                                                   static_cast<long>(c->r8), static_cast<long>(c->r9)));
  c->rip += kSyscallLength;
  c->rcx = c->rip;
  c->r11 = c->eflags & ~kResumeFlag;
  c->context_flags |= kContextIntegerControl;
  return kContinueExecution;
}

void w32_init_vex() {
  if (!w32.AddVectoredExceptionHandler(1, reinterpret_cast<void*>(&vex_handler))) {
    w32_debug("w32_vex: AddVectoredExceptionHandler failed");
    return;
  }
  g_installed = true;
}

void w32_vex_trap(uintptr_t base, const ElfW(Phdr)* phdr, size_t phnum) {
  Walk w{};
  uintptr_t lo = 0, hi = 0;
  for (size_t i = 0; i < phnum; i++) {
    if (phdr[i].p_type == PT_GNU_EH_FRAME) w.table = reinterpret_cast<const uint8_t*>(base + phdr[i].p_vaddr);
    if (phdr[i].p_type == PT_LOAD && (phdr[i].p_flags & PF_X) && !hi) {
      lo = base + phdr[i].p_vaddr;
      hi = lo + phdr[i].p_memsz;
    }
  }
  if (w32_boot->size >= sizeof(struct w32boot)) w.length = w32_boot->isa_length;
  if (w.table && w.table[0] == 1 && w.table[2] == 0x03 && w.table[3] == 0x3B) memcpy(&w.functions, w.table + 8, 4);
  Function first, last;
  const bool known =
      w.functions && function_entry(w.table, 0, &first) && function_entry(w.table, w.functions - 1, &last);
  if (known) {
    lo = first.start > lo ? first.start : lo;
    hi = last.end < hi ? last.end : hi;
  }
  if (!g_installed || !w.length || !known || lo >= hi) {
    static const char kUnchecked[] = "[syscalls] cannot check libroblox.so for raw syscalls, they run untrapped\n";
    write(2, kUnchecked, sizeof kUnchecked - 1);
    return;
  }
  const int64_t started = w32_log_wanted() ? w32_monotonic_ns() : 0;
  const char* dir = w32_scan_cache();
  char id[129], key[160], cache[W32_PATH_MAX];
  const bool keyed = dir && build_id(base, phdr, phnum, id);
  if (keyed) {
    snprintf(key, sizeof key, "%016llx %s", static_cast<unsigned long long>(BLOX7_SYSCALL_SCANNER), id);
    snprintf(cache, sizeof cache, "%s/libroblox.so.syscalls", dir);
  }
  const Walk fresh = w;
  const bool hit = keyed && cached(w, base, cache, key);
  if (!hit) {
    w = fresh;
    scan(w, lo, hi);
    if (keyed && !w.odd) remember(base, w.sites, cache, key);
  }
  __atomic_store_n(&g_vex_site_count, w.sites, __ATOMIC_RELEASE);
  int trapped = 0;
  for (int i = 0, n = 1; i < w.sites; i += n, n = 1) {
    while (i + n < w.sites && page_of(g_vex_site_addr[i + n]) == page_of(g_vex_site_addr[i])) n++;
    if (trap(g_vex_site_addr + i, n)) trapped += n;
    else
      for (int k = i; k < i + n; k++) odd(w, g_vex_site_addr[k]);
  }
  if (w.odd) {
    char line[160];
    const int n = snprintf(line, sizeof line,
                           "[syscalls] libroblox.so: %d raw syscalls trapped, %d left alone, first at +0x%lx\n",
                           trapped, w.odd, static_cast<unsigned long>(w.first_odd - base));
    if (n > 0) write(2, line, static_cast<size_t>(n));
  }
  if (w32_log_wanted())
    w32_debug("w32_vex: %d raw syscalls trapped in %lld us%s", trapped,
              static_cast<long long>((w32_monotonic_ns() - started) / 1000), hit ? ", sites from the cache" : "");
}

}
