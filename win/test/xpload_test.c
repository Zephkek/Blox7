#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#include <windows.h>
#include <stdio.h>

#ifdef THE_LIBRARY

static __thread int t_count = 0x1234;
static __thread char t_zeros[64];
static CRITICAL_SECTION g_section;
static int g_attached;

__declspec(dllexport) int count_up(void) {
    int i, sum = 0;
    EnterCriticalSection(&g_section);
    for (i = 0; i < 64; i++) sum += t_zeros[i];
    t_zeros[t_count & 63]++;
    LeaveCriticalSection(&g_section);
    return g_attached == 1 && sum == t_count - 0x1234 ? t_count++ : -1;
}

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, void *reserved) {
    (void)self; (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) g_attached += InitializeCriticalSectionEx(&g_section, 100, 0);
    return TRUE;
}

#else

#include "../boot/xp.h"

static int (*g_count_up)(void);
static HANDLE g_go;
static volatile LONG g_wrong;

static DWORD WINAPI counts(void *unused) {
    int i;
    (void)unused;
    WaitForSingleObject(g_go, INFINITE);
    for (i = 0; i < 50; i++)
        if (g_count_up() != 0x1234 + i) InterlockedIncrement(&g_wrong);
    return 0;
}

int main(void) {
    HANDLE threads[8];
    HMODULE lib;
    WCHAR path[MAX_PATH];
    int i, failed = 0;
    g_go = CreateEventW(NULL, TRUE, FALSE, NULL);
    for (i = 0; i < 4; i++) threads[i] = CreateThread(NULL, 0, counts, NULL, 0, NULL);
    Sleep(50);
    GetModuleFileNameW(NULL, path, MAX_PATH);
    wcscpy(wcsrchr(path, L'\\') + 1, L"xpload_lib.dll");
    lib = xp_load(path);
    printf("%s the library: %p (error %lu)\n", lib ? "ok  " : "FAIL", (void *)lib, lib ? 0 : GetLastError());
    if (!lib) return 1;
    g_count_up = (int (*)(void))(void *)GetProcAddress(lib, "count_up");
    SetEvent(g_go);
    for (; i < 8; i++) threads[i] = CreateThread(NULL, 0, counts, NULL, 0, NULL);
    WaitForMultipleObjects(8, threads, TRUE, 10000);
    counts(NULL);
    printf("%s four threads from before, four new ones and the first count for themselves (%ld wrong)\n", g_wrong ? "FAIL" : "ok  ", g_wrong);
    failed += g_wrong != 0;
    lib = xp_load(path) == lib && GetModuleHandleW(L"xpload_lib.dll") == lib ? lib : NULL;
    printf("%s loading it again gives the same one\n", lib ? "ok  " : "FAIL");
    failed += !lib;
    lib = xp_load(L"C:\\no such folder\\no.dll");
    printf("%s a missing file is an error (%lu)\n", !lib && GetLastError() == ERROR_MOD_NOT_FOUND ? "ok  " : "FAIL", GetLastError());
    failed += lib != NULL;
    lib = xp_load(L"version.dll");
    printf("%s a library of Windows\n", lib ? "ok  " : "FAIL");
    failed += !lib;
    printf("%s\n", failed ? "FAILED" : "all passed");
    return failed != 0;
}

#endif
