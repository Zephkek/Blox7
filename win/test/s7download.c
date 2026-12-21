#include "../studio7/studio7.h"

static volatile LONG64 g_clock;

static DWORD fake_ticks(void) {
    return (DWORD)g_clock;
}

static void fake_sleep(DWORD ms) {
    InterlockedExchangeAdd64(&g_clock, ms);
    SwitchToThread();
}

#define GetTickCount fake_ticks
#define Sleep fake_sleep
#include "../studio7/setup.c"
#undef GetTickCount
#undef Sleep

#define DATA_SIZE 300000
#define CUT_BYTES 50000
#define CHUNK 16384
#define OUTAGE_CALLS 6
#define MAX_CALLS 64
#define TEST_VERSION "version-0123456789abcdef"
#define TEST_PACKAGE "content-test.zip"
#define LOST_NOTE TEST_PACKAGE ": the connection to test.invalid was lost (error 10054), trying again"
#define CLOSED_NOTE TEST_PACKAGE ": test.invalid closed the connection early, trying again"

enum { OUTAGE, CUTS, DOWN, DAMAGED, MISSING };

static BYTE g_data[DATA_SIZE];
static int g_mode, g_calls, g_failed;
static ULONG64 g_from[MAX_CALLS];

void ui_status(const char *format, ...) {
    (void)format;
}

void ui_progress(double fraction) {
    (void)fraction;
}

BOOL ui_cancelled(void) {
    return FALSE;
}

BOOL http_get(const char *url, HttpSink sink, void *context, ULONG64 resume_from, HttpResult *result) {
    ULONG64 end = DATA_SIZE, at;
    int call = g_calls++;

    memset(result, 0, sizeof(*result));
    if (call < MAX_CALLS) g_from[call] = resume_from;
    if (!strstr(url, TEST_PACKAGE)) {
        text_format(result->error, sizeof(result->error), "unexpected address %s", url);
        return FALSE;
    }
    if (g_mode == DOWN || (g_mode == OUTAGE && call < OUTAGE_CALLS)) {
        text_format(result->error, sizeof(result->error), "the connection to test.invalid was lost (error 10054)");
        result->dropped = TRUE;
        return FALSE;
    }
    if (g_mode == MISSING) {
        result->status = 404;
        text_format(result->error, sizeof(result->error), "test.invalid answered 404 for %s", url);
        return FALSE;
    }
    result->status = resume_from ? 206 : 200;
    if (g_mode == CUTS && resume_from + CUT_BYTES < end) end = resume_from + CUT_BYTES;
    for (at = resume_from; at < end;) {
        BYTE chunk[CHUNK];
        DWORD n = (DWORD)(end - at < CHUNK ? end - at : CHUNK);

        memcpy(chunk, g_data + at, n);
        if (g_mode == DAMAGED && !at) chunk[0] ^= 0xFF;
        if (!sink(context, chunk, n)) {
            text_format(result->error, sizeof(result->error), "stopped");
            return FALSE;
        }
        result->received += n;
        at += n;
    }
    if (end < DATA_SIZE) {
        text_format(result->error, sizeof(result->error), "test.invalid closed the connection early");
        result->dropped = TRUE;
        return FALSE;
    }
    return TRUE;
}

static void check(BOOL ok, const char *what) {
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) g_failed = 1;
}

static char *slurp(const WCHAR *path) {
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    DWORD size, got = 0;
    char *text;

    if (file == INVALID_HANDLE_VALUE) return NULL;
    size = GetFileSize(file, NULL);
    text = size == INVALID_FILE_SIZE ? NULL : calloc(1, (size_t)size + 1);
    if (text && !ReadFile(file, text, size, &got, NULL)) got = 0;
    if (text) text[got] = 0;
    CloseHandle(file);
    return text;
}

static int log_count(const Paths *paths, const char *text) {
    char *log = slurp(paths->log);
    const char *at = log;
    int count = 0;

    while (at && (at = strstr(at, text)) != NULL) {
        count++;
        at += strlen(text);
    }
    free(log);
    return count;
}

static BOOL from_ok(int calls, ULONG64 step) {
    int i;

    for (i = 0; i < calls && i < MAX_CALLS; i++)
        if (g_from[i] != (ULONG64)i * step) return FALSE;
    return TRUE;
}

