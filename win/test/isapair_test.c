#include "../boot/isa.c"

#include <stdio.h>
#include <stdlib.h>

typedef struct {
    volatile uint64_t lo __attribute__((aligned(16))), hi;
} pair;
typedef int (*swap_fn)(pair *at, uint64_t *expected, uint64_t lo, uint64_t hi);
typedef DWORD(WINAPI *worker)(void *);

typedef struct node {
    struct node *next;
    volatile LONG64 owner, taken, given;
    char pad[32];
} node;

static const uint8_t g_code_bytes[] = {
    0x53,
    0x49, 0x89, 0xCA,
    0x49, 0x89, 0xD3,
    0x4C, 0x89, 0xC3,
    0x4C, 0x89, 0xC9,
    0x49, 0x8B, 0x03,
    0x49, 0x8B, 0x53, 0x08,
    0xF0, 0x49, 0x0F, 0xC7, 0x0A,
    0x49, 0x89, 0x03,
    0x49, 0x89, 0x53, 0x08,
    0x0F, 0x94, 0xC0,
    0x0F, 0xB6, 0xC0,
    0x5B,
    0xC3,
};
enum { SITE = 20, NODES = 256 };

static uint8_t *g_page;
static swap_fn g_swap;
static volatile LONG g_stop;
static volatile LONG64 g_done, g_tries, g_wrong, g_odd, g_adds, g_looks;
static int g_threads = 8;
static pair g_pair, g_head;
static node g_nodes[NODES];
static uint64_t g_fault[4];

#ifdef BLOX7_ISA_GAP
static volatile DWORD g_sleeper;
static volatile LONG64 g_naps;
static uint32_t g_turn;

void isa_gap(void) {
    if (GetCurrentThreadId() != g_sleeper) return;
    if (++g_turn % 32) SwitchToThread();
    else Sleep(1);
    InterlockedIncrement64(&g_naps);
}
#endif

static uint64_t mix(uint64_t v) {
    v = (v ^ v >> 30) * 0xBF58476D1CE4E5B9ull;
    v = (v ^ v >> 27) * 0x94D049BB133111EBull;
    return v ^ v >> 31;
}

static int unlocked(pair *at, uint64_t *expected, uint64_t lo, uint64_t hi) {
    uint64_t four[4] = {expected[0], expected[1], lo, hi};
    memfault f;
    const uint64_t result = isa_pair((void *)at, four, 0, &f);
    expected[0] = four[0];
    expected[1] = four[1];
    return result == 0;
}

static void load(pair *p, uint64_t seen[2]) {
    seen[0] = seen[1] = 0;
    g_swap(p, seen, 0, 0);
}

static int say(int right, const char *what) {
    printf("%s %s\n", right ? "ok  " : "FAIL", what);
    fflush(stdout);
    return !right;
}

static DWORD WINAPI counts(void *unused) {
    LONG64 done = 0, tries = 0;
    (void)unused;
    while (!g_stop) {
        uint64_t seen[2];
        load(&g_pair, seen);
        if (seen[1] != mix(seen[0])) InterlockedIncrement64(&g_wrong);
        do {
            tries++;
        } while (!g_swap(&g_pair, seen, seen[0] + 1, mix(seen[0] + 1)) &&
                 (seen[1] == mix(seen[0]) || !InterlockedIncrement64(&g_wrong)));
        done++;
    }
    InterlockedExchangeAdd64(&g_done, done);
    InterlockedExchangeAdd64(&g_tries, tries);
    return 0;
}

static DWORD WINAPI both(void *unused) {
    LONG64 done = 0;
    (void)unused;
    while (!g_stop) {
        uint64_t seen[2];
        load(&g_pair, seen);
        done += g_swap(&g_pair, seen, seen[0] + 1, seen[1] + 1);
    }
    InterlockedExchangeAdd64(&g_done, done);
    return 0;
}

