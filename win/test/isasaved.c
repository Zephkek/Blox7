#include <windows.h>

static int g_read_fails;

static BOOL WINAPI read_or_fail(HANDLE f, LPVOID to, DWORD n, LPDWORD got, LPOVERLAPPED o) {
    if (g_read_fails && !--g_read_fails) {
        SetLastError(ERROR_LOCK_VIOLATION);
        return FALSE;
    }
    return ReadFile(f, to, n, got, o);
}

#define ReadFile read_or_fail
#include "../boot/isa.c"

#include <stdio.h>
#include <stdlib.h>

typedef struct {
    uint8_t *code, *arena[64], *recs[64];
    size_t used[64], nrec[64], nused;
    uint8_t *base[64];
    int narenas;
    slot *slots;
    size_t cap;
} image;

typedef struct {
    uint8_t *data;
    size_t size, bytes, n;
    scankey *k;
    plan *p;
    uint8_t *bits;
} savefile;

static savefile g_clean;
static uint8_t *g_file, *g_at, *g_pristine, *g_rewritten, *g_full;
static uintptr_t g_lo, g_hi;
static size_t g_top;
static int g_failures;

static void *big(size_t n) { return VirtualAlloc(NULL, n + 1, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); }

static void unbig(void *p) {
    if (p) VirtualFree(p, 0, MEM_RELEASE);
}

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
    uint8_t *at;
    memcpy(&phoff, g_file + 0x20, 8);
    memcpy(&phnum, g_file + 0x38, 2);
    for (i = 0; i < phnum; i++) {
        const elfphdr *ph = (const elfphdr *)(g_file + phoff) + i;
        if (ph->type == 1 && ph->vaddr + ph->memsz > g_top) g_top = ph->vaddr + ph->memsz;
    }
    if (!g_at) g_at = VirtualAlloc(NULL, g_top, MEM_RESERVE | MEM_TOP_DOWN, PAGE_EXECUTE_READWRITE);
    at = g_at ? VirtualAlloc(g_at, g_top, MEM_COMMIT, PAGE_EXECUTE_READWRITE) : NULL;
    if (at != g_at || !at) {
        printf("cannot map the elf at %p again\n", (void *)g_at);
        exit(2);
    }
    for (i = 0; i < phnum; i++) {
        const elfphdr *ph = (const elfphdr *)(g_file + phoff) + i;
        if (ph->type != 1) continue;
        memcpy(g_at + ph->vaddr, g_file + ph->offset, (size_t)ph->filesz);
        if (ph->flags & 1) {
            g_lo = (uintptr_t)g_at + (ph->vaddr & ~0xFFFull);
            g_hi = (uintptr_t)g_at + ((ph->vaddr + ph->memsz + 0xFFF) & ~0xFFFull);
        }
    }
    if (!g_pristine) {
        g_pristine = big(g_hi - g_lo);
        memcpy(g_pristine, (void *)g_lo, g_hi - g_lo);
    }
    return 1;
}

