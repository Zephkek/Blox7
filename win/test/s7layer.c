#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#define WaitOnAddress sdk_WaitOnAddress
#define WakeByAddressSingle sdk_WakeByAddressSingle
#define WakeByAddressAll sdk_WakeByAddressAll
#define GetSystemTimePreciseAsFileTime sdk_GetSystemTimePreciseAsFileTime
#define GetCurrentThreadStackLimits sdk_GetCurrentThreadStackLimits
#define CreateFile2 sdk_CreateFile2
#define CopyFile2 sdk_CopyFile2
#define PrefetchVirtualMemory sdk_PrefetchVirtualMemory
#define GetDpiForWindow sdk_GetDpiForWindow
#define GetDpiForSystem sdk_GetDpiForSystem
#define GetSystemMetricsForDpi sdk_GetSystemMetricsForDpi
#define AdjustWindowRectExForDpi sdk_AdjustWindowRectExForDpi
#define GetCurrentInputMessageSource sdk_GetCurrentInputMessageSource
#define GetAddrInfoExCancel sdk_GetAddrInfoExCancel
#define ProcessPrng sdk_ProcessPrng
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#undef WaitOnAddress
#undef WakeByAddressSingle
#undef WakeByAddressAll
#undef GetSystemTimePreciseAsFileTime
#undef GetCurrentThreadStackLimits
#undef CreateFile2
#undef CopyFile2
#undef PrefetchVirtualMemory
#undef GetDpiForWindow
#undef GetDpiForSystem
#undef GetSystemMetricsForDpi
#undef AdjustWindowRectExForDpi
#undef GetCurrentInputMessageSource
#undef GetAddrInfoExCancel
#undef ProcessPrng
#define COBJMACROS
#define MFStartup sdk_MFStartup
#define MFShutdown sdk_MFShutdown
#define MFTEnumEx sdk_MFTEnumEx
#define MFCreateMediaType sdk_MFCreateMediaType
#define MFCreateSample sdk_MFCreateSample
#define MFCreateMemoryBuffer sdk_MFCreateMemoryBuffer
#define MFCreateAlignedMemoryBuffer sdk_MFCreateAlignedMemoryBuffer
#include <initguid.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mferror.h>
#undef MFStartup
#undef MFShutdown
#undef MFTEnumEx
#undef MFCreateMediaType
#undef MFCreateSample
#undef MFCreateMemoryBuffer
#undef MFCreateAlignedMemoryBuffer
#include <process.h>
#include <stdio.h>
#include <string.h>

#define IMP __declspec(dllimport)
IMP BOOL WINAPI WaitOnAddress(volatile VOID *, PVOID, SIZE_T, DWORD);
IMP VOID WINAPI WakeByAddressSingle(PVOID);
IMP VOID WINAPI WakeByAddressAll(PVOID);
IMP VOID WINAPI GetSystemTimePreciseAsFileTime(LPFILETIME);
IMP VOID WINAPI GetCurrentThreadStackLimits(PULONG_PTR, PULONG_PTR);
typedef struct { DWORD size, attributes, flags, qos; LPSECURITY_ATTRIBUTES security; HANDLE template_file; } CF2;
IMP HANDLE WINAPI CreateFile2(LPCWSTR, DWORD, DWORD, DWORD, CF2 *);
typedef struct { DWORD size, flags; BOOL *cancel; PVOID progress, context; } CP2;
IMP HRESULT WINAPI CopyFile2(LPCWSTR, LPCWSTR, CP2 *);
IMP BOOL WINAPI PrefetchVirtualMemory(HANDLE, ULONG_PTR, PVOID, ULONG);
IMP UINT WINAPI GetDpiForWindow(HWND);
IMP UINT WINAPI GetDpiForSystem(void);
IMP int WINAPI GetSystemMetricsForDpi(int, UINT);
IMP BOOL WINAPI AdjustWindowRectExForDpi(LPRECT, DWORD, BOOL, DWORD, UINT);
typedef struct { DWORD device, origin; } IMS;
IMP BOOL WINAPI GetCurrentInputMessageSource(IMS *);
IMP INT WSAAPI GetAddrInfoExCancel(LPHANDLE);
IMP BOOL WINAPI ProcessPrng(PBYTE, SIZE_T);
typedef struct HS *HS;
typedef struct { void *a, *b, *c; } HSH;
IMP HRESULT WINAPI WindowsCreateString(const WCHAR *, UINT32, HS *);
IMP HRESULT WINAPI WindowsCreateStringReference(const WCHAR *, UINT32, HSH *, HS *);
IMP HRESULT WINAPI WindowsDeleteString(HS);
IMP HRESULT WINAPI WindowsDuplicateString(HS, HS *);
IMP UINT32 WINAPI WindowsGetStringLen(HS);
IMP const WCHAR *WINAPI WindowsGetStringRawBuffer(HS, UINT32 *);
IMP HRESULT WINAPI WindowsCompareStringOrdinal(HS, HS, INT32 *);
IMP HRESULT WINAPI RoInitialize(DWORD);
IMP void WINAPI RoUninitialize(void);
IMP HRESULT WINAPI RoActivateInstance(HS, void **);
IMP HRESULT WINAPI MFStartup(ULONG, DWORD);
IMP HRESULT WINAPI MFShutdown(void);
IMP HRESULT WINAPI MFTEnumEx(GUID, UINT32, const MFT_REGISTER_TYPE_INFO *, const MFT_REGISTER_TYPE_INFO *, IMFActivate ***, UINT32 *);
IMP HRESULT WINAPI MFCreateMediaType(IMFMediaType **);
IMP HRESULT WINAPI MFCreateSample(IMFSample **);
IMP HRESULT WINAPI MFCreateMemoryBuffer(DWORD, IMFMediaBuffer **);
IMP HRESULT WINAPI MFCreateAlignedMemoryBuffer(DWORD, DWORD, IMFMediaBuffer **);
IMP ULONG WINAPI EventSetInformation(ULONGLONG, int, PVOID, ULONG);

static int passed, failed;

static void check(int ok, const char *what, const char *format, ...) {
    va_list args;

    if (ok) passed++; else failed++;
    printf("%s %-34s ", ok ? "ok  " : "FAIL", what);
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
    printf("\n");
    fflush(stdout);
}

static double now_ms(void) {
    LARGE_INTEGER f, c;

    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
}

static volatile LONG g_turn;
static volatile LONG64 g_handoffs;
static LONG g_limit;

static unsigned __stdcall ping(void *arg) {
    LONG me = (LONG)(LONG_PTR)arg, other = 1 - me;

    for (;;) {
        LONG seen = g_turn;
        if (seen == 2) break;
        if (seen != me) {
            WaitOnAddress(&g_turn, &seen, sizeof(seen), INFINITE);
            continue;
        }
        if (InterlockedIncrement64(&g_handoffs) >= g_limit) {
            g_turn = 2;
            WakeByAddressAll((PVOID)&g_turn);
            break;
        }
        g_turn = other;
        WakeByAddressSingle((PVOID)&g_turn);
    }
    return 0;
}

