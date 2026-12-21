#include "studio7.h"
#define PSAPI_VERSION 1
#include <psapi.h>
#include <tlhelp32.h>

#define WATCH_MUTEX L"Local\\Studio7.Watch"
#define WATCH_EVERY_MS 2000
#define WATCH_GRACE_MS 30000
#define TIGHT_SAMPLES 3
#define CALM_MS 30000
#define WARN_AGAIN_MS 600000
#define MIN_LOW_MB 200
#define MAX_LOW_MB 512
#define COMMIT_LEFT_SHARE 20
#define NEAR_LOW_NUM 3
#define NEAR_LOW_DEN 2
#define PROMISED_NUM 5
#define PROMISED_DEN 4
#define MB 1048576ull

void memory_watch_init(MemoryWatch *w, ULONG64 total) {
    ULONG64 low = total / 10;

    memset(w, 0, sizeof(*w));
    if (low < MIN_LOW_MB * MB) low = MIN_LOW_MB * MB;
    if (low > MAX_LOW_MB * MB) low = MAX_LOW_MB * MB;
    w->low = low;
}

static BOOL tight(const MemoryWatch *w, const MemorySample *m) {
    ULONG64 promised = m->commit_limit > m->commit_left ? m->commit_limit - m->commit_left : 0;

    if (m->free < w->low) return TRUE;
    if (m->commit_limit && m->commit_left < m->commit_limit / COMMIT_LEFT_SHARE) return TRUE;
    return m->free < w->low * NEAR_LOW_NUM / NEAR_LOW_DEN && promised > m->total * PROMISED_NUM / PROMISED_DEN;
}

BOOL memory_watch_step(MemoryWatch *w, const MemorySample *m, DWORD now) {
    now |= 1;
    if (!tight(w, m)) {
        w->tight_samples = 0;
        if (m->free <= w->low * 2) w->calm_since = 0;
        else if (!w->calm_since) w->calm_since = now;
        if (w->warned && w->calm_since && now - w->calm_since >= CALM_MS && now - w->warned_at >= WARN_AGAIN_MS)
            w->warned = FALSE;
        return FALSE;
    }
    w->calm_since = 0;
    if (++w->tight_samples < TIGHT_SAMPLES || w->warned) return FALSE;
    w->warned = TRUE;
    w->warned_at = now;
    return TRUE;
}

static int studios(const Paths *paths, ULONG64 *private_bytes) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    size_t prefix = wcslen(paths->versions);
    PROCESSENTRY32W entry;
    BOOL more;
    int count = 0;

    *private_bytes = 0;
    if (snapshot == INVALID_HANDLE_VALUE) return 0;
    entry.dwSize = sizeof(entry);
    for (more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry)) {
        WCHAR path[MAX_PATH];
        DWORD length = MAX_PATH;
        PROCESS_MEMORY_COUNTERS_EX counters;
        HANDLE process;

        if (_wcsicmp(entry.szExeFile, S7_STUDIO_EXE)) continue;
        process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, entry.th32ProcessID);
        if (!process) continue;
        if (QueryFullProcessImageNameW(process, 0, path, &length) && length > prefix &&
            !_wcsnicmp(path, paths->versions, prefix) && path[prefix] == L'\\') {
            count++;
            counters.cb = sizeof(counters);
            if (GetProcessMemoryInfo(process, (PROCESS_MEMORY_COUNTERS *)&counters, sizeof(counters)))
                *private_bytes += counters.PrivateUsage;
        }
        CloseHandle(process);
    }
    CloseHandle(snapshot);
    return count;
}

static volatile HWND g_box;
static HHOOK g_box_hook;
static HANDLE g_box_thread;
static WCHAR g_box_text[600];

static LRESULT CALLBACK box_created(int code, WPARAM w, LPARAM l) {
    if (code == HCBT_CREATEWND && !g_box && !((CBT_CREATEWNDW *)l)->lpcs->hwndParent) g_box = (HWND)w;
    return CallNextHookEx(g_box_hook, code, w, l);
}