static BOOL run(const Paths *paths, Package *package, int mode, char *error, size_t room) {
    WCHAR final[MAX_PATH], partial[MAX_PATH];

    wide_format(final, MAX_PATH - 6, L"%ls\\%hs-%hs", paths->downloads, TEST_VERSION, TEST_PACKAGE);
    wide_format(partial, MAX_PATH, L"%ls.part", final);
    DeleteFileW(final);
    DeleteFileW(partial);
    g_mode = mode;
    g_calls = 0;
    g_clock = 0;
    error[0] = 0;
    return download_all(paths, TEST_VERSION, package, 1, error, room);
}

static BOOL arrived(const Paths *paths, const Package *package) {
    WCHAR final[MAX_PATH];
    char md5[33];

    wide_format(final, MAX_PATH, L"%ls\\%hs-%hs", paths->downloads, TEST_VERSION, TEST_PACKAGE);
    return file_md5(final, md5) && !_stricmp(md5, package->md5);
}

int main(void) {
    WCHAR root[MAX_PATH], reference[MAX_PATH];
    Paths paths;
    Package package;
    HANDLE file;
    DWORD wrote, seed = 0x5EED5EED, i;
    char error[400];
    BOOL ok;

    GetTempPathW(MAX_PATH - 40, root);
    wide_format(root + wcslen(root), 40, L"s7download-%lu", GetCurrentProcessId());
    CreateDirectoryW(root, NULL);
    SetEnvironmentVariableW(L"STUDIO7_ROOT", root);
    if (!paths_init(&paths)) {
        puts("FAIL no Studio7 folder");
        return 1;
    }
    for (i = 0; i < DATA_SIZE; i++) {
        seed = seed * 1664525 + 1013904223;
        g_data[i] = (BYTE)(seed >> 24);
    }
    wide_format(reference, MAX_PATH, L"%ls\\reference.bin", root);
    file = CreateFileW(reference, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    WriteFile(file, g_data, DATA_SIZE, &wrote, NULL);
    CloseHandle(file);
    memset(&package, 0, sizeof(package));
    lstrcpyA(package.name, TEST_PACKAGE);
    package.packed = DATA_SIZE;
    if (!file_md5(reference, package.md5)) {
        puts("FAIL no md5 for the test data");
        return 1;
    }

    ok = run(&paths, &package, OUTAGE, error, sizeof(error));
    check(ok && arrived(&paths, &package), "a line that is down for a while: the package arrives once it is back");
    check(g_calls == OUTAGE_CALLS + 1 && from_ok(g_calls, 0), "  one try per wait, each from the start");
    check(g_clock >= 60000 && g_clock < STALL_LIMIT_MS, "  it waited longer and longer, under the limit");
    check(log_count(&paths, LOST_NOTE) == 1, "  the log says so once");

    ok = run(&paths, &package, CUTS, error, sizeof(error));
    check(ok && arrived(&paths, &package), "a line that keeps cutting off: the package arrives in pieces");
    check(g_calls == DATA_SIZE / CUT_BYTES && from_ok(g_calls, CUT_BYTES),
          "  every try picks up where the last one stopped");
    check(g_clock == (LONG64)(g_calls - 1) * RESUME_WAIT_MS, "  a short wait after each piece");
    check(log_count(&paths, CLOSED_NOTE) == 1, "  the log says so once");

    ok = run(&paths, &package, DOWN, error, sizeof(error));
    check(!ok && strstr(error, TEST_PACKAGE) && strstr(error, "was lost"), "a line that never comes back: setup fails");
    check(g_clock >= STALL_LIMIT_MS && g_clock < STALL_LIMIT_MS + 60000, "  after about two minutes without data");
    check(g_calls < 20, "  with a few tries, not a storm");

    ok = run(&paths, &package, DAMAGED, error, sizeof(error));
    check(!ok && strstr(error, "the file arrived damaged") && g_calls == 4, "a damaged file: four tries, as before");

    ok = run(&paths, &package, MISSING, error, sizeof(error));
    check(!ok && strstr(error, "answered 404") && g_calls == 4, "a missing file: four tries, as before");

    printf(g_failed ? "FAILED\n" : "all passed\n");
    return g_failed;
}
