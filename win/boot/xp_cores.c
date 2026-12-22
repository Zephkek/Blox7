#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#include "xp.h"

#include <cpuid.h>
#include <string.h>

#define MOST_CPUS 64
#define HTT (1u << 28)

typedef SYSTEM_LOGICAL_PROCESSOR_INFORMATION entry;
typedef BOOL (WINAPI *cores_fn)(entry *, DWORD *);

static SRWLOCK g_lock;
static entry *g_list;
static DWORD g_bytes;

static int bits_for(unsigned count) {
    int bits = 0;
    while (bits < 31 && (1u << bits) < count) bits++;
    return bits;
}

static void place_amd(xp_cpuid_fn cpuid, const unsigned one[4], unsigned logical, struct xp_place *p) {
    const unsigned base = (one[0] >> 8) & 15, family = base == 15 ? base + ((one[0] >> 20) & 255) : base;
    unsigned more[4], extended;
    cpuid(0x80000000, 0, more);
    extended = more[0];
    p->core_shift = 0;
    p->package_shift = bits_for(logical);
    if (extended >= 0x80000008) {
        cpuid(0x80000008, 0, more);
        p->package_shift = (more[2] >> 12) & 15 ? (int)((more[2] >> 12) & 15) : bits_for((more[2] & 255) + 1);
    }
    if (family >= 0x17 && extended >= 0x8000001E) {
        cpuid(0x8000001E, 0, more);
        p->core_shift = bits_for(((more[1] >> 8) & 255) + 1);
    }
}

void xp_place_cpu(xp_cpuid_fn cpuid, struct xp_place *p) {
    unsigned zero[4], one[4], more[4], logical, cores = 1;
    cpuid(0, 0, zero);
    cpuid(1, 0, one);
    logical = one[3] & HTT ? (one[1] >> 16) & 255 : 1;
    if (!logical) logical = 1;
    p->apic = one[1] >> 24;
    if (!memcmp(&zero[1], "Auth", 4) || !memcmp(&zero[1], "Hygo", 4)) {
        place_amd(cpuid, one, logical, p);
        return;
    }
    if (zero[0] >= 11) {
        cpuid(11, 0, more);
        if (more[1] & 0xffff) {
            p->apic = more[3];
            p->core_shift = p->package_shift = (int)(more[0] & 31);
            cpuid(11, 1, more);
            if (more[1] & 0xffff) p->package_shift = (int)(more[0] & 31);
            return;
        }
    }
    if (zero[0] >= 4) {
        cpuid(4, 0, more);
        if (more[0] & 31) cores = (more[0] >> 26) + 1;
    }
    p->core_shift = bits_for(logical > cores ? logical / cores : 1);
    p->package_shift = bits_for(logical);
    if (p->package_shift < p->core_shift) p->package_shift = p->core_shift;
}

static void ask(unsigned leaf, unsigned part, unsigned out[4]) {
    __cpuid_count(leaf, part, out[0], out[1], out[2], out[3]);
}

static DWORD group(const struct xp_place *places, ULONG_PTR cpus, BOOL packages, entry *out) {
    ULONG_PTR left = cpus;
    DWORD count = 0;
    int first, i;
    for (first = 0; first < MOST_CPUS; first++) {
        const int shift = packages ? places[first].package_shift : places[first].core_shift;
        ULONG_PTR mask = 0;
        if (!((left >> first) & 1)) continue;
        for (i = first; i < MOST_CPUS; i++)
            if (((left >> i) & 1) && places[i].apic >> shift == places[first].apic >> shift) mask |= (ULONG_PTR)1 << i;
        left &= ~mask;
        out[count].ProcessorMask = mask;
        out[count].Relationship = packages ? RelationProcessorPackage : RelationProcessorCore;
        if (!packages) out[count].ProcessorCore.Flags = (mask & (mask - 1)) != 0;
        count++;
    }
    return count;
}

static void read_list(cores_fn windows) {
    struct xp_place places[MOST_CPUS];
    HANDLE thread = GetCurrentThread();
    ULONG_PTR process = 0, cpus = 0, before = 0, missed = 0;
    DWORD bytes = 0, count, i, known = MOST_CPUS;
    entry *theirs, *list;
    windows(NULL, &bytes);
    if (!bytes || !GetProcessAffinityMask(GetCurrentProcess(), &process, &cpus)) return;
    theirs = HeapAlloc(GetProcessHeap(), 0, bytes);
    list = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 2 * MOST_CPUS * sizeof *list + bytes);
    if (theirs && list && windows(theirs, &bytes)) {
        for (i = 0; i < MOST_CPUS; i++) {
            const ULONG_PTR cpu = (ULONG_PTR)1 << i, last = cpus & cpu ? SetThreadAffinityMask(thread, cpu) : 0;
            if (last) xp_place_cpu(ask, &places[i]);
            else missed |= cpus & cpu;
            if (!before) before = last;
            if (last && known == MOST_CPUS) known = i;
        }
        if (before) SetThreadAffinityMask(thread, before);
        for (i = 0; i < MOST_CPUS && known < MOST_CPUS; i++) {
            if (!((missed >> i) & 1)) continue;
            places[i] = places[known];
            places[i].apic = i;
        }
        if (known < MOST_CPUS && (!missed || places[known].core_shift == 0)) {
            count = group(places, cpus, FALSE, list);
            count += group(places, cpus, TRUE, list + count);
            for (i = 0; i < bytes / sizeof *theirs; i++)
                if (theirs[i].Relationship != RelationProcessorCore && theirs[i].Relationship != RelationProcessorPackage)
                    list[count++] = theirs[i];
            g_bytes = count * sizeof *list;
            g_list = list;
            list = NULL;
        }
    }
    if (theirs) HeapFree(GetProcessHeap(), 0, theirs);
    if (list) HeapFree(GetProcessHeap(), 0, list);
}

BOOL WINAPI xp_GetLogicalProcessorInformation(PSYSTEM_LOGICAL_PROCESSOR_INFORMATION out, PDWORD length) {
    const cores_fn windows = (cores_fn)(void *)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetLogicalProcessorInformation");
    BOOL enough;
    xp_AcquireSRWLockExclusive(&g_lock);
    if (!g_list) read_list(windows);
    xp_ReleaseSRWLockExclusive(&g_lock);
    if (!g_list) return windows(out, length);
    enough = out && *length >= g_bytes;
    if (enough) memcpy(out, g_list, g_bytes);
    else SetLastError(ERROR_INSUFFICIENT_BUFFER);
    *length = g_bytes;
    return enough;
}
