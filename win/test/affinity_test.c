#define _GNU_SOURCE
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

void* __w32_pe_open(const char* utf8_path);
void* __w32_pe_symbol(void* module, const char* name);

typedef void*(__attribute__((ms_abi)) * CurrentProcessFn)(void);
typedef int(__attribute__((ms_abi)) * GetAffinityFn)(void*, uintptr_t*, uintptr_t*);
typedef int(__attribute__((ms_abi)) * SetAffinityFn)(void*, uintptr_t);

static int g_failed;

static void expect(int ok, const char* what) {
  if (!ok) {
    printf("FAILED: %s\n", what);
    g_failed = 1;
  }
}

static uintptr_t linux_mask(int* count) {
  cpu_set_t set;
  CPU_ZERO(&set);
  if (sched_getaffinity(0, sizeof set, &set) != 0) return 0;
  uintptr_t mask = 0;
  for (int cpu = 0; cpu < 64; cpu++)
    if (CPU_ISSET(cpu, &set)) mask |= (uintptr_t)1 << cpu;
  *count = CPU_COUNT(&set);
  return mask;
}

int main(void) {
  void* kernel32 = __w32_pe_open("kernel32.dll");
  CurrentProcessFn current = (CurrentProcessFn)__w32_pe_symbol(kernel32, "GetCurrentProcess");
  GetAffinityFn get = (GetAffinityFn)__w32_pe_symbol(kernel32, "GetProcessAffinityMask");
  SetAffinityFn set = (SetAffinityFn)__w32_pe_symbol(kernel32, "SetProcessAffinityMask");
  if (!current || !get || !set) {
    printf("FAILED: no affinity functions in kernel32\n");
    return 1;
  }
  uintptr_t process = 0, system = 0;
  get(current(), &process, &system);
  const long online = sysconf(_SC_NPROCESSORS_ONLN);
  int count = 0;
  const uintptr_t before = linux_mask(&count);
  printf("process mask %#llx, system mask %#llx, sched_getaffinity %#llx (%d cpus), %ld online\n",
         (unsigned long long)process, (unsigned long long)system, (unsigned long long)before, count, online);
  expect(before != 0 && (before & ~process) == 0, "sched_getaffinity lists only cpus the process may run on");
  uintptr_t pair = 0;
  for (int cpu = 0, picked = 0; cpu < 64 && picked < 2; cpu++) {
    if (process >> cpu & 1) {
      pair |= (uintptr_t)1 << cpu;
      picked++;
    }
  }
  if (pair != process && set(current(), pair)) {
    const uintptr_t narrowed = linux_mask(&count);
    printf("after SetProcessAffinityMask(%#llx): sched_getaffinity %#llx (%d cpus), %ld online\n", (unsigned long long)pair,
           (unsigned long long)narrowed, count, sysconf(_SC_NPROCESSORS_ONLN));
    expect(narrowed == pair && count == 2, "sched_getaffinity follows the process affinity");
    expect(sysconf(_SC_NPROCESSORS_ONLN) == online, "the online cpu count ignores affinity like linux");
    set(current(), process);
    expect(linux_mask(&count) == before, "sched_getaffinity follows the affinity back");
  } else {
    printf("one cpu or no affinity change allowed, skipped the narrowing check\n");
  }
  printf(g_failed ? "FAILED\n" : "affinity checks passed\n");
  return g_failed;
}