static DWORD WINAPI looks(void *unused) {
    LONG64 wrong = 0, odd = 0, all = 0;
    (void)unused;
    while (!g_stop) {
        uint64_t lo = g_pair.lo, hi = g_pair.hi;
        wrong += hi < lo;
        hi = g_pair.hi;
        MemoryBarrier();
        lo = g_pair.lo;
        odd += hi > lo;
        all++;
    }
    InterlockedExchangeAdd64(&g_wrong, wrong);
    InterlockedExchangeAdd64(&g_odd, odd);
    InterlockedExchangeAdd64(&g_looks, all);
    return 0;
}

static DWORD WINAPI lower(void *unused) {
    LONG64 done = 0;
    (void)unused;
    while (!g_stop) {
        uint64_t seen[2];
        load(&g_pair, seen);
        done += g_swap(&g_pair, seen, seen[0] + 1, seen[1]);
    }
    InterlockedExchangeAdd64(&g_done, done);
    return 0;
}

static DWORD WINAPI upper(void *unused) {
    LONG64 done = 0;
    (void)unused;
    while (!g_stop) {
        uint64_t seen[2];
        load(&g_pair, seen);
        done += g_swap(&g_pair, seen, seen[0], seen[1] + 1);
    }
    InterlockedExchangeAdd64(&g_done, done);
    return 0;
}

static void adds(volatile uint64_t *half) {
    LONG64 all = 0;
    while (!g_stop) {
        int i;
        InterlockedIncrement64((volatile LONG64 *)half);
        all++;
        for (i = 0; i < 40; i++) YieldProcessor();
    }
    InterlockedExchangeAdd64(&g_adds, all);
}

static DWORD WINAPI adds_lower(void *unused) {
    (void)unused;
    adds(&g_pair.lo);
    return 0;
}

static DWORD WINAPI adds_upper(void *unused) {
    (void)unused;
    adds(&g_pair.hi);
    return 0;
}

static void push(node *n) {
    uint64_t seen[2];
    load(&g_head, seen);
    do n->next = (node *)(uintptr_t)seen[0];
    while (!g_swap(&g_head, seen, (uint64_t)(uintptr_t)n, (uint32_t)seen[1]));
}

static node *pop(void) {
    uint64_t seen[2];
    node *n;
    load(&g_head, seen);
    do {
        n = (node *)(uintptr_t)seen[0];
        if (!n) return NULL;
    } while (!g_swap(&g_head, seen, (uint64_t)(uintptr_t)n->next, (uint32_t)(seen[1] + 1)));
    return n;
}

static DWORD WINAPI juggles(void *me) {
    const LONG64 self = (LONG64)(uintptr_t)me;
    LONG64 done = 0;
    while (!g_stop) {
        node *held[4];
        int n, i;
        for (n = 0; n < 4 && (held[n] = pop()) != NULL; n++) {
            if (InterlockedExchange64(&held[n]->owner, self)) InterlockedIncrement64(&g_wrong);
            if (InterlockedIncrement64(&held[n]->taken) != held[n]->given) InterlockedIncrement64(&g_wrong);
        }
        for (i = 0; i < n; i++) {
            if (InterlockedIncrement64(&held[i]->given) != held[i]->taken + 1) InterlockedIncrement64(&g_wrong);
            if (InterlockedExchange64(&held[i]->owner, 0) != self) InterlockedIncrement64(&g_wrong);
            push(held[i]);
        }
        done += n;
    }
    InterlockedExchangeAdd64(&g_done, done);
    return 0;
}

static double run_all(worker first, worker second, double seconds) {
    HANDLE threads[64];
    LARGE_INTEGER begin, end, per;
    int i;
    g_stop = 0;
    g_done = g_tries = g_wrong = g_odd = g_adds = g_looks = 0;
    QueryPerformanceFrequency(&per);
    QueryPerformanceCounter(&begin);
    for (i = 0; i < g_threads; i++) {
        DWORD id = 0;
        threads[i] = CreateThread(NULL, 0, second && i % 2 ? second : first, (void *)(uintptr_t)(i + 1), 0, &id);
#ifdef BLOX7_ISA_GAP
        if (!i) g_sleeper = id;
#endif
    }
    Sleep((DWORD)(seconds * 1000));
    g_stop = 1;
    WaitForMultipleObjects((DWORD)g_threads, threads, TRUE, INFINITE);
    QueryPerformanceCounter(&end);
    for (i = 0; i < g_threads; i++) CloseHandle(threads[i]);
    return (double)(end.QuadPart - begin.QuadPart) / (double)per.QuadPart;
}

