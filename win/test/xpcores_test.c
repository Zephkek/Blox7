#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#include "../boot/xp.h"

#include <stdio.h>
#include <string.h>

struct leaf { unsigned leaf, part, a, b, c, d; };
struct chip { const char *name; int cpus, cores, packages; unsigned apics[8]; struct leaf leaves[8]; };

#define INTEL(top) {0, 0, top, 0x756e6547, 0x6c65746e, 0x49656e69}
#define AMD(top) {0, 0, top, 0x68747541, 0x444d4163, 0x69746e65}
#define ONE(model, logical, htt) {1, 0, model, (logical) << 16, 0, (htt) << 28}
#define CACHES(cores) {4, 0, ((cores) - 1) << 26 | 0x121, 0, 0, 0}

static const struct chip g_chips[] = {
    {"Pentium 4 without hyperthreading", 1, 1, 1, {0}, {INTEL(3), ONE(0xf29, 1, 0)}},
    {"Pentium 4 with hyperthreading", 2, 1, 1, {0, 1}, {INTEL(5), ONE(0xf43, 2, 1), CACHES(1)}},
    {"the same, limited by the BIOS", 2, 1, 1, {0, 1}, {INTEL(3), ONE(0xf43, 2, 1)}},
    {"Pentium D", 2, 2, 1, {0, 1}, {INTEL(5), ONE(0xf47, 2, 1), CACHES(2)}},
    {"Pentium Extreme Edition 840", 4, 2, 1, {0, 1, 2, 3}, {INTEL(5), ONE(0xf44, 4, 1), CACHES(2)}},
    {"Core 2 Duo", 2, 2, 1, {0, 1}, {INTEL(10), ONE(0x6f6, 2, 1), CACHES(2)}},
    {"Core 2 Quad", 4, 4, 1, {0, 1, 2, 3}, {INTEL(10), ONE(0x6fb, 4, 1), CACHES(4)}},
    {"two Xeon 5160", 4, 4, 2, {0, 1, 6, 7}, {INTEL(10), ONE(0x6f6, 2, 1), CACHES(2)}},
    {"Core i7 920", 8, 4, 1, {0, 1, 2, 3, 4, 5, 6, 7}, {INTEL(11), ONE(0x106a5, 16, 1), CACHES(8), {11, 0, 1, 2, 0x100, 0}, {11, 1, 4, 8, 0x201, 0}}},
    {"Core i5 2500", 4, 4, 1, {0, 2, 4, 6}, {INTEL(13), ONE(0x206a7, 16, 1), CACHES(8), {11, 0, 1, 1, 0x100, 0}, {11, 1, 4, 4, 0x201, 0}}},
    {"Athlon 64", 1, 1, 1, {0}, {AMD(1), ONE(0xf4a, 0, 0), {0x80000000, 0, 0x80000018, 0, 0, 0}, {0x80000008, 0, 0x3028, 0, 0, 0}}},
    {"Athlon 64 X2", 2, 2, 1, {0, 1}, {AMD(1), ONE(0x20fb1, 2, 1), {0x80000000, 0, 0x80000018, 0, 0, 0}, {0x80000008, 0, 0x3028, 0, 1, 0}}},
    {"two Opteron 270", 4, 4, 2, {0, 1, 2, 3}, {AMD(1), ONE(0x20f12, 2, 1), {0x80000000, 0, 0x80000018, 0, 0, 0}, {0x80000008, 0, 0x3028, 0, 1, 0}}},
    {"Phenom II X4", 4, 4, 1, {0, 1, 2, 3}, {AMD(5), ONE(0x100f42, 4, 1), {0x80000000, 0, 0x8000001b, 0, 0, 0}, {0x80000008, 0, 0x3030, 0, 0x2003, 0}}},
    {"Ryzen 3 1300X", 4, 4, 1, {0, 2, 8, 10}, {AMD(13), ONE(0x800f11, 8, 1), {0x80000000, 0, 0x8000001f, 0, 0, 0}, {0x80000008, 0, 0x3030, 0, 0x4003, 0}, {0x8000001e, 0, 0, 0x000, 0, 0}}},
    {"Ryzen 5 2400G", 8, 4, 1, {0, 1, 2, 3, 4, 5, 6, 7}, {AMD(13), ONE(0x810f10, 8, 1), {0x80000000, 0, 0x8000001f, 0, 0, 0}, {0x80000008, 0, 0x3030, 0, 0x3007, 0}, {0x8000001e, 0, 0, 0x100, 0, 0}}},
};

