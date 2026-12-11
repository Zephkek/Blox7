#include "../boot/isa.c"

#include <stdio.h>
#include <stdlib.h>

typedef struct {
    uint8_t *code, *arena[64], *recs[64];
    size_t used[64], nrec[64];
    uint8_t *base[64];
    int narenas;
    slot *slots;
    size_t cap;
} image;

static uint8_t *g_file, *g_at;
static uintptr_t g_lo, g_hi;
static size_t g_top;
static int g_failures;

static void check(int ok, const char *what) {
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) g_failures++;
}

static int load(const char *path) {
    FILE *f = fopen(path, "rb");
    long long size;
    if (!f) return 0;
    _fseeki64(f, 0, SEEK_END);
    size = _ftelli64(f);
    _fseeki64(f, 0, SEEK_SET);
    g_file = malloc((size_t)size);
    if (!g_file || fread(g_file, 1, (size_t)size, f) != (size_t)size) return 0;
    fclose(f);
    return 1;
}

static int map(void) {
    uint64_t phoff;
    uint16_t phnum, i;
    memcpy(&phoff, g_file + 0x20, 8);
    memcpy(&phnum, g_file + 0x38, 2);
    for (i = 0; i < phnum; i++) {
        const elfphdr *ph = (const elfphdr *)(g_file + phoff) + i;
        if (ph->type == 1 && ph->vaddr + ph->memsz > g_top) g_top = ph->vaddr + ph->memsz;
    }
    uint8_t *at = VirtualAlloc(g_at, g_top, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if (!at || (g_at && at != g_at)) {
        printf("cannot map the elf at %p again\n", (void *)g_at);
        return 0;
    }
    g_at = at;
    for (i = 0; i < phnum; i++) {
        const elfphdr *ph = (const elfphdr *)(g_file + phoff) + i;
        if (ph->type != 1) continue;
        memcpy(g_at + ph->vaddr, g_file + ph->offset, (size_t)ph->filesz);
        if (ph->flags & 1) {
            g_lo = (uintptr_t)g_at + (ph->vaddr & ~0xFFFull);
            g_hi = (uintptr_t)g_at + ((ph->vaddr + ph->memsz + 0xFFF) & ~0xFFFull);
        }
    }
    return 1;
}

static void unmap(void) {
    int a;
    for (a = 0; a < g_narenas; a++) {
        VirtualFree(g_arenas[a].base, 0, MEM_RELEASE);
        if (g_arenas[a].recs) HeapFree(GetProcessHeap(), 0, g_arenas[a].recs);
        memset(&g_arenas[a], 0, sizeof g_arenas[a]);
    }
    g_narenas = 0;
    if (g_slots) VirtualFree(g_slots, 0, MEM_RELEASE);
    g_slots = NULL;
    g_cap = g_used = 0;
    g_ncode = 0;
    VirtualFree(g_at, 0, MEM_RELEASE);
}

static void take(image *m) {
    int a;
    memset(m, 0, sizeof *m);
    m->code = malloc(g_hi - g_lo);
    memcpy(m->code, (void *)g_lo, g_hi - g_lo);
    m->narenas = g_narenas;
    for (a = 0; a < g_narenas; a++) {
        m->base[a] = g_arenas[a].base;
        m->used[a] = g_arenas[a].used;
        m->nrec[a] = g_arenas[a].nrec;
        m->arena[a] = malloc(ARENA_SIZE);
        memcpy(m->arena[a], g_arenas[a].base, ARENA_SIZE);
        m->recs[a] = malloc(g_arenas[a].nrec * sizeof(stubrec) + 1);
        memcpy(m->recs[a], g_arenas[a].recs, g_arenas[a].nrec * sizeof(stubrec));
    }
    m->cap = g_cap;
    m->slots = malloc(g_cap * sizeof(slot) + 1);
    if (g_cap) memcpy(m->slots, g_slots, g_cap * sizeof(slot));
}

static int same(const image *x, const image *y) {
    int a;
    if (memcmp(x->code, y->code, g_hi - g_lo) || x->narenas != y->narenas || x->cap != y->cap) return 0;
    if (x->cap && memcmp(x->slots, y->slots, x->cap * sizeof(slot))) return 0;
    for (a = 0; a < x->narenas; a++)
        if (x->base[a] != y->base[a] || x->used[a] != y->used[a] || x->nrec[a] != y->nrec[a] ||
            memcmp(x->arena[a], y->arena[a], ARENA_SIZE) || memcmp(x->recs[a], y->recs[a], x->nrec[a] * sizeof(stubrec)))
            return 0;
    return 1;
}

static void drop(image *m) {
    int a;
    free(m->code);
    free(m->slots);
    for (a = 0; a < m->narenas; a++) {
        free(m->arena[a]);
        free(m->recs[a]);
    }
}

static int start(const char *elf, const uint16_t *saved, image *m, double *ms) {
    LARGE_INTEGER f, t0, t1;
    int state;
    if (!map()) return -1;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    state = saved ? code_range_saved((uintptr_t)g_at, g_lo, g_hi, elf, saved) : (code_range((uintptr_t)g_at, g_lo, g_hi, elf), -1);
    QueryPerformanceCounter(&t1);
    if (ms) *ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart;
    take(m);
    unmap();
    return state;
}

static uint8_t *read_list(const wchar_t *path, scankey *k, size_t *bytes) {
    HANDLE f = CreateFileW(path, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    uint8_t *bits = NULL;
    DWORD got = 0;
    if (f == INVALID_HANDLE_VALUE) return NULL;
    if (ReadFile(f, k, sizeof *k, &got, NULL) && got == sizeof *k) {
        *bytes = (k->count + 7) / 8;
        bits = malloc(*bytes);
        if (bits && (!ReadFile(f, bits, (DWORD)*bytes, &got, NULL) || got != *bytes)) {
            free(bits);
            bits = NULL;
        }
    }
    CloseHandle(f);
    return bits;
}

static int overwrite(const wchar_t *path, size_t at, const uint8_t *data, size_t n) {
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    DWORD put = 0;
    int ok = f != INVALID_HANDLE_VALUE && SetFilePointer(f, (LONG)at, NULL, FILE_BEGIN) == at &&
             WriteFile(f, data, (DWORD)n, &put, NULL) && put == n;
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    return ok;
}

static int list_one_more(const wchar_t *path) {
    scankey k;
    size_t bytes = 0;
    uint8_t *bits = read_list(path, &k, &bytes);
    uint32_t i;
    int done = 0;
    for (i = 0; bits && i < k.count && !done; i++)
        if (!(bits[i >> 3] >> (i & 7) & 1)) {
            bits[i >> 3] |= (uint8_t)(1u << (i & 7));
            done = 1;
        }
    done = done && save_scan((const uint16_t *)path, &k, bits, bytes);
    free(bits);
    return done;
}

static int list_one_less(const wchar_t *path) {
    scankey k;
    size_t bytes = 0, i;
    uint8_t *bits = read_list(path, &k, &bytes);
    int done = bits ? -1 : 0;
    for (i = bytes; bits && i > 0 && done < 0; i--)
        if (bits[i - 1]) {
            bits[i - 1] &= (uint8_t)(bits[i - 1] - 1);
            done = overwrite(path, sizeof k + i - 1, bits + i - 1, 1);
        }
    free(bits);
    return done;
}

static int zero_second_half(const wchar_t *path) {
    scankey k;
    size_t bytes = 0, i;
    uint8_t *bits = read_list(path, &k, &bytes);
    int listed = 0, done = 0;
    for (i = bytes / 2; bits && i < bytes; i++) listed |= bits[i] != 0;
    if (bits) {
        memset(bits, 0, bytes);
        done = listed ? overwrite(path, sizeof k + bytes / 2, bits, bytes - bytes / 2) : -1;
    }
    free(bits);
    return done;
}

static void damaged(const char *elf, const wchar_t *saved, int changed, const image *full, const char *what) {
    image other;
    int state;
    if (changed < 0) {
        printf("skip  %s (no function has work there)\n", what);
        return;
    }
    state = changed ? start(elf, (const uint16_t *)saved, &other, NULL) : -2;
    check(state == W32BOOT_ISA_SAVED && same(full, &other), what);
    if (changed) drop(&other);
}

static void profile(const char *name) {
    g_missing = !strcmp(name, "k10")                                 ? G_SSSE3 | G_SSE41 | G_SSE42
                : !strcmp(name, "k8") || !strcmp(name, "netburst") ? G_SSSE3 | G_SSE41 | G_SSE42 | G_POPCNT
                : !strcmp(name, "popcnt")                          ? G_POPCNT
                : !strcmp(name, "gs")                              ? 0
                                                                   : G_SSE41 | G_SSE42 | G_POPCNT;
    g_prefetchw = !strcmp(name, "netburst");
    g_fs_gs = !strcmp(name, "gs") || !strcmp(name, "netburst");
    g_pshufb = !(g_missing & G_SSSE3);
    g_slow_unaligned = 1;
    g_lahf = 1;
}

int main(int argc, char **argv) {
    static const char *const profiles[] = {"penryn", "k10", "popcnt", "k8", "gs", "netburst"};
    wchar_t saved[MAX_PATH];
    DWORD thread_slot = TlsAlloc(), guard_slot = TlsAlloc();
    size_t p;
    char line[256];
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc < 3 || !load(argv[1]) || !MultiByteToWideChar(CP_UTF8, 0, argv[2], -1, saved, MAX_PATH)) {
        printf("usage: isasaved <elf> <file for the saved scan>\n");
        return 2;
    }
    TlsSetValue(thread_slot, (void *)(uintptr_t)0x7EADull);
    TlsSetValue(guard_slot, (void *)(uintptr_t)0x6A2Dull);
    g_fs_disp[0] = W32BOOT_TEB_TLS_SLOTS + 8 * W32BOOT_TLS_SLOT;
    g_fs_disp[1] = W32BOOT_TEB_TLS_SLOTS + 8 * thread_slot;
    g_fs_disp[2] = W32BOOT_TEB_TLS_SLOTS + 8 * guard_slot;
    for (p = 0; p < sizeof profiles / sizeof profiles[0]; p++) {
        image full, other;
        double full_ms = 0, reused_ms = 0;
        int state, plain_same, stale;
        profile(profiles[p]);
        DeleteFileW(saved);
        start(argv[1], NULL, &other, NULL);
        state = start(argv[1], (const uint16_t *)saved, &full, &full_ms);
        plain_same = same(&other, &full);
        drop(&other);
        snprintf(line, sizeof line, "%s: the first start scans everything and saves the list", profiles[p]);
        check(state == W32BOOT_ISA_SAVED && plain_same, line);
        state = start(argv[1], (const uint16_t *)saved, &other, &reused_ms);
        snprintf(line, sizeof line, "%s: the next start reuses it, every byte the same (%.1f ms, %.1f ms with the list)",
                 profiles[p], full_ms, reused_ms);
        check(state == W32BOOT_ISA_REUSED && same(&full, &other), line);
        drop(&other);
        snprintf(line, sizeof line, "%s: a list missing a function that has work is not used", profiles[p]);
        damaged(argv[1], saved, list_one_less(saved), &full, line);
        snprintf(line, sizeof line, "%s: a list whose second half reads back as zeros is not used", profiles[p]);
        damaged(argv[1], saved, zero_second_half(saved), &full, line);
        stale = list_one_more(saved);
        state = stale ? start(argv[1], (const uint16_t *)saved, &other, NULL) : -2;
        if (stale) drop(&other);
        snprintf(line, sizeof line, "%s: a list naming a function with nothing to do is caught", profiles[p]);
        check(state == W32BOOT_ISA_STALE, line);
        state = start(argv[1], (const uint16_t *)saved, &other, NULL);
        snprintf(line, sizeof line, "%s: the rewritten list is exact again", profiles[p]);
        check(state == W32BOOT_ISA_REUSED && same(&full, &other), line);
        drop(&other);
        drop(&full);
        g_missing ^= G_POPCNT;
        g_fs_gs ^= 1;
        state = start(argv[1], (const uint16_t *)saved, &other, NULL);
        drop(&other);
        snprintf(line, sizeof line, "%s: a list from another cpu is not used", profiles[p]);
        check(state == W32BOOT_ISA_SAVED, line);
    }
    DeleteFileW(saved);
    printf("%s\n", g_failures ? "FAILED" : "ok");
    return g_failures ? 1 : 0;
}