static int list_of(int nodes, double seconds) {
    char line[320];
    LONG64 taken = 0, given = 0;
    double took;
    int i, there = 0, uneven = 0;
    node *n;
    memset(g_nodes, 0, sizeof g_nodes);
    g_head.lo = g_head.hi = 0;
    for (i = 0; i < nodes; i++) {
        g_nodes[i].given = 1;
        push(&g_nodes[i]);
    }
    took = run_all(juggles, NULL, seconds);
    while (there <= nodes && (n = pop()) != NULL) {
        there++;
        n->taken++;
    }
    for (i = 0; i < nodes; i++) {
        uneven += g_nodes[i].taken != g_nodes[i].given;
        taken += g_nodes[i].taken;
        given += g_nodes[i].given;
    }
    _snprintf(line, sizeof line,
              "a list of %d like Roblox's: %.0f s, %.2f million nodes a second, taken %lld times and given back %lld times, "
              "%d uneven, %d of %d there at the end, %lld wrong owners or counts",
              nodes, took, (double)g_done / took / 1e6, taken, given, uneven, there, nodes, g_wrong);
    return say(there == nodes && !uneven && !g_wrong && (uint32_t)g_head.hi == (uint32_t)taken, line);
}

static int hammer(double seconds) {
    char line[320];
    double took;
    int failed = 0;
    g_pair.lo = 0;
    g_pair.hi = mix(0);
    took = run_all(counts, NULL, seconds);
    _snprintf(line, sizeof line,
              "%d threads count in one pair: %.0f s, %.1f million a second, %.2f tries each, %lld halves that don't belong "
              "together",
              g_threads, took, (double)g_done / took / 1e6, (double)g_tries / (double)g_done, g_wrong);
    failed += say((LONG64)g_pair.lo == g_done && g_pair.hi == mix(g_pair.lo) && !g_wrong, line);
    g_pair.lo = g_pair.hi = 0;
    run_all(both, looks, seconds);
    _snprintf(line, sizeof line,
              "%lld looks with 8 byte loads: lower half first, %lld saw an upper half older than the lower one; upper half "
              "first, %lld saw one that is newer",
              g_looks, g_wrong, g_odd);
    failed += say((LONG64)g_pair.lo == g_done && (LONG64)g_pair.hi == g_done && !g_wrong, line);
    g_pair.lo = g_pair.hi = 0;
    run_all(lower, adds_upper, seconds);
    _snprintf(line, sizeof line, "%lld swaps, 8 byte instructions add to the upper half %lld times meanwhile: nothing lost",
              g_done, g_adds);
    failed += say((LONG64)g_pair.lo == g_done && (LONG64)g_pair.hi == g_adds && g_done > 0, line);
    g_pair.lo = g_pair.hi = 0;
    run_all(upper, adds_lower, seconds);
    _snprintf(line, sizeof line, "%lld swaps, 8 byte instructions add to the lower half %lld times meanwhile: nothing lost",
              g_done, g_adds);
    failed += say((LONG64)g_pair.hi == g_done && (LONG64)g_pair.lo == g_adds && g_done > 0, line);
    failed += list_of(3, seconds);
    failed += list_of(NODES, seconds);
    return failed;
}

static LONG CALLBACK catches(EXCEPTION_POINTERS *e) {
    CONTEXT *c = e->ContextRecord;
    const uint64_t from = (uint64_t)(uintptr_t)g_page;
    if (e->ExceptionRecord->ExceptionCode != STATUS_ACCESS_VIOLATION || c->Rip < from ||
        c->Rip >= from + sizeof g_code_bytes)
        return EXCEPTION_CONTINUE_SEARCH;
    g_fault[0] = e->ExceptionRecord->ExceptionInformation[0];
    g_fault[1] = e->ExceptionRecord->ExceptionInformation[1];
    g_fault[2] = c->Rip - from;
    g_fault[3] = c->Rax ^ c->Rdx ^ c->Rbx ^ c->Rcx ^ (c->EFlags & 0x8D5);
    c->Rip = from + SITE + 5;
    return EXCEPTION_CONTINUE_EXECUTION;
}