static const struct chip *g_chip;
static int g_cpu;

static void recorded(unsigned leaf, unsigned part, unsigned out[4]) {
    size_t i;
    memset(out, 0, 4 * sizeof out[0]);
    for (i = 0; i < sizeof g_chip->leaves / sizeof g_chip->leaves[0]; i++) {
        const struct leaf *l = &g_chip->leaves[i];
        if (l->leaf != leaf || l->part != part || !(l->a | l->b | l->c | l->d)) continue;
        out[0] = l->a; out[1] = l->b; out[2] = l->c; out[3] = l->d;
        if (leaf == 1) out[1] |= g_chip->apics[g_cpu] << 24;
        if (leaf == 11) out[3] = g_chip->apics[g_cpu];
        return;
    }
}

static int distinct(const unsigned *numbers, int count) {
    int i, k, found = 0;
    for (i = 0; i < count; i++) {
        for (k = 0; k < i && numbers[k] != numbers[i]; k++) {}
        found += k == i;
    }
    return found;
}

static void count_all(BOOL (WINAPI *ask)(PSYSTEM_LOGICAL_PROCESSOR_INFORMATION, PDWORD), int *cores, int *packages, int *threads, int *others) {
    static SYSTEM_LOGICAL_PROCESSOR_INFORMATION list[1024];
    DWORD bytes = sizeof list, i;
    *cores = *packages = *threads = *others = 0;
    if (!ask(list, &bytes)) return;
    for (i = 0; i < bytes / sizeof list[0]; i++) {
        ULONG_PTR m = list[i].ProcessorMask;
        if (list[i].Relationship == RelationProcessorCore) for ((*cores)++; m; m &= m - 1) (*threads)++;
        else if (list[i].Relationship == RelationProcessorPackage) (*packages)++;
        else (*others)++;
    }
}

int main(int argc, char **argv) {
    int failed = 0, right, mine[4], theirs[4];
    size_t n;
    DWORD_PTR process, system, now;
    DWORD bytes = 0;
    if (argc > 1 && !strcmp(argv[1], "one")) SetProcessAffinityMask(GetCurrentProcess(), 1);
    for (n = 0; n < sizeof g_chips / sizeof g_chips[0]; n++) {
        unsigned cores[8], packages[8];
        g_chip = &g_chips[n];
        for (g_cpu = 0; g_cpu < g_chip->cpus; g_cpu++) {
            struct xp_place p;
            xp_place_cpu(recorded, &p);
            cores[g_cpu] = p.apic >> p.core_shift;
            packages[g_cpu] = p.apic >> p.package_shift;
        }
        right = distinct(cores, g_chip->cpus) == g_chip->cores && distinct(packages, g_chip->cpus) == g_chip->packages;
        printf("%s %s: %d threads, %d cores, %d packages\n", right ? "ok  " : "FAIL", g_chip->name, g_chip->cpus, distinct(cores, g_chip->cpus), distinct(packages, g_chip->cpus));
        failed += !right;
    }
    right = !xp_GetLogicalProcessorInformation(NULL, &bytes) && GetLastError() == ERROR_INSUFFICIENT_BUFFER && bytes && bytes % sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION) == 0;
    printf("%s asks for %lu bytes\n", right ? "ok  " : "FAIL", bytes);
    failed += !right;
    count_all(xp_GetLogicalProcessorInformation, &mine[0], &mine[1], &mine[2], &mine[3]);
    count_all(GetLogicalProcessorInformation, &theirs[0], &theirs[1], &theirs[2], &theirs[3]);
    right = mine[0] > 0 && mine[1] > 0 && mine[3] == theirs[3] && (xp_loads() || (mine[0] == theirs[0] && mine[1] == theirs[1] && mine[2] == theirs[2]));
    printf("%s this PC: %d cores, %d packages, %d threads, %d other entries; Windows says %d, %d, %d, %d\n", right ? "ok  " : "FAIL",
           mine[0], mine[1], mine[2], mine[3], theirs[0], theirs[1], theirs[2], theirs[3]);
    failed += !right;
    GetProcessAffinityMask(GetCurrentProcess(), &process, &system);
    now = SetThreadAffinityMask(GetCurrentThread(), process);
    right = now == process;
    printf("%s the thread may run everywhere again\n", right ? "ok  " : "FAIL");
    failed += !right;
    printf("%s\n", failed ? "FAILED" : "all passed");
    return failed != 0;
}