static void fill_arenas(int left) {
    int a;
    g_full = VirtualAlloc(NULL, ARENA_SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    for (a = 0; a < 64 - left; a++) {
        g_arenas[a].base = g_full;
        g_arenas[a].used = ARENA_SIZE;
    }
    g_narenas = 64 - left;
}

static void unmap(void) {
    int a;
    for (a = 0; a < g_narenas; a++) {
        if (g_arenas[a].base != g_full) VirtualFree(g_arenas[a].base, 0, MEM_RELEASE);
        if (g_arenas[a].recs) HeapFree(GetProcessHeap(), 0, g_arenas[a].recs);
        memset(&g_arenas[a], 0, sizeof g_arenas[a]);
    }
    if (g_full) VirtualFree(g_full, 0, MEM_RELEASE);
    g_full = NULL;
    g_narenas = 0;
    if (g_slots) VirtualFree(g_slots, 0, MEM_RELEASE);
    g_slots = NULL;
    g_cap = g_used = 0;
    g_ncode = 0;
    VirtualFree(g_at, g_top, MEM_DECOMMIT);
}

static void take(image *m) {
    int a;
    memset(m, 0, sizeof *m);
    m->code = big(g_hi - g_lo);
    memcpy(m->code, (void *)g_lo, g_hi - g_lo);
    m->narenas = g_narenas;
    for (a = 0; a < g_narenas; a++) {
        m->base[a] = g_arenas[a].base;
        m->used[a] = g_arenas[a].used;
        m->nrec[a] = g_arenas[a].nrec;
        if (g_arenas[a].base == g_full) continue;
        m->arena[a] = big(ARENA_SIZE);
        memcpy(m->arena[a], g_arenas[a].base, ARENA_SIZE);
        m->recs[a] = big(g_arenas[a].nrec * sizeof(stubrec));
        memcpy(m->recs[a], g_arenas[a].recs, g_arenas[a].nrec * sizeof(stubrec));
    }
    m->cap = g_cap;
    m->nused = g_used;
    m->slots = big(g_cap * sizeof(slot));
    if (g_cap) memcpy(m->slots, g_slots, g_cap * sizeof(slot));
}

static int same(const image *x, const image *y) {
    int a;
    if (memcmp(x->code, y->code, g_hi - g_lo) || x->narenas != y->narenas || x->cap != y->cap || x->nused != y->nused)
        return 0;
    if (x->cap && memcmp(x->slots, y->slots, x->cap * sizeof(slot))) return 0;
    for (a = 0; a < x->narenas; a++)
        if (x->base[a] != y->base[a] || x->used[a] != y->used[a] || x->nrec[a] != y->nrec[a] ||
            memcmp(x->arena[a], y->arena[a], ARENA_SIZE) ||
            memcmp(x->recs[a], y->recs[a], x->nrec[a] * sizeof(stubrec)))
            return 0;
    return 1;
}

static void drop(image *m) {
    int a;
    unbig(m->code);
    unbig(m->slots);
    for (a = 0; a < m->narenas; a++) {
        unbig(m->arena[a]);
        unbig(m->recs[a]);
    }
}

static size_t stubs(const image *m) {
    size_t n = 0;
    int a;
    for (a = 0; a < m->narenas; a++) n += m->nrec[a];
    return n;
}

static int start(const char *elf, const wchar_t *saved, image *m, double *ms, int left) {
    LARGE_INTEGER f, t0, t1;
    int state = -1;
    if (!map()) return -2;
    if (left >= 0) fill_arenas(left);
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    if (saved) state = code_range_saved((uintptr_t)g_at, g_lo, g_hi, elf, (const uint16_t *)saved);
    else code_range((uintptr_t)g_at, g_lo, g_hi, elf);
    QueryPerformanceCounter(&t1);
    if (ms) *ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart;
    if (m) take(m);
    unmap();
    return state;
}

static int read_saved(const wchar_t *path, savefile *s) {
    HANDLE f = CreateFileW(path, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    DWORD got = 0;
    memset(s, 0, sizeof *s);
    if (f == INVALID_HANDLE_VALUE) return 0;
    s->size = GetFileSize(f, NULL);
    s->data = big(s->size);
    if (!ReadFile(f, s->data, (DWORD)s->size, &got, NULL) || got != s->size || s->size < sizeof(scankey)) got = 0;
    CloseHandle(f);
    if (!got) return 0;
    s->k = (scankey *)s->data;
    s->n = (size_t)s->k->plans;
    s->bytes = (s->k->count + 7) / 8;
    s->p = (plan *)(s->data + sizeof(scankey));
    s->bits = s->data + sizeof(scankey) + s->n * sizeof(plan);
    return s->size == sizeof(scankey) + s->n * sizeof(plan) + s->bytes;
}

static void fresh(savefile *s) {
    *s = g_clean;
    s->data = big(s->size);
    memcpy(s->data, g_clean.data, s->size);
    s->k = (scankey *)s->data;
    s->p = (plan *)(s->data + sizeof(scankey));
    s->bits = s->data + sizeof(scankey) + s->n * sizeof(plan);
}

static void write_saved(const wchar_t *path, savefile *s, const uint8_t *data, size_t size, int seal) {
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD put = 0;
    if (seal) s->k->sum = scan_sum(s->k, s->data + sizeof(scankey), s->size - sizeof(scankey));
    if (f != INVALID_HANDLE_VALUE) {
        WriteFile(f, data ? data : s->data, (DWORD)size, &put, NULL);
        CloseHandle(f);
    }
    unbig(s->data);
}

static int decided(const savefile *s, const image *m) {
    size_t i, lo, hi, mid;
    for (i = 0; i < m->cap; i++) {
        uint64_t site = m->slots[i].site - (uint64_t)(uintptr_t)g_at;
        if (!m->slots[i].site) continue;
        for (lo = 0, hi = s->n; lo < hi;) {
            mid = (lo + hi) / 2;
            if (s->p[mid].site < site) lo = mid + 1;
            else hi = mid;
        }
        if (m->slots[i].state == S_PATCHED && (lo == s->n || s->p[lo].site != site)) return 0;
        if (m->slots[i].state == S_CHAINED &&
            (!lo || !s->p[lo - 1].chain || s->p[lo - 1].site + s->p[lo - 1].len != site))
            return 0;
    }
    return s->n > 0 || !stubs(m);
}

static const stubrec *rec_at(const image *m, uint64_t entry, uint64_t site) {
    int a;
    size_t j;
    for (a = 0; a < m->narenas; a++)
        for (j = 0; j < m->nrec[a]; j++) {
            const stubrec *r = (const stubrec *)m->recs[a] + j;
            if (r->start == entry && r->site == site) return r;
        }
    return NULL;
}

static int padded(const uint8_t *p, int n) {
    for (; n > 1; n--)
        if (*p++ != 0x66) return 0;
    return n < 1 || *p == 0x90;
}

static int consistent(const image *m) {
    uint8_t *hit = big(g_hi - g_lo);
    size_t i, at;
    int ok = 1;
    for (i = 0; i < m->cap && ok; i++) {
        uint64_t site = m->slots[i].site, entry, jump = site;
        const uint8_t *p = m->code + (site - g_lo), *was = g_rewritten + (site - g_lo);
        int32_t rel;
        int len, written;
        if (!site || m->slots[i].state != S_PATCHED) continue;
        if (p[0] == 0xEB) {
            jump = site + 2 + (uint64_t)(int64_t)(int8_t)p[1];
            ok = !hit[site - g_lo] && !hit[site + 1 - g_lo];
            memset(hit + (site - g_lo), 1, 2);
        }
        memcpy(&rel, m->code + (jump - g_lo) + 1, 4);
        entry = jump + 5 + (uint64_t)(int64_t)rel;
        ok = ok && m->code[jump - g_lo] == 0xE9 && !memchr(hit + (jump - g_lo), 1, 5) && rec_at(m, entry, site);
        memset(hit + (jump - g_lo), 1, 5);
        len = insn_len(was);
        written = p[0] == 0xEB ? 2 : 5;
        if (written == 5 && len < 5) len += insn_len(was + len);
        ok = ok && len >= written && padded(p + written, len - written);
        if (len > written) memset(hit + (site - g_lo) + written, 1, (size_t)(len - written));
    }
    for (at = 0; at < g_hi - g_lo && ok; at++) ok = m->code[at] == g_rewritten[at] || hit[at];
    unbig(hit);
    return ok;
}

static int exists(const wchar_t *path) { return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES; }

static size_t file_size(const wchar_t *path) {
    WIN32_FILE_ATTRIBUTE_DATA a;
    return GetFileAttributesExW(path, GetFileExInfoStandard, &a) ? a.nFileSizeLow : 0;
}

static void damage(const char *elf, const wchar_t *saved, const image *full, const char *what, size_t from, size_t to,
                   int flip, size_t keep) {
    savefile s;
    image other;
    int state;
    size_t i;
    fresh(&s);
    if (to > s.size) to = s.size;
    for (i = from; i < to && !s.data[i]; i++) {
    }
    if (!flip && !keep && i == to) {
        unbig(s.data);
        printf("skip  %s (those bytes are zero already)\n", what);
        return;
    }
    if (flip) s.data[from] ^= 0x41;
    else memset(s.data + from, 0, to - from);
    write_saved(saved, &s, NULL, keep ? keep : s.size, 0);
    state = start(elf, saved, &other, NULL, -1);
    check(state == W32BOOT_ISA_DAMAGED && same(full, &other), what);
    drop(&other);
}

static void unreadable(const char *elf, const wchar_t *saved, const image *full, const char *what, int read) {
    savefile s;
    image other;
    int state;
    fresh(&s);
    write_saved(saved, &s, NULL, s.size, 0);
    g_read_fails = read;
    state = start(elf, saved, &other, NULL, -1);
    check(!g_read_fails && state == W32BOOT_ISA_SAVED && same(full, &other), what);
    g_read_fails = 0;
    drop(&other);
}

static void locked(const char *elf, const wchar_t *saved, const image *full, const char *what) {
    HANDLE f;
    OVERLAPPED o;
    savefile s;
    image other;
    int state, held;
    fresh(&s);
    write_saved(saved, &s, NULL, s.size, 0);
    f = CreateFileW(saved, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0,
                    NULL);
    memset(&o, 0, sizeof o);
    held = f != INVALID_HANDLE_VALUE &&
           LockFileEx(f, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, MAXDWORD, MAXDWORD, &o);
    state = start(elf, saved, &other, NULL, -1);
    if (held) UnlockFileEx(f, 0, MAXDWORD, MAXDWORD, &o);
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    check(held && (state == W32BOOT_ISA_SAVED || state == W32BOOT_ISA_UNSAVED) && same(full, &other), what);
    drop(&other);
}

static int spare_function(void) {
    uint32_t n = 0, i;
    const uint8_t *h;
    uint64_t s, e;
    int found = -1;
    if (!map()) return -1;
    h = eh_table((uintptr_t)g_at, &n);
    for (i = 0; h && i < n && found < 0; i++)
        if (fn_span(h, n, i, g_lo, g_hi, &s, &e) &&
            !(g_prefetchw && has_prefetchw((const uint8_t *)(uintptr_t)s, (size_t)(e - s))) &&
            !(g_fs_gs && has_fs_slot_read((const uint8_t *)(uintptr_t)s, (size_t)(e - s))))
            found = (int)i;
    unmap();
    return found;
}

static size_t second_in_function(const savefile *s, int hops) {
    uint32_t n = 0, i;
    const uint8_t *h;
    uint64_t lo, e;
    size_t at = 0, found = 0, j;
    if (!map()) return 0;
    h = eh_table((uintptr_t)g_at, &n);
    for (i = 0; h && i < n && !found; i++) {
        size_t first = at;
        if (!(s->bits[i >> 3] >> (i & 7) & 1) || !fn_span(h, n, i, g_lo, g_hi, &lo, &e)) continue;
        while (at < s->n && (uint64_t)(uintptr_t)g_at + s->p[at].site < e) at++;
        for (j = first + 1; j < at && !found; j++)
            if (!hops || (s->p[j - 1].hop && s->p[j].hop)) found = j;
    }
    unmap();
    return found;
}

enum { EDIT_LEN, EDIT_EXTRA, EDIT_HOP, EDIT_SHIFT, EDIT_TWICE, EDIT_OVERLAP, EDIT_SCANNER };

static void edited(const char *elf, const wchar_t *saved, const image *full, const char *what, int edit, int want) {
    savefile s;
    image other;
    int state, changed = 0, i = edit == EDIT_EXTRA ? spare_function() : 0;
    size_t j, k = 0, size;
    fresh(&s);
    size = s.size;
    if (edit == EDIT_TWICE || edit == EDIT_OVERLAP) k = second_in_function(&s, edit == EDIT_OVERLAP);
    if (edit == EDIT_LEN && s.n) {
        s.p[s.n / 2].len++;
        changed = 1;
    } else if (edit == EDIT_EXTRA && i >= 0 && !(s.bits[i >> 3] >> (i & 7) & 1)) {
        s.bits[i >> 3] |= (uint8_t)(1u << (i & 7));
        changed = 1;
    } else if (edit == EDIT_HOP) {
        for (j = 0; j < s.n && !changed; j++)
            if (s.p[j].len < 5 && s.p[j].nlen) {
                s.p[j].hop = s.p[j].len;
                s.p[j].nlen = 0;
                s.p[j].chain = 0;
                changed = 1;
            }
    } else if (edit == EDIT_SHIFT) {
        for (j = 0; j < s.n && !changed; j++)
            if (s.p[j].hop) {
                s.p[j].hop--;
                changed = 1;
            }
    } else if (edit == EDIT_TWICE && k) {
        s.p[k] = s.p[k - 1];
        changed = 1;
    } else if (edit == EDIT_OVERLAP && k) {
        s.p[k].hop = (int32_t)(s.p[k - 1].site + s.p[k - 1].hop - s.p[k].site);
        changed = 1;
    } else if (edit == EDIT_SCANNER) {
        s.k->scanner ^= 1;
        size = sizeof(scankey) + (s.size - sizeof(scankey)) / 2;
        changed = 1;
    }
    write_saved(saved, &s, NULL, size, edit != EDIT_SCANNER);
    if (!changed) {
        printf("skip  %s (nothing to change)\n", what);
        return;
    }
    state = start(elf, saved, &other, NULL, -1);
    check(state == want && same(full, &other), what);
    drop(&other);
}

static void legacy(const char *elf, const wchar_t *saved, const char *what, size_t keep) {
    savefile s;
    uint8_t *old;
    uint64_t sum = 0xCBF29CE484222325ull, scanner;
    size_t i;
    int state;
    fresh(&s);
    old = big(96 + s.bytes);
    memcpy(old, s.data, 72);
    memcpy(old, "blox7isa", 8);
    scanner = s.k->scanner + 1;
    memcpy(old + 8, &scanner, 8);
    memcpy(old + 72, &s.k->lo, 8);
    memcpy(old + 80, &s.k->hi, 8);
    for (i = 0; i < s.bytes; i++) sum = (sum ^ s.bits[i]) * 0x100000001B3ull;
    memcpy(old + 88, &sum, 8);
    memcpy(old + 96, s.bits, s.bytes);
    write_saved(saved, &s, old, keep ? keep : 96 + s.bytes, 0);
    unbig(old);
    state = start(elf, saved, NULL, NULL, -1);
    check(state == W32BOOT_ISA_SAVED, what);
}

typedef struct {
    const char *name;
    int missing, prefetchw, gs, pshufb, slow, lahf;
} profile;

static const profile k_profiles[] = {
    {"penryn", G_SSE41 | G_SSE42 | G_POPCNT, 0, 0, 0, 1, 1},
    {"penryn45", G_SSE42 | G_POPCNT, 0, 0, 1, 1, 1},
    {"k10", G_SSSE3 | G_SSE41 | G_SSE42, 0, 0, 0, 0, 1},
    {"k8", G_SSSE3 | G_SSE41 | G_SSE42 | G_POPCNT, 0, 0, 0, 0, 1},
    {"popcnt", G_POPCNT, 0, 0, 1, 0, 1},
    {"sse4", G_SSE41 | G_SSE42, 0, 0, 1, 0, 1},
    {"gs", 0, 0, 1, 1, 0, 1},
    {"penryn+gs", G_SSE41 | G_SSE42 | G_POPCNT, 0, 1, 0, 1, 1},
    {"k10+gs", G_SSSE3 | G_SSE41 | G_SSE42, 0, 1, 0, 0, 1},
    {"netburst", G_SSSE3 | G_SSE41 | G_SSE42 | G_POPCNT, 1, 1, 0, 1, 0},
};

static double fastest(const char *elf, const wchar_t *saved) {
    double best = 1e9, ms;
    int i;
    for (i = 0; i < 3; i++) {
        start(elf, saved, NULL, &ms, -1);
        if (ms < best) best = ms;
    }
    return best;
}

int main(int argc, char **argv) {
    wchar_t saved[MAX_PATH];
    DWORD thread_slot = TlsAlloc(), guard_slot = TlsAlloc();
    const char *only = argc > 3 ? argv[3] : NULL;
    const size_t head = sizeof(scankey);
    size_t p;
    char line[256];
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc < 3 || !load(argv[1]) || !MultiByteToWideChar(CP_UTF8, 0, argv[2], -1, saved, MAX_PATH)) {
        printf("usage: isasaved <elf> <file for the saved scan> [profile]\n");
        return 2;
    }
    TlsSetValue(thread_slot, (void *)(uintptr_t)0x7EADull);
    TlsSetValue(guard_slot, (void *)(uintptr_t)0x6A2Dull);
    g_fs_disp[0] = W32BOOT_TEB_TLS_SLOTS + 8 * W32BOOT_TLS_SLOT;
    g_fs_disp[1] = W32BOOT_TEB_TLS_SLOTS + 8 * thread_slot;
    g_fs_disp[2] = W32BOOT_TEB_TLS_SLOTS + 8 * guard_slot;
    for (p = 0; p < sizeof k_profiles / sizeof k_profiles[0]; p++) {
        const profile *pr = &k_profiles[p];
        const char *n = pr->name;
        image full, other;
        savefile s;
        size_t many, size;
        double full_ms, reused_ms;
        int state, ok, left;
        if (only && strcmp(only, n)) continue;
        g_missing = 0;
        g_prefetchw = pr->prefetchw;
        g_fs_gs = pr->gs;
        g_pshufb = pr->pshufb;
        g_slow_unaligned = pr->slow;
        g_lahf = pr->lahf;
        start(argv[1], NULL, &full, NULL, -1);
        unbig(g_rewritten);
        g_rewritten = full.code;
        full.code = NULL;
        drop(&full);
        g_missing = pr->missing;
        DeleteFileW(saved);
        start(argv[1], NULL, &full, NULL, -1);
        many = stubs(&full);
        state = start(argv[1], saved, &other, NULL, -1);
        if (state == W32BOOT_ISA_SCANNED) {
            snprintf(line, sizeof line, "%s: without a build id every start scans everything (%zu stubs)", n, many);
            check(same(&full, &other) && !exists(saved), line);
            drop(&other);
            drop(&full);
            continue;
        }
        snprintf(line, sizeof line, "%s: the first start scans everything and saves its decisions (%zu stubs)", n,
                 many);
        check(state == W32BOOT_ISA_SAVED && same(&full, &other), line);
        drop(&other);
        ok = read_saved(saved, &s) && decided(&s, &full);
        unbig(s.data);
        snprintf(line, sizeof line, "%s: the saved file holds a decision for every patched site", n);
        check(ok, line);
        if (!read_saved(saved, &g_clean)) {
            snprintf(line, sizeof line, "%s: the saved file reads back", n);
            check(0, line);
            unbig(g_clean.data);
            drop(&full);
            continue;
        }
        state = start(argv[1], saved, &other, NULL, -1);
        snprintf(line, sizeof line, "%s: the next start rebuilds every stub from them, every byte the same", n);
        check(state == W32BOOT_ISA_REUSED && same(&full, &other), line);
        drop(&other);
        if (many >= 5000 && !pr->gs && !pr->prefetchw) {
            full_ms = fastest(argv[1], NULL);
            reused_ms = fastest(argv[1], saved);
            snprintf(line, sizeof line, "%s: rebuilding from the saved decisions takes %.1f ms, a full scan %.1f ms", n,
                     reused_ms, full_ms);
            check(reused_ms * 2.5 < full_ms, line);
        }
        size = file_size(saved);
        snprintf(line, sizeof line, "%s: a flipped byte in the saved data is reported and not used", n);
        damage(argv[1], saved, &full, line, head + (size - head) / 2, 0, 1, 0);
        snprintf(line, sizeof line, "%s: a damaged header is reported and not used", n);
        damage(argv[1], saved, &full, line, 20, 0, 1, 0);
        snprintf(line, sizeof line, "%s: a file zeroed after its header is reported and not used", n);
        damage(argv[1], saved, &full, line, head, (size_t)-1, 0, 0);
        snprintf(line, sizeof line, "%s: a cut short file is reported and not used", n);
        damage(argv[1], saved, &full, line, 0, 0, 0, head + (size - head) / 2);
        snprintf(line, sizeof line, "%s: a file that reads back as zeros is reported and not used", n);
        damage(argv[1], saved, &full, line, 0, (size_t)-1, 0, 0);
        snprintf(line, sizeof line, "%s: a file whose header cannot be read is not called damaged", n);
        unreadable(argv[1], saved, &full, line, 1);
        snprintf(line, sizeof line, "%s: a file whose decisions cannot be read is not called damaged", n);
        unreadable(argv[1], saved, &full, line, 2);
        snprintf(line, sizeof line, "%s: a file locked by another program is not called damaged", n);
        locked(argv[1], saved, &full, line);
        snprintf(line, sizeof line, "%s: a decision that does not fit the code is caught", n);
        edited(argv[1], saved, &full, line, EDIT_LEN, W32BOOT_ISA_STALE);
        snprintf(line, sizeof line, "%s: a list naming a function with nothing to do is caught", n);
        edited(argv[1], saved, &full, line, EDIT_EXTRA, W32BOOT_ISA_STALE);
        snprintf(line, sizeof line, "%s: a jump through padding that lands on live code is caught", n);
        edited(argv[1], saved, &full, line, EDIT_HOP, W32BOOT_ISA_STALE);
        snprintf(line, sizeof line, "%s: a jump moved one byte out of its padding is caught", n);
        edited(argv[1], saved, &full, line, EDIT_SHIFT, W32BOOT_ISA_STALE);
        snprintf(line, sizeof line, "%s: two decisions for one site are caught", n);
        edited(argv[1], saved, &full, line, EDIT_TWICE, W32BOOT_ISA_STALE);
        snprintf(line, sizeof line, "%s: two jumps written into the same padding are caught", n);
        edited(argv[1], saved, &full, line, EDIT_OVERLAP, W32BOOT_ISA_STALE);
        snprintf(line, sizeof line, "%s: a file from another blox7 build is replaced quietly, whatever its size", n);
        edited(argv[1], saved, &full, line, EDIT_SCANNER, W32BOOT_ISA_SAVED);
        state = start(argv[1], saved, &other, NULL, -1);
        snprintf(line, sizeof line, "%s: the rewritten file is used again, every byte the same", n);
        check(state == W32BOOT_ISA_REUSED && same(&full, &other), line);
        drop(&other);
        state = start(argv[1], saved, &other, NULL, 0);
        snprintf(line, sizeof line, "%s: with no room for stubs the saved decisions patch nothing and say so", n);
        check(state == (many ? W32BOOT_ISA_PARTIAL : W32BOOT_ISA_REUSED) && !stubs(&other) && !other.nused &&
                  !memcmp(other.code, g_rewritten, g_hi - g_lo),
              line);
        drop(&other);
        state = start(argv[1], saved, &other, NULL, 1);
        snprintf(line, sizeof line, "%s: with room for one arena every patched site jumps to its own stub (%zu of %zu)",
                 n, stubs(&other), many);
        check(state == (stubs(&other) < many ? W32BOOT_ISA_PARTIAL : W32BOOT_ISA_REUSED) && consistent(&other), line);
        drop(&other);
        for (left = 0; left < 2; left++) {
            DeleteFileW(saved);
            state = start(argv[1], saved, &other, NULL, left);
            snprintf(line, sizeof line, "%s: a first start with %d free arenas saves only a whole scan (%zu of %zu)", n,
                     left, stubs(&other), many);
            check(consistent(&other) && (stubs(&other) < many ? state == W32BOOT_ISA_PARTIAL && !exists(saved)
                                                              : state == W32BOOT_ISA_SAVED),
                  line);
            drop(&other);
        }
        ok = exists(saved);
        state = start(argv[1], saved, &other, NULL, -1);
        snprintf(line, sizeof line, "%s: the start after that has room and saves the whole scan", n);
        check(state == (ok ? W32BOOT_ISA_REUSED : W32BOOT_ISA_SAVED) && same(&full, &other), line);
        drop(&other);
        g_pshufb ^= 1;
        state = start(argv[1], saved, NULL, NULL, -1);
        g_pshufb ^= 1;
        snprintf(line, sizeof line, "%s: a file from another cpu model is not used", n);
        check(state == W32BOOT_ISA_SAVED, line);
        if (pr->gs) {
            image moved;
            start(argv[1], saved, NULL, NULL, -1);
            g_fs_disp[1] = W32BOOT_TEB_TLS_SLOTS + 8 * guard_slot;
            g_fs_disp[2] = W32BOOT_TEB_TLS_SLOTS + 8 * thread_slot;
            start(argv[1], NULL, &moved, NULL, -1);
            state = start(argv[1], saved, &other, NULL, -1);
            g_fs_disp[1] = W32BOOT_TEB_TLS_SLOTS + 8 * thread_slot;
            g_fs_disp[2] = W32BOOT_TEB_TLS_SLOTS + 8 * guard_slot;
            snprintf(line, sizeof line, "%s: a file saved with other tls slots is used, fs reads get the new ones", n);
            if (same(&full, &moved)) printf("skip  %s (no fs reads)\n", line);
            else check(state == W32BOOT_ISA_REUSED && same(&moved, &other), line);
            drop(&other);
            drop(&moved);
        }
        g_missing ^= G_POPCNT;
        drop(&full);
        start(argv[1], NULL, &full, NULL, -1);
        state = start(argv[1], saved, &other, NULL, -1);
        g_missing ^= G_POPCNT;
        snprintf(line, sizeof line, "%s: a file from another cpu is not used, the new scan is the plain one", n);
        check(state == W32BOOT_ISA_SAVED && same(&full, &other), line);
        drop(&other);
        drop(&full);
        start(argv[1], saved, NULL, NULL, -1);
        snprintf(line, sizeof line, "%s: a list saved by the 12-11 build is replaced quietly", n);
        legacy(argv[1], saved, line, 0);
        snprintf(line, sizeof line, "%s: a short list saved by the 12-11 build is replaced quietly", n);
        legacy(argv[1], saved, line, 97);
        unbig(g_clean.data);
    }
    DeleteFileW(saved);
    unbig(g_rewritten);
    printf("%s\n", g_failures ? "FAILED" : "ok");
    return g_failures ? 1 : 0;
}
