#include "layer.h"
#include <bcrypt.h>

#ifdef S7_VISTA
__attribute__((used)) static void *const g_started_before_us[] = {BCryptGenRandom};
#else
NTSTATUS WINAPI GetRngInterface(LPCWSTR provider, void **functions, ULONG flags);

__attribute__((used)) static void *const g_started_before_us[] = {BCryptGenRandom, GetRngInterface};
#endif

void WINAPI S7Anchor(void) {
}

VOID WINAPI s7_GetCurrentThreadStackLimits(PULONG_PTR low, PULONG_PTR high) {
    NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
    *low = *(ULONG_PTR *)((BYTE *)tib + 0x1478);
    *high = (ULONG_PTR)tib->StackBase;
}

BOOL WINAPI s7_PrefetchVirtualMemory(HANDLE process, ULONG_PTR count, PVOID ranges, ULONG flags) {
    (void)process;
    (void)count;
    (void)ranges;
    (void)flags;
    return TRUE;
}

static BOOL search_flags_missing(void) {
    static volatile LONG state;

    if (!state) state = GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "AddDllDirectory") ? 1 : 2;
    return state == 2;
}

static BOOL from_webview2_loader(void *at) {
    HMODULE caller = NULL, loader = GetModuleHandleW(L"WebView2Loader.dll");

    return loader &&
           GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              (LPCWSTR)at, &caller) &&
           caller == loader;
}

#ifdef S7_VISTA
static BOOL full_path(LPCWSTR name) {
    return (name[0] && name[1] == L':' && (name[2] == L'\\' || name[2] == L'/')) || (name[0] == L'\\' && name[1] == L'\\');
}

static WCHAR fold(WCHAR c) {
    return c >= L'A' && c <= L'Z' ? (WCHAR)(c + 32) : c;
}

static BOOL same_name(LPCWSTR a, LPCWSTR b) {
    for (; *a && *b; a++, b++)
        if (fold(*a) != fold(*b)) return FALSE;
    return *a == *b;
}

static UINT name_at(LPCWSTR path) {
    UINT i, cut = 0;

    for (i = 0; path[i] && i < MAX_PATH; i++)
        if (path[i] == L'\\' || path[i] == L'/') cut = i + 1;
    return cut;
}

static BOOL webview_core(LPCWSTR path) {
    return same_name(path + name_at(path), L"EmbeddedBrowserWebView.dll");
}

static HMODULE load_beside(LPCWSTR name) {
    WCHAR path[MAX_PATH];
    WIN32_FIND_DATAW found;
    HANDLE find;
    UINT cut = name_at(name), length;

    if (cut && cut + 6 <= MAX_PATH && webview_core(name)) {
        DWORD error = GetLastError();

        memcpy(path, name, cut * sizeof(WCHAR));
        memcpy(path + cut, L"*.dll", 6 * sizeof(WCHAR));
        find = FindFirstFileW(path, &found);
        if (find != INVALID_HANDLE_VALUE) {
            do {
                for (length = 0; found.cFileName[length]; length++) {
                }
                if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || cut + length + 1 > MAX_PATH ||
                    same_name(found.cFileName, name + cut))
                    continue;
                memcpy(path + cut, found.cFileName, (length + 1) * sizeof(WCHAR));
                LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
            } while (FindNextFileW(find, &found));
            FindClose(find);
        }
        SetLastError(error);
    }
    return LoadLibraryExW(name, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
}
#endif

HMODULE WINAPI s7_LoadLibraryExW(LPCWSTR name, HANDLE file, DWORD flags) {
    WCHAR path[MAX_PATH];
    UINT length, i;

#ifdef S7_VISTA
    if (!file && name && full_path(name) && !(flags & ~(LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS)) &&
        (webview_core(name) || search_flags_missing()) && from_webview2_loader(__builtin_return_address(0)))
        return load_beside(name);
#endif
    if (flags != LOAD_LIBRARY_SEARCH_SYSTEM32 || file || !name || !name[0] || !search_flags_missing() ||
        !from_webview2_loader(__builtin_return_address(0)))
        return LoadLibraryExW(name, file, flags);
    for (i = 0; name[i]; i++)
        if (name[i] == L'\\' || name[i] == L'/' || name[i] == L':') return LoadLibraryExW(name, file, flags);
    length = GetSystemDirectoryW(path, MAX_PATH);
    if (!length || length + 1 + i >= MAX_PATH) return LoadLibraryExW(name, file, flags);
    path[length] = L'\\';
    memcpy(path + length + 1, name, (i + 1) * sizeof(WCHAR));
    return LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
}

#ifdef S7_VISTA
HMODULE WINAPI s7_LoadLibraryW(LPCWSTR name) {
    if (name && full_path(name) && (webview_core(name) || search_flags_missing()) &&
        from_webview2_loader(__builtin_return_address(0)))
        return load_beside(name);
    return LoadLibraryW(name);
}
#endif

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        s7_time_init();
        s7_sync_init();
    }
    return TRUE;
}