static volatile LONG g_gate, g_released;

static unsigned __stdcall gated(void *arg) {
    LONG closed = 0;

    (void)arg;
    while (g_gate == 0) WaitOnAddress(&g_gate, &closed, sizeof(closed), INFINITE);
    InterlockedIncrement(&g_released);
    return 0;
}

#define WORKERS 8
static volatile LONG g_lock, g_counter_guarded;
static LONG g_rounds;

static void futex_lock(void) {
    LONG c;

    if ((c = InterlockedCompareExchange(&g_lock, 1, 0)) == 0) return;
    do {
        if (c == 2 || InterlockedCompareExchange(&g_lock, 2, 1) != 0) {
            LONG two = 2;
            WaitOnAddress(&g_lock, &two, sizeof(two), INFINITE);
        }
    } while ((c = InterlockedCompareExchange(&g_lock, 2, 0)) != 0);
}

static void futex_unlock(void) {
    if (InterlockedExchange(&g_lock, 0) == 2) WakeByAddressSingle((PVOID)&g_lock);
}

static unsigned __stdcall locker(void *arg) {
    LONG i;

    (void)arg;
    for (i = 0; i < g_rounds; i++) {
        futex_lock();
        g_counter_guarded = g_counter_guarded + 1;
        futex_unlock();
    }
    return 0;
}

static void test_wait(void) {
    HANDLE t[64];
    LONG value = 5, same = 5, other = 6;
    UCHAR b = 1, bsame = 1;
    ULONG64 q = 7, qsame = 7;
    double start, ms;
    BOOL r;
    DWORD e;
    int i;

    r = WaitOnAddress(&value, &other, sizeof(value), 1000);
    check(r, "wait: value already differs", "returned %d at once", r);
    start = now_ms();
    SetLastError(0);
    r = WaitOnAddress(&value, &same, sizeof(value), 50);
    e = GetLastError();
    ms = now_ms() - start;
    check(!r && e == ERROR_TIMEOUT && ms >= 40 && ms < 200, "wait: timeout", "returned %d error %lu after %.1f ms", r, e, ms);
    r = WaitOnAddress(&b, &bsame, 1, 10);
    check(!r, "wait: 1-byte value", "timed out as it should");
    r = WaitOnAddress(&q, &qsame, 8, 10);
    check(!r, "wait: 8-byte value", "timed out as it should");
    SetLastError(0);
    r = WaitOnAddress(&value, &same, 3, 10);
    check(!r && GetLastError() == ERROR_INVALID_PARAMETER, "wait: bad size", "error %lu", GetLastError());

    g_turn = 0;
    g_handoffs = 0;
    g_limit = 200000;
    start = now_ms();
    t[0] = (HANDLE)_beginthreadex(NULL, 0, ping, (void *)0, 0, NULL);
    t[1] = (HANDLE)_beginthreadex(NULL, 0, ping, (void *)1, 0, NULL);
    r = WaitForMultipleObjects(2, t, TRUE, 60000) == WAIT_OBJECT_0;
    ms = now_ms() - start;
    check(r && g_handoffs >= g_limit, "wait: two-thread hand-off", "%lld hand-offs in %.0f ms, %.2f us each",
          g_handoffs, ms, ms * 1000.0 / (double)g_handoffs);
    CloseHandle(t[0]);
    CloseHandle(t[1]);

    g_turn = 0;
    g_handoffs = 0;
    g_limit = 100000;
    t[0] = (HANDLE)_beginthreadex(NULL, 0, ping, (void *)0, CREATE_SUSPENDED, NULL);
    t[1] = (HANDLE)_beginthreadex(NULL, 0, ping, (void *)1, CREATE_SUSPENDED, NULL);
    SetThreadAffinityMask(t[0], 1);
    SetThreadAffinityMask(t[1], 1);
    start = now_ms();
    ResumeThread(t[0]);
    ResumeThread(t[1]);
    r = WaitForMultipleObjects(2, t, TRUE, 120000) == WAIT_OBJECT_0;
    ms = now_ms() - start;
    check(r && g_handoffs >= g_limit, "wait: hand-off on one core", "%lld hand-offs in %.0f ms, %.2f us each",
          g_handoffs, ms, ms * 1000.0 / (double)g_handoffs);
    CloseHandle(t[0]);
    CloseHandle(t[1]);

    g_gate = 0;
    g_released = 0;
    for (i = 0; i < 32; i++) t[i] = (HANDLE)_beginthreadex(NULL, 0, gated, NULL, 0, NULL);
    Sleep(200);
    g_gate = 1;
    WakeByAddressAll((PVOID)&g_gate);
    r = WaitForMultipleObjects(32, t, TRUE, 10000) == WAIT_OBJECT_0;
    check(r && g_released == 32, "wait: wake all", "%ld of 32 waiters released", g_released);
    for (i = 0; i < 32; i++) CloseHandle(t[i]);

    g_gate = 0;
    g_released = 0;
    for (i = 0; i < 4; i++) t[i] = (HANDLE)_beginthreadex(NULL, 0, gated, NULL, 0, NULL);
    Sleep(200);
    WakeByAddressSingle((PVOID)&g_gate);
    Sleep(100);
    check(g_released == 0, "wait: wake without change", "%ld waiters left (they re-check and wait again)", g_released);
    g_gate = 1;
    WakeByAddressSingle((PVOID)&g_gate);
    Sleep(200);
    check(g_released == 1, "wait: wake single", "%ld waiter released", g_released);
    WakeByAddressAll((PVOID)&g_gate);
    WaitForMultipleObjects(4, t, TRUE, 10000);
    for (i = 0; i < 4; i++) CloseHandle(t[i]);

    g_lock = 0;
    g_counter_guarded = 0;
    g_rounds = 200000;
    start = now_ms();
    for (i = 0; i < WORKERS; i++) t[i] = (HANDLE)_beginthreadex(NULL, 0, locker, NULL, 0, NULL);
    r = WaitForMultipleObjects(WORKERS, t, TRUE, 120000) == WAIT_OBJECT_0;
    ms = now_ms() - start;
    check(r && g_counter_guarded == WORKERS * g_rounds, "wait: 8-thread lock", "count %ld of %ld in %.0f ms",
          g_counter_guarded, WORKERS * g_rounds, ms);
    for (i = 0; i < WORKERS; i++) CloseHandle(t[i]);

    {
        FILETIME c0, e0, k0, u0, k1, u1;
        ULONG64 used;

        GetThreadTimes(GetCurrentThread(), &c0, &e0, &k0, &u0);
        start = now_ms();
        for (i = 0; i < 2000; i++) WaitOnAddress(&value, &same, sizeof(value), 1);
        ms = now_ms() - start;
        GetThreadTimes(GetCurrentThread(), &c0, &e0, &k1, &u1);
        used = (((ULONG64)k1.dwHighDateTime << 32) | k1.dwLowDateTime) + (((ULONG64)u1.dwHighDateTime << 32) | u1.dwLowDateTime) -
               (((ULONG64)k0.dwHighDateTime << 32) | k0.dwLowDateTime) - (((ULONG64)u0.dwHighDateTime << 32) | u0.dwLowDateTime);
        check(1, "wait: 2000 one-millisecond waits", "%.0f ms wall, %.1f us of CPU each", ms, (double)used / 10.0 / 2000.0);
    }
    start = now_ms();
    for (i = 0; i < 10000000; i++) WakeByAddressSingle(&value);
    ms = now_ms() - start;
    check(1, "wait: wake with nobody waiting", "%.1f ns each", ms * 0.1);
}