static void faults(uint64_t out[4][4]) {
    uint8_t *shut = VirtualAlloc(NULL, 12288, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    pair *at[4] = {(pair *)(void *)(shut + 8), (pair *)(void *)(shut + 4096), (pair *)(void *)(shut + 8192),
                   (pair *)(uintptr_t)0x4141414141414140ull};
    void *h = AddVectoredExceptionHandler(0, catches);
    DWORD old;
    int i;
    VirtualProtect(shut + 4096, 4096, PAGE_READONLY, &old);
    VirtualProtect(shut + 8192, 4096, PAGE_NOACCESS, &old);
    for (i = 0; i < 4; i++) {
        uint64_t seen[2] = {5, 6};
        memset(g_fault, 0xEE, sizeof g_fault);
        g_swap(at[i], seen, 7, 9);
        memcpy(out[i], g_fault, sizeof g_fault);
        if (i < 3) out[i][1] -= out[i][1] == ~0ull ? 0 : (uint64_t)(uintptr_t)shut;
    }
    RemoveVectoredExceptionHandler(h);
    VirtualFree(shut, 0, MEM_RELEASE);
}

static double cost(void) {
    LARGE_INTEGER begin, end, per;
    uint64_t seen[2] = {0, 0};
    pair p = {0, 0};
    int i;
    enum { TIMES = 3000000 };
    QueryPerformanceFrequency(&per);
    QueryPerformanceCounter(&begin);
    for (i = 0; i < TIMES; i++) g_swap(&p, seen, (uint64_t)i, (uint64_t)i);
    QueryPerformanceCounter(&end);
    return (double)(end.QuadPart - begin.QuadPart) * 1e9 / (double)per.QuadPart / TIMES;
}

static int replaced(void) {
    static const char *const names[] = {"an address that isn't a multiple of 16", "a page that may only be read",
                                        "a page nobody may touch", "an address no pointer can have"};
    const uint64_t site = (uint64_t)(uintptr_t)g_page + SITE;
    uint64_t real[4][4], ours[4][4];
    double native = cost();
    char line[256];
    insn in;
    int failed = 0, i;
    faults(real);
    g_missing = G_CX16;
    g_shutdown = (shutdown_fn)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlDllShutdownInProgress");
    g_veh = AddVectoredExceptionHandler(1, veh);
    code_range((uintptr_t)g_page, (uintptr_t)g_page, (uintptr_t)g_page + 4096, "pair");
    failed += say(decode(g_page + SITE, site, &in) && in.len == 5 && patch(site, &in, -1) && g_page[SITE] == 0xE9,
                  "the instruction is replaced");
    faults(ours);
    for (i = 0; i < 4; i++) {
        _snprintf(line, sizeof line, "%s: %s at %llx, like the processor", names[i], ours[i][0] ? "a write" : "a read",
                  ours[i][1]);
        failed += say(!memcmp(real[i], ours[i], sizeof real[i]), line);
    }
    printf("     %.1f ns a call, %.1f for the processor's own\n", cost(), native);
    return failed;
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "replaced";
    const double seconds = argc > 2 ? atof(argv[2]) : 3;
    int failed = 0;
    if (argc > 3) g_threads = atoi(argv[3]);
    if (argc > 4) SetProcessAffinityMask(GetCurrentProcess(), (DWORD_PTR)strtoull(argv[4], NULL, 0));
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    g_page = VirtualAlloc(NULL, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    memcpy(g_page, g_code_bytes, sizeof g_code_bytes);
    g_swap = (swap_fn)(void *)g_page;
    if (!strcmp(mode, "unlocked")) g_swap = unlocked;
    else if (strcmp(mode, "native")) failed = replaced();
    failed += hammer(seconds);
#ifdef BLOX7_ISA_GAP
    printf("     one thread slept %lld times between the halves\n", g_naps);
#endif
    printf("%s\n", failed ? "FAILED" : "all passed");
    return failed != 0;
}