static DWORD WINAPI box_thread(LPVOID unused) {
    (void)unused;
    g_box_hook = SetWindowsHookExW(WH_CBT, box_created, NULL, GetCurrentThreadId());
    MessageBoxW(NULL, g_box_text, L"Studio7", MB_OK | MB_ICONWARNING | MB_TOPMOST | MB_SETFOREGROUND);
    if (g_box_hook) UnhookWindowsHookEx(g_box_hook);
    g_box_hook = NULL;
    g_box = NULL;
    return 0;
}

static BOOL box_open(void) {
    if (!g_box_thread) return FALSE;
    if (WaitForSingleObject(g_box_thread, 0) == WAIT_TIMEOUT) return TRUE;
    CloseHandle(g_box_thread);
    g_box_thread = NULL;
    return FALSE;
}

static void keep_box_on_top(void) {
    HWND box = g_box;

    if (box && IsWindow(box) && !(GetWindowLongPtrW(box, GWL_EXSTYLE) & WS_EX_TOPMOST))
        SetWindowPos(box, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

static void close_box(void) {
    HWND box = g_box;

    if (!box_open()) return;
    if (box) PostMessageW(box, WM_CLOSE, 0, 0);
    WaitForSingleObject(g_box_thread, 5000);
}

static void warn(const MemorySample *m, ULONG64 studio) {
    note("Windows is almost out of memory while Studio is open: %I64u of %I64u MB free, %I64u MB left to promise, "
         "Studio uses %I64u MB", m->free / MB, m->total / MB, m->commit_left / MB, studio / MB);
    if (box_open()) return;
    wide_format(g_box_text, 600,
                L"Your PC is almost out of memory, %I64u MB of %I64u MB is free.\n\n"
                L"Save your work in Studio now and close what you don't need, like your browser, Steam or recording "
                L"apps. Otherwise Windows has to move everything to the disk and the PC can freeze.",
                m->free / MB, m->total / MB);
    g_box = NULL;
    g_box_thread = CreateThread(NULL, 0, box_thread, NULL, 0, NULL);
}

BOOL watch_spawn(void) {
    WCHAR self[MAX_PATH], command[MAX_PATH + 16];
    STARTUPINFOW startup;
    PROCESS_INFORMATION process;
    DWORD length = GetModuleFileNameW(NULL, self, MAX_PATH);

    if (!length || length >= MAX_PATH) return FALSE;
    wide_format(command, MAX_PATH + 16, L"\"%ls\" --watch", self);
    memset(&startup, 0, sizeof(startup));
    startup.cb = sizeof(startup);
    if (!CreateProcessW(self, command, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &startup, &process))
        return FALSE;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return TRUE;
}

int watch_run(const Paths *paths) {
    HANDLE mutex = CreateMutexW(NULL, FALSE, WATCH_MUTEX);
    MEMORYSTATUSEX status;
    MemoryWatch w;
    DWORD seen = GetTickCount();

    if (!mutex) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(mutex);
        return 0;
    }
    status.dwLength = sizeof(status);
    if (!GlobalMemoryStatusEx(&status)) {
        CloseHandle(mutex);
        return 1;
    }
    memory_watch_init(&w, status.ullTotalPhys);
    for (;;) {
        ULONG64 studio;
        DWORD now = GetTickCount();

        if (studios(paths, &studio)) {
            seen = now;
            if (GlobalMemoryStatusEx(&status)) {
                MemorySample m = {status.ullTotalPhys, status.ullAvailPhys, status.ullAvailPageFile,
                                  status.ullTotalPageFile};

                if (memory_watch_step(&w, &m, now)) warn(&m, studio);
            }
            keep_box_on_top();
        } else if (now - seen > WATCH_GRACE_MS) {
            break;
        }
        Sleep(WATCH_EVERY_MS);
    }
    close_box();
    CloseHandle(mutex);
    return 0;
}