static SRWLOCK g_exit_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE g_exit_cv = CONDITION_VARIABLE_INIT;
static volatile LONG g_exit_word;
static VOID(WINAPI *g_exit_wake)(PVOID);
static PVOID g_exit_target;

static unsigned __stdcall exit_sleeper(void *arg) {
    (void)arg;
    AcquireSRWLockExclusive(&g_exit_lock);
    for (;;) SleepConditionVariableSRW(&g_exit_cv, &g_exit_lock, INFINITE, 0);
    return 0;
}

static unsigned __stdcall exit_waiter(void *arg) {
    LONG zero = 0;

    (void)arg;
    for (;;) WaitOnAddress(&g_exit_word, &zero, sizeof(zero), INFINITE);
    return 0;
}

static void NTAPI exit_callback(PVOID module, DWORD reason, PVOID reserved) {
    (void)module;
    (void)reserved;
    if (reason == DLL_PROCESS_DETACH && g_exit_wake) g_exit_wake(g_exit_target);
}

extern const IMAGE_TLS_DIRECTORY _tls_used;
__attribute__((used)) static const void *const g_exit_tls = &_tls_used;
__attribute__((section(".CRT$XLB"), used)) static const PIMAGE_TLS_CALLBACK g_exit_callback = exit_callback;

static void exit_child(const char *kind) {
    if (!strcmp(kind, "cv")) {
        g_exit_wake = (VOID(WINAPI *)(PVOID))GetProcAddress(GetModuleHandleA("s7kernel.dll"), "WakeConditionVariable");
        g_exit_target = &g_exit_cv;
        CloseHandle((HANDLE)_beginthreadex(NULL, 0, exit_sleeper, NULL, 0, NULL));
    } else {
        g_exit_wake = WakeByAddressAll;
        g_exit_target = (PVOID)&g_exit_word;
        CloseHandle((HANDLE)_beginthreadex(NULL, 0, exit_waiter, NULL, 0, NULL));
    }
    Sleep(300);
    ExitProcess(0x51);
}

static void exit_case(const char *kind, const char *what) {
    char self[MAX_PATH], command[MAX_PATH + 32];
    STARTUPINFOA startup;
    PROCESS_INFORMATION process;
    DWORD code = 0, waited;
    double start;

    GetModuleFileNameA(NULL, self, MAX_PATH);
    snprintf(command, sizeof(command), "\"%s\" --exit-wake %s", self, kind);
    memset(&startup, 0, sizeof(startup));
    startup.cb = sizeof(startup);
    if (!CreateProcessA(self, command, NULL, NULL, FALSE, 0, NULL, NULL, &startup, &process)) {
        check(0, what, "could not start a child (error %lu)", GetLastError());
        return;
    }
    start = now_ms();
    waited = WaitForSingleObject(process.hProcess, 15000);
    if (waited != WAIT_OBJECT_0) TerminateProcess(process.hProcess, 1);
    GetExitCodeProcess(process.hProcess, &code);
    check(waited == WAIT_OBJECT_0 && code == 0x51, what, waited == WAIT_OBJECT_0 ? "ended %.0f ms after it started, code 0x%lX" :
          "still exiting 15 s later, stopped", now_ms() - start, code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
}

static void test_exit(void) {
    exit_case("cv", "exit: wake a dead cv waiter");
    exit_case("address", "exit: wake a dead address waiter");
}

static volatile LONG g_time_bad;

static unsigned __stdcall time_reader(void *arg) {
    FILETIME ft;
    ULONG64 last = 0, t;
    int i;

    (void)arg;
    for (i = 0; i < 2000000; i++) {
        GetSystemTimePreciseAsFileTime(&ft);
        t = ((ULONG64)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
        if (t < last) InterlockedIncrement(&g_time_bad);
        last = t;
    }
    return 0;
}

static ULONG64 ticks(const FILETIME *t) {
    return ((ULONG64)t->dwHighDateTime << 32) | t->dwLowDateTime;
}

static void test_time(void) {
    FILETIME p, before, after;
    ULONG64 a, last = 0, distinct = 0;
    LONG64 worst_low = 0, worst_high = 0, low, high;
    HANDLE t[4];
    double start, ms;
    int i;

    for (i = 0; i < 200000; i++) {
        GetSystemTimeAsFileTime(&before);
        GetSystemTimePreciseAsFileTime(&p);
        GetSystemTimeAsFileTime(&after);
        a = ticks(&p);
        low = (LONG64)(a - ticks(&before));
        high = (LONG64)(a - ticks(&after));
        if (low < worst_low) worst_low = low;
        if (high > worst_high) worst_high = high;
        if (a != last) distinct++;
        last = a;
        if (i % 20000 == 0) Sleep(3);
    }
    check(worst_low >= 0 && worst_high < 170000, "time: stays within one tick of the clock",
          "never behind the clock by more than %.3f ms, never ahead by more than %.3f ms", -worst_low / 10000.0,
          worst_high / 10000.0);
    check(distinct > 10000, "time: resolution", "%llu distinct values in 200000 reads", distinct);
    for (i = 0; i < 4; i++) t[i] = (HANDLE)_beginthreadex(NULL, 0, time_reader, NULL, 0, NULL);
    WaitForMultipleObjects(4, t, TRUE, 120000);
    for (i = 0; i < 4; i++) CloseHandle(t[i]);
    check(g_time_bad == 0, "time: never steps back per thread", "%ld backward steps in 8000000 reads", g_time_bad);
    start = now_ms();
    for (i = 0; i < 5000000; i++) GetSystemTimePreciseAsFileTime(&p);
    ms = now_ms() - start;
    check(1, "time: cost", "%.1f ns per call", ms * 0.2);
    Sleep(1500);
    GetSystemTimeAsFileTime(&before);
    GetSystemTimePreciseAsFileTime(&p);
    GetSystemTimeAsFileTime(&after);
    low = (LONG64)(ticks(&p) - ticks(&before));
    high = (LONG64)(ticks(&p) - ticks(&after));
    check(low >= 0 && high < 170000, "time: after a sleep", "%.3f ms past the clock read before it", low / 10000.0);
}

static void test_stack(void) {
    ULONG_PTR low = 0, high = 0, here = (ULONG_PTR)&low;
    MEMORY_BASIC_INFORMATION mbi;

    GetCurrentThreadStackLimits(&low, &high);
    VirtualQuery(&low, &mbi, sizeof(mbi));
    check(low < here && here < high && low == (ULONG_PTR)mbi.AllocationBase, "stack limits",
          "%p..%p (%llu KB), allocation base %p", (void *)low, (void *)high, (unsigned long long)(high - low) / 1024,
          mbi.AllocationBase);
}

static int g_progress_calls;

static int CALLBACK copy_progress(const void *message, PVOID context) {
    (void)message;
    (void)context;
    g_progress_calls++;
    return 0;
}

static void test_files(void) {
    WCHAR dir[MAX_PATH], a[MAX_PATH], b[MAX_PATH];
    CF2 params;
    CP2 copy;
    HANDLE h;
    DWORD n = 0, i;
    static char data[300000], back[300000];
    HRESULT hr;
    char page[8192];
    struct { PVOID address; SIZE_T size; } range = {page, sizeof(page)};

    GetTempPathW(MAX_PATH, dir);
    wsprintfW(a, L"%ss7test-%lu-a.bin", dir, GetCurrentProcessId());
    wsprintfW(b, L"%ss7test-%lu-b.bin", dir, GetCurrentProcessId());
    for (i = 0; i < sizeof(data); i++) data[i] = (char)(i * 7 + (i >> 8));
    memset(&params, 0, sizeof(params));
    params.size = sizeof(params);
    params.attributes = FILE_ATTRIBUTE_NORMAL;
    params.flags = FILE_FLAG_SEQUENTIAL_SCAN;
    h = CreateFile2(a, GENERIC_WRITE, 0, CREATE_ALWAYS, &params);
    check(h != INVALID_HANDLE_VALUE, "CreateFile2: create", "handle %p error %lu", h, GetLastError());
    if (h != INVALID_HANDLE_VALUE) {
        WriteFile(h, data, sizeof(data), &n, NULL);
        CloseHandle(h);
    }
    h = CreateFile2(a, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, NULL);
    check(h != INVALID_HANDLE_VALUE && GetFileSize(h, NULL) == sizeof(data), "CreateFile2: no parameters", "size %lu",
          h != INVALID_HANDLE_VALUE ? GetFileSize(h, NULL) : 0);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    h = CreateFile2(L"C:\\no-such-folder-s7\\x.bin", GENERIC_READ, 0, OPEN_EXISTING, NULL);
    check(h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PATH_NOT_FOUND, "CreateFile2: missing path", "error %lu",
          GetLastError());
    memset(&copy, 0, sizeof(copy));
    copy.size = sizeof(copy);
    copy.progress = (PVOID)copy_progress;
    hr = CopyFile2(a, b, &copy);
    h = CreateFileW(b, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    n = 0;
    if (h != INVALID_HANDLE_VALUE) {
        ReadFile(h, back, sizeof(back), &n, NULL);
        CloseHandle(h);
    }
    check(hr == S_OK && n == sizeof(data) && !memcmp(data, back, sizeof(data)), "CopyFile2: copy",
          "hr %08lx, %lu bytes equal, %d progress calls", (unsigned long)hr, n, g_progress_calls);
    copy.flags = COPY_FILE_FAIL_IF_EXISTS;
    copy.progress = NULL;
    hr = CopyFile2(a, b, &copy);
    check(hr == HRESULT_FROM_WIN32(ERROR_FILE_EXISTS), "CopyFile2: fail if exists", "hr %08lx", (unsigned long)hr);
    hr = CopyFile2(a, b, NULL);
    check(hr == S_OK, "CopyFile2: no parameters", "hr %08lx", (unsigned long)hr);
    DeleteFileW(a);
    DeleteFileW(b);
    check(PrefetchVirtualMemory(GetCurrentProcess(), 1, &range, 0), "PrefetchVirtualMemory", "accepted");
}

static int lookup(const WCHAR *name, int family, DWORD wait_ms, BOOL cancel, int *error, int *count) {
    ADDRINFOEXW hints, *found = NULL, *p;
    OVERLAPPED ov;
    HANDLE handle = NULL;
    DWORD waited;
    int r;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = family;
    hints.ai_flags = AI_ADDRCONFIG;
    memset(&ov, 0, sizeof(ov));
    ov.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
    r = GetAddrInfoExW(name, NULL, NS_ALL, NULL, &hints, &found, NULL, &ov, NULL, &handle);
    *count = 0;
    if (r != WSA_IO_PENDING) {
        *error = r;
        CloseHandle(ov.hEvent);
        if (found) FreeAddrInfoExW(found);
        return 0;
    }
    if (cancel) GetAddrInfoExCancel(&handle);
    waited = WaitForSingleObject(ov.hEvent, wait_ms);
    *error = waited == WAIT_OBJECT_0 ? (int)ov.Internal : -1;
    for (p = found; p; p = p->ai_next) (*count)++;
    if (found) FreeAddrInfoExW(found);
    CloseHandle(ov.hEvent);
    return 1;
}

static volatile LONG g_done;
static int g_routine_error = -2;

static void CALLBACK lookup_done(DWORD error, DWORD bytes, LPWSAOVERLAPPED ov) {
    (void)bytes;
    (void)ov;
    g_routine_error = (int)error;
    InterlockedExchange(&g_done, 1);
}

static void test_dns(void) {
    WSADATA wsa;
    ADDRINFOEXW hints, *found = NULL;
    OVERLAPPED ov;
    HANDLE handles[64], h;
    OVERLAPPED ovs[64];
    ADDRINFOEXW *results[64];
    int pending, error, count, i, r, good = 0;
    double start, ms;

    WSAStartup(MAKEWORD(2, 2), &wsa);
    start = now_ms();
    pending = lookup(L"www.roblox.com", AF_UNSPEC, 15000, FALSE, &error, &count);
    ms = now_ms() - start;
    check(pending && error == 0 && count > 0, "lookup: pending, then answered", "pending %d error %d, %d address(es), %.0f ms",
          pending, error, count, ms);
    pending = lookup(L"localhost", AF_INET, 15000, FALSE, &error, &count);
    check(error == 0 && count > 0, "lookup: localhost", "pending %d error %d, %d address(es)", pending, error, count);
    pending = lookup(L"no-such-host-s7.invalid", AF_UNSPEC, 20000, FALSE, &error, &count);
    check(error == WSAHOST_NOT_FOUND || error == WSANO_DATA || error == WSATRY_AGAIN, "lookup: unknown name",
          "pending %d error %d", pending, error);
    start = now_ms();
    pending = lookup(L"slow-cancel-s7.invalid", AF_UNSPEC, 20000, TRUE, &error, &count);
    ms = now_ms() - start;
    check(pending && (error == WSA_E_CANCELLED || error == WSAHOST_NOT_FOUND), "lookup: cancel",
          "error %d after %.0f ms", error, ms);

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    memset(&ov, 0, sizeof(ov));
    g_done = 0;
    h = NULL;
    r = GetAddrInfoExW(L"www.roblox.com", NULL, NS_ALL, NULL, &hints, &found, NULL, &ov, lookup_done, &h);
    for (i = 0; i < 1500 && !g_done; i++) SleepEx(10, TRUE);
    check(r == WSA_IO_PENDING && g_done && g_routine_error == 0 && found, "lookup: completion routine",
          "returned %d, routine error %d", r, g_routine_error);
    if (found) FreeAddrInfoExW(found);

    found = NULL;
    r = GetAddrInfoExW(L"www.roblox.com", NULL, NS_ALL, NULL, &hints, &found, NULL, NULL, NULL, NULL);
    check(r == 0 && found, "lookup: plain call", "returned %d", r);
    if (found) FreeAddrInfoExW(found);

    start = now_ms();
    for (i = 0; i < 64; i++) {
        memset(&ovs[i], 0, sizeof(ovs[i]));
        ovs[i].hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
        results[i] = NULL;
        handles[i] = NULL;
        r = GetAddrInfoExW(i & 1 ? L"www.roblox.com" : L"setup.rbxcdn.com", NULL, NS_ALL, NULL, &hints, &results[i], NULL,
                           &ovs[i], NULL, &handles[i]);
        if (r != WSA_IO_PENDING && r != 0) ovs[i].Internal = (ULONG_PTR)r, SetEvent(ovs[i].hEvent);
        if (r == 0) SetEvent(ovs[i].hEvent);
    }
    for (i = 0; i < 64; i++) {
        if (WaitForSingleObject(ovs[i].hEvent, 30000) == WAIT_OBJECT_0 && ovs[i].Internal == 0 && results[i]) good++;
        if (results[i]) FreeAddrInfoExW(results[i]);
        CloseHandle(ovs[i].hEvent);
    }
    ms = now_ms() - start;
    check(good == 64, "lookup: 64 at once", "%d answered in %.0f ms", good, ms);
    h = (HANDLE)(ULONG_PTR)0x12345;
    r = GetAddrInfoExCancel(&h);
    check(r != 0, "lookup: cancel of a stale handle", "returned %d", r);
}

static void test_user(void) {
    RECT a = {100, 100, 500, 400}, b = {100, 100, 500, 400}, c = {100, 100, 500, 400};
    HWND desktop = GetDesktopWindow();
    UINT dpi = GetDpiForSystem(), wdpi = GetDpiForWindow(desktop);
    IMS source = {99, 99};
    BOOL r;

    check(dpi >= 96 && wdpi >= dpi, "dpi: system and window", "%u and %u", dpi, wdpi);
    SetLastError(0);
    check(GetDpiForWindow((HWND)(ULONG_PTR)0x7FFFFFF0) == 0 && GetLastError() == ERROR_INVALID_PARAMETER,
          "dpi: bad window", "error %lu", GetLastError());
    check(GetSystemMetricsForDpi(SM_CYCAPTION, wdpi) >= GetSystemMetrics(SM_CYCAPTION), "metrics: same dpi",
          "caption %d", GetSystemMetricsForDpi(SM_CYCAPTION, dpi));
    check(GetSystemMetricsForDpi(SM_CYCAPTION, dpi * 2) >= GetSystemMetrics(SM_CYCAPTION) * 2 - 2 &&
          GetSystemMetricsForDpi(SM_CMONITORS, dpi * 2) == GetSystemMetrics(SM_CMONITORS),
          "metrics: doubled dpi", "caption %d, monitors %d", GetSystemMetricsForDpi(SM_CYCAPTION, dpi * 2),
          GetSystemMetricsForDpi(SM_CMONITORS, dpi * 2));
    AdjustWindowRectEx(&a, WS_OVERLAPPEDWINDOW, TRUE, 0);
    AdjustWindowRectExForDpi(&b, WS_OVERLAPPEDWINDOW, TRUE, 0, dpi);
    AdjustWindowRectExForDpi(&c, WS_OVERLAPPEDWINDOW, TRUE, 0, dpi * 2);
    check(EqualRect(&a, &b) && c.top < b.top, "adjust rect", "frame top %ld at dpi %u, %ld at %u", 100 - b.top, dpi,
          100 - c.top, dpi * 2);
    r = GetCurrentInputMessageSource(&source);
    check(source.origin != 2, "input source", "returned %d, device %lu origin %lu", r, source.device, source.origin);
}

typedef BOOL (WINAPI *VerifyFn)(LPOSVERSIONINFOEXW, DWORD, DWORDLONG);

static BOOL at_least(VerifyFn verify, DWORD major, DWORD minor, DWORD build) {
    OSVERSIONINFOEXW v;
    DWORD mask = VER_MAJORVERSION | VER_MINORVERSION | (build ? VER_BUILDNUMBER : VER_SERVICEPACKMAJOR);
    DWORDLONG ge = VerSetConditionMask(VerSetConditionMask(0, VER_MAJORVERSION, VER_GREATER_EQUAL), VER_MINORVERSION,
                                       VER_GREATER_EQUAL);

    memset(&v, 0, sizeof(v));
    v.dwOSVersionInfoSize = sizeof(v);
    v.dwMajorVersion = major;
    v.dwMinorVersion = minor;
    v.dwBuildNumber = build;
    ge = VerSetConditionMask(ge, build ? VER_BUILDNUMBER : VER_SERVICEPACKMAJOR, VER_GREATER_EQUAL);
    return verify(&v, mask, ge);
}

static void test_misc(void) {
    BYTE a[64], b[64];
    HS s = NULL, d = NULL, ref = NULL, empty = (HS)1;
    HSH header;
    UINT32 len = 0;
    INT32 order = 5;
    HRESULT hr;
    void *instance = (void *)1;
    VerifyFn windows = (VerifyFn)(void *)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "VerifyVersionInfoW");
    BOOL ten, ten_build, eleven, eight, seven;

    memset(a, 0, sizeof(a));
    memset(b, 0, sizeof(b));
    check(ProcessPrng(a, sizeof(a)) && ProcessPrng(b, sizeof(b)) && memcmp(a, b, sizeof(a)), "ProcessPrng",
          "two different 64-byte blocks, first bytes %02x %02x %02x %02x", a[0], a[1], a[2], a[3]);
    hr = WindowsCreateString(L"Windows.UI.ViewManagement.UISettings", 36, &s);
    check(hr == S_OK && WindowsGetStringLen(s) == 36 && !lstrcmpW(WindowsGetStringRawBuffer(s, &len), L"Windows.UI.ViewManagement.UISettings") && len == 36,
          "string: create", "hr %08lx length %u", (unsigned long)hr, WindowsGetStringLen(s));
    hr = WindowsDuplicateString(s, &d);
    WindowsCreateStringReference(L"Windows.UI.ViewManagement.UISettings", 36, &header, &ref);
    WindowsCompareStringOrdinal(d, ref, &order);
    check(hr == S_OK && order == 0, "string: duplicate, reference, compare", "order %d", order);
    WindowsCreateString(L"", 0, &empty);
    check(empty == NULL && WindowsGetStringLen(NULL) == 0 && *WindowsGetStringRawBuffer(NULL, NULL) == 0, "string: empty",
          "null handle");
    WindowsDeleteString(d);
    WindowsDeleteString(s);
    hr = RoInitialize(1);
    check(hr == S_OK || hr == S_FALSE, "RoInitialize", "hr %08lx", (unsigned long)hr);
    WindowsCreateStringReference(L"Windows.UI.ViewManagement.UISettings", 36, &header, &ref);
    hr = RoActivateInstance(ref, &instance);
    check(1, "RoActivateInstance", "hr %08lx instance %p", (unsigned long)hr, instance);
    if (hr >= 0 && instance) (*(void (**)(void *))(*(void ***)instance + 2))(instance);
    RoUninitialize();

    ten = at_least(VerifyVersionInfoW, 10, 0, 0);
    ten_build = at_least(VerifyVersionInfoW, 10, 0, 16299);
    eleven = at_least(VerifyVersionInfoW, 11, 0, 0);
    eight = at_least(VerifyVersionInfoW, 6, 2, 0);
    seven = at_least(VerifyVersionInfoW, 6, 1, 0);
    check(ten && seven == at_least(windows, 6, 1, 0) && ten_build == at_least(windows, 10, 0, 16299) &&
              eleven == at_least(windows, 11, 0, 0) &&
              eight == at_least(windows, 6, 2, 0),
          "version questions", "at least 10.0: %d (Windows says %d), 10.0 build 16299: %d, 11: %d, 6.2: %d, 6.1: %d", ten,
          at_least(windows, 10, 0, 0), ten_build, eleven, eight, seven);
}

typedef ULONG(WINAPI *EventRegisterFn)(const GUID *, PVOID, PVOID, ULONGLONG *);
typedef ULONG(WINAPI *EventUnregisterFn)(ULONGLONG);
typedef ULONG(WINAPI *EventSetFn)(ULONGLONG, int, PVOID, ULONG);

static void test_events(void) {
    static const GUID provider = {0x5d1a3f2c, 0x7c4e, 0x4b9a, {0x9e, 0x31, 0x6f, 0x0b, 0x2d, 0x88, 0x14, 0x57}};
    static const BYTE traits[] = {10, 0, 's', '7', 'l', 'a', 'y', 'e', 'r', 0};
    HMODULE advapi = LoadLibraryW(L"advapi32.dll"), ours = GetModuleHandleW(L"s7adv.dll");
    EventRegisterFn reg = (EventRegisterFn)(void *)GetProcAddress(advapi, "EventRegister");
    EventUnregisterFn unreg = (EventUnregisterFn)(void *)GetProcAddress(advapi, "EventUnregister");
    EventSetFn real = (EventSetFn)(void *)GetProcAddress(advapi, "EventSetInformation");
    EventSetFn stand_in = ours ? (EventSetFn)(void *)GetProcAddress(ours, "EventSetInformation") : NULL;
    ULONGLONG a = 0, b = 0;
    ULONG mine, theirs, status;

    check(stand_in && stand_in != real && GetProcAddress(ours, "EventRegister") == (FARPROC)(void *)reg,
          "events: stand-in and forwarders", "s7adv %p, advapi32 %p%s", (void *)stand_in, (void *)real,
          real ? "" : " (Windows has none)");
    status = reg ? reg(&provider, NULL, NULL, &a) : ERROR_PROC_NOT_FOUND;
    if (!status) status = reg(&provider, NULL, NULL, &b);
    mine = EventSetInformation(a, 2, (PVOID)traits, sizeof(traits));
    theirs = real ? real(b, 2, (PVOID)traits, sizeof(traits)) : ERROR_NOT_SUPPORTED;
    check(!status && mine == theirs, "events: provider traits", "register %lu, stand-in %lu, %s %lu", status, mine,
          real ? "advapi32" : "expected", theirs);
    mine = EventSetInformation(0, 2, (PVOID)traits, sizeof(traits));
    theirs = real ? real(0, 2, (PVOID)traits, sizeof(traits)) : ERROR_NOT_SUPPORTED;
    check(mine == theirs, "events: no provider", "stand-in %lu, %s %lu", mine, real ? "advapi32" : "expected", theirs);
    if (a) unreg(a);
    if (b) unreg(b);
}

typedef HMODULE(WINAPI *LoadFn)(LPCWSTR, HANDLE, DWORD);
typedef HMODULE(WINAPI *LoaderFn)(LPCWSTR, DWORD);

static void test_load(void) {
    LoadFn ours = (LoadFn)(void *)GetProcAddress(GetModuleHandleW(L"s7kernel.dll"), "LoadLibraryExW");
    LoadFn real = (LoadFn)(void *)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryExW");
    BOOL known = GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "AddDllDirectory") != NULL;
    WCHAR system[MAX_PATH], copy[MAX_PATH], from[MAX_PATH], helper[MAX_PATH], *slash;
    HMODULE a, b, c, loader;
    LoaderFn as_loader;
    DWORD ea, eb;

    GetModuleFileNameW(NULL, helper, MAX_PATH);
    slash = wcsrchr(helper, L'\\');
    lstrcpyW(slash ? slash + 1 : helper, L"WebView2Loader.dll");
    loader = LoadLibraryW(helper);
    as_loader = loader ? (LoaderFn)(void *)GetProcAddress(loader, "s7_load_as_loader") : NULL;
    if (!as_loader) {
        check(0, "load: test loader", "no WebView2Loader.dll test copy next to the exe (error %lu)", GetLastError());
        return;
    }
    GetSystemDirectoryW(system, MAX_PATH);
    lstrcatW(system, L"\\version.dll");
    SetLastError(0);
    b = real(L"version.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    eb = GetLastError();
    a = as_loader(L"version.dll", LOAD_LIBRARY_SEARCH_SYSTEM32);
    check(ours && ours != real && a && a == GetModuleHandleW(system) &&
              (known ? a == b : !b && eb == ERROR_INVALID_PARAMETER),
          "load: system32 by name for webview2loader", "stand-in %p, Windows %p (error %lu), %s", (void *)a,
          (void *)b, eb, known ? "Windows knows the flag" : "Windows lacks the flag");
    SetLastError(0);
    c = ours(L"kernel32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    ea = GetLastError();
    SetLastError(0);
    b = real(L"kernel32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    eb = GetLastError();
    check(c == b && (c || ea == eb), "load: other callers get what Windows gives",
          "stand-in %p error %lu, Windows %p error %lu", (void *)c, ea, (void *)b, eb);
    SetLastError(0);
    a = as_loader(L"s7-not-there.dll", LOAD_LIBRARY_SEARCH_SYSTEM32);
    ea = GetLastError();
    check(!a && ea == ERROR_MOD_NOT_FOUND, "load: missing dll", "error %lu", ea);

    GetModuleFileNameW(GetModuleHandleW(L"s7bcp.dll"), from, MAX_PATH);
    lstrcpyW(copy, from);
    slash = wcsrchr(copy, L'\\');
    lstrcpyW(slash ? slash + 1 : copy, L"s7loadtest.dll");
    if (!CopyFileW(from, copy, FALSE)) {
        check(0, "load: next to the exe", "could not copy s7bcp.dll (error %lu)", GetLastError());
        return;
    }
    SetLastError(0);
    a = as_loader(L"s7loadtest.dll", LOAD_LIBRARY_SEARCH_SYSTEM32);
    ea = GetLastError();
    check(!a && ea == ERROR_MOD_NOT_FOUND, "load: only system32 is searched",
          "a dll next to the exe gives %p, error %lu", (void *)a, ea);
    c = ours(L"s7loadtest.dll", NULL, 0);
    check(c != NULL, "load: other flags unchanged", "flags 0 found it next to the exe: %p", (void *)c);
    SetLastError(0);
    b = real(copy, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    eb = GetLastError();
    SetLastError(0);
    a = ours(copy, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    ea = GetLastError();
    check(a == b && (a || ea == eb), "load: a path is passed on", "stand-in %p error %lu, Windows %p error %lu",
          (void *)a, ea, (void *)b, eb);
    if (a) FreeLibrary(a);
    if (b) FreeLibrary(b);
    if (c) FreeLibrary(c);
    DeleteFileW(copy);
}

DEFINE_GUID(LowLatencyMode, 0x9c27891a, 0xed7a, 0x40e1, 0x88, 0xe8, 0xb2, 0x27, 0x27, 0xa0, 0x24, 0xee);

static HRESULT video_type(IMFMediaType **type, REFGUID format, UINT32 width, UINT32 height, BOOL encoded) {
    HRESULT hr = MFCreateMediaType(type);

    if (FAILED(hr)) return hr;
    IMFMediaType_SetGUID(*type, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    IMFMediaType_SetGUID(*type, &MF_MT_SUBTYPE, format);
    IMFMediaType_SetUINT64(*type, &MF_MT_FRAME_SIZE, ((UINT64)width << 32) | height);
    IMFMediaType_SetUINT32(*type, &MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    IMFMediaType_SetUINT64(*type, &MF_MT_PIXEL_ASPECT_RATIO, ((UINT64)1 << 32) | 1);
    IMFMediaType_SetUINT64(*type, &MF_MT_FRAME_RATE, ((UINT64)30 << 32) | 1);
    if (encoded) {
        IMFMediaType_SetUINT32(*type, &MF_MT_MPEG2_PROFILE, 77);
        IMFMediaType_SetUINT32(*type, &MF_MT_AVG_BITRATE, 2000000);
    }
    return S_OK;
}

static BOOL feed(IMFTransform *encoder, DWORD width, DWORD height, int index) {
    DWORD size = width * height * 3 / 2;
    IMFMediaBuffer *buffer = NULL;
    IMFSample *sample = NULL;
    BYTE *data = NULL;
    HRESULT hr;

    if (FAILED(MFCreateAlignedMemoryBuffer(size, MF_16_BYTE_ALIGNMENT, &buffer))) return FALSE;
    IMFMediaBuffer_Lock(buffer, &data, NULL, NULL);
    memset(data, 40 + index * 9, width * height);
    memset(data + width * height, 128, size - width * height);
    IMFMediaBuffer_Unlock(buffer);
    IMFMediaBuffer_SetCurrentLength(buffer, size);
    MFCreateSample(&sample);
    IMFSample_AddBuffer(sample, buffer);
    IMFSample_SetSampleTime(sample, (LONGLONG)index * 333333);
    IMFSample_SetSampleDuration(sample, 333333);
    hr = IMFTransform_ProcessInput(encoder, 0, sample, 0);
    IMFSample_Release(sample);
    IMFMediaBuffer_Release(buffer);
    return SUCCEEDED(hr);
}

static int collect(IMFTransform *encoder, LONGLONG *bytes) {
    int packets = 0;

    for (;;) {
        MFT_OUTPUT_STREAM_INFO info;
        MFT_OUTPUT_DATA_BUFFER out;
        IMFMediaBuffer *buffer = NULL;
        DWORD length = 0, status = 0;
        HRESULT hr;

        if (FAILED(IMFTransform_GetOutputStreamInfo(encoder, 0, &info))) return -1;
        memset(&out, 0, sizeof(out));
        MFCreateSample(&out.pSample);
        MFCreateMemoryBuffer(info.cbSize ? info.cbSize : 1 << 20, &buffer);
        IMFSample_AddBuffer(out.pSample, buffer);
        hr = IMFTransform_ProcessOutput(encoder, 0, 1, &out, &status);
        if (hr == S_OK) {
            IMFSample_GetTotalLength(out.pSample, &length);
            packets++;
            *bytes += length;
        }
        if (out.pEvents) IMFCollection_Release(out.pEvents);
        IMFSample_Release(out.pSample);
        IMFMediaBuffer_Release(buffer);
        if (hr != S_OK) return packets;
    }
}

static void test_media(void) {
    MFT_REGISTER_TYPE_INFO h264 = {MFMediaType_Video, MFVideoFormat_H264};
    IMFActivate **found = NULL;
    IMFTransform *encoder = NULL, *again = NULL;
    IMFAttributes *store = NULL, *second = NULL;
    IMFMediaType *out = NULL, *in = NULL;
    IUnknown *unknown = NULL;
    WCHAR name[200] = L"";
    UINT32 count = 0, i, length = 0, value = 0, items = 0;
    LONGLONG bytes = 0;
    HRESULT hr;
    int packets = 0, frame;

    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    hr = MFStartup((0x0002 << 16) | 0x0070, MFSTARTUP_FULL);
    check(hr == S_OK, "media: start", "hr %08lx", (unsigned long)hr);
    if (FAILED(hr)) return;
    hr = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, 0, NULL, &h264, &found, &count);
    check(hr == S_OK && count > 0 && found, "media: H.264 encoders listed", "hr %08lx, %u found", (unsigned long)hr, count);
    if (FAILED(hr) || !count) goto done;
    hr = IMFActivate_GetString(found[0], &MFT_FRIENDLY_NAME_Attribute, name, 200, &length);
    IMFActivate_GetCount(found[0], &items);
    check(hr == S_OK && length > 0 && items > 0, "media: entry answers as itself", "'%ls', %u attributes", name, items);
    hr = IMFActivate_QueryInterface(found[0], &IID_IUnknown, (void **)&unknown);
    check(hr == S_OK && unknown == (IUnknown *)found[0], "media: entry identity", "hr %08lx", (unsigned long)hr);
    if (unknown) IUnknown_Release(unknown);
    hr = IMFActivate_ActivateObject(found[0], &IID_IMFTransform, (void **)&encoder);
    check(hr == S_OK && encoder, "media: encoder created", "hr %08lx", (unsigned long)hr);
    if (FAILED(hr) || !encoder) goto done;
    hr = IMFTransform_GetAttributes(encoder, &store);
    check(hr == S_OK && store, "media: encoder has attributes", "hr %08lx", (unsigned long)hr);
    if (store) {
        hr = IMFAttributes_SetUINT32(store, &LowLatencyMode, 1);
        IMFTransform_GetAttributes(encoder, &second);
        if (second) IMFAttributes_GetUINT32(second, &LowLatencyMode, &value);
        check(hr == S_OK && value == 1, "media: attributes are kept", "set %08lx, read back %u", (unsigned long)hr, value);
    }
    hr = IMFTransform_QueryInterface(encoder, &IID_IMFTransform, (void **)&again);
    check(hr == S_OK && again == encoder, "media: encoder identity", "hr %08lx", (unsigned long)hr);
    if (again) IMFTransform_Release(again);
    video_type(&out, &MFVideoFormat_H264, 640, 480, TRUE);
    video_type(&in, &MFVideoFormat_IYUV, 640, 480, FALSE);
    hr = IMFTransform_SetOutputType(encoder, 0, out, 0);
    if (SUCCEEDED(hr)) hr = IMFTransform_SetInputType(encoder, 0, in, 0);
    check(hr == S_OK, "media: types accepted", "hr %08lx", (unsigned long)hr);
    if (SUCCEEDED(hr)) {
        IMFTransform_ProcessMessage(encoder, MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        IMFTransform_ProcessMessage(encoder, MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
        for (frame = 0; frame < 12 && feed(encoder, 640, 480, frame); frame++) packets += collect(encoder, &bytes);
        IMFTransform_ProcessMessage(encoder, MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        IMFTransform_ProcessMessage(encoder, MFT_MESSAGE_COMMAND_DRAIN, 0);
        packets += collect(encoder, &bytes);
        check(frame == 12 && packets == 12, "media: 12 frames in, 12 packets out", "%d frames, %d packets, %lld bytes", frame, packets,
              bytes);
    }

done:
    if (in) IMFMediaType_Release(in);
    if (out) IMFMediaType_Release(out);
    if (second) IMFAttributes_Release(second);
    if (store) IMFAttributes_Release(store);
    if (encoder) IMFTransform_Release(encoder);
    for (i = 0; i < count; i++) {
        IMFActivate_ShutdownObject(found[i]);
        IMFActivate_Release(found[i]);
    }
    if (found) CoTaskMemFree(found);
    MFShutdown();
    CoUninitialize();
}

static void test_stand_in(void) {
    typedef HRESULT(WINAPI * StartFn)(ULONG, DWORD);
    typedef HRESULT(WINAPI * ShutdownFn)(void);
    typedef HRESULT(WINAPI * EnumFn)(GUID, UINT32, const MFT_REGISTER_TYPE_INFO *, const MFT_REGISTER_TYPE_INFO *,
                                     IMFActivate ***, UINT32 *);
    typedef HRESULT(WINAPI * OneFn)(void **);
    typedef HRESULT(WINAPI * AttributesFn)(void **, UINT32);
    typedef HRESULT(WINAPI * BufferFn)(DWORD, void **);
    typedef HRESULT(WINAPI * AlignedFn)(DWORD, DWORD, void **);
    typedef HRESULT(WINAPI * ManagerFn)(UINT *, void **);
    typedef HRESULT(WINAPI * SurfaceFn)(REFIID, IUnknown *, UINT, BOOL, void **);
    typedef HRESULT(WINAPI * FromSurfaceFn)(IUnknown *, void **);
    static const GUID any = {0, 0, 0, {0, 0, 0, 0, 0, 0, 0, 0}};
    HMODULE stand_in = LoadLibraryW(L"s7nomf.dll");
    IMFActivate **found = (IMFActivate **)1;
    UINT32 count = 7;
    UINT token = 7;
    void *out[8];
    HRESULT made[8];
    int i, cleared = 1, refused = 1;

    check(stand_in != NULL, "stand-in: loads", "error %lu", stand_in ? 0UL : GetLastError());
    if (!stand_in) return;
    for (i = 0; i < 8; i++) out[i] = (void *)1;
    made[0] = ((AttributesFn)GetProcAddress(stand_in, "MFCreateAttributes"))(&out[0], 4);
    made[1] = ((OneFn)GetProcAddress(stand_in, "MFCreateMediaType"))(&out[1]);
    made[2] = ((OneFn)GetProcAddress(stand_in, "MFCreateSample"))(&out[2]);
    made[3] = ((BufferFn)GetProcAddress(stand_in, "MFCreateMemoryBuffer"))(4096, &out[3]);
    made[4] = ((AlignedFn)GetProcAddress(stand_in, "MFCreateAlignedMemoryBuffer"))(4096, 15, &out[4]);
    made[5] = ((ManagerFn)GetProcAddress(stand_in, "MFCreateDXGIDeviceManager"))(&token, &out[5]);
    made[6] = ((SurfaceFn)GetProcAddress(stand_in, "MFCreateDXGISurfaceBuffer"))(&any, NULL, 0, FALSE, &out[6]);
    made[7] = ((FromSurfaceFn)GetProcAddress(stand_in, "MFCreateVideoSampleFromSurface"))(NULL, &out[7]);
    for (i = 0; i < 8; i++) {
        if (out[i]) cleared = 0;
        if (made[i] != E_NOTIMPL) refused = 0;
    }
    check(((StartFn)GetProcAddress(stand_in, "MFStartup"))((0x0002 << 16) | 0x0070, MFSTARTUP_FULL) == E_NOTIMPL,
          "stand-in: MFStartup refuses", "");
    check(refused && cleared && token == 0, "stand-in: nothing gets made", "refused %d, cleared %d, token %u", refused, cleared,
          token);
    check(((EnumFn)GetProcAddress(stand_in, "MFTEnumEx"))(MFT_CATEGORY_VIDEO_DECODER, MFT_ENUM_FLAG_ALL, NULL, NULL, &found,
                                                         &count) == S_OK && !found && count == 0,
          "stand-in: no transforms listed", "%u listed", count);
    check(((ShutdownFn)GetProcAddress(stand_in, "MFShutdown"))() == S_OK, "stand-in: MFShutdown is fine", "");
    FreeLibrary(stand_in);
}

int main(int argc, char **argv) {
    static const struct { const char *name; void (*run)(void); } tests[] = {
        {"wait", test_wait}, {"time", test_time}, {"stack", test_stack}, {"files", test_files},
        {"dns", test_dns}, {"user", test_user}, {"misc", test_misc}, {"events", test_events}, {"load", test_load},
        {"media", test_media}, {"stand-in", test_stand_in}, {"exit", test_exit},
    };
    int i, j;

    if (argc == 3 && !strcmp(argv[1], "--exit-wake")) exit_child(argv[2]);
    for (i = 0; i < (int)(sizeof(tests) / sizeof(tests[0])); i++) {
        int wanted = argc < 2;
        for (j = 1; j < argc; j++) wanted |= !strcmp(argv[j], tests[i].name);
        if (wanted) tests[i].run();
    }
    printf("passed %d failed %d\n", passed, failed);
    return failed ? 1 : 0;
}
