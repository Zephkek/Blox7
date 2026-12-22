#include "b7xp.h"

#include <string.h>
#include <wchar.h>

#define SEARCH_FLAGS                                                                                                 \
    (LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_USER_DIRS |         \
     LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS)
#define DATA_FLAGS (LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE | LOAD_LIBRARY_AS_IMAGE_RESOURCE)

BOOL refuse(DWORD error) {
    SetLastError(error);
    return FALSE;
}

BOOL refuse_status(LONG status) {
    typedef ULONG (NTAPI *ToError)(LONG);
    return refuse(NATIVE(ToError, "RtlNtStatusToDosError")(status));
}

FARPROC system_proc(const WCHAR *dll, const char *name) {
    HMODULE module = GetModuleHandleW(dll);
    if (!module) module = LoadLibraryW(dll);
    return module ? GetProcAddress(module, name) : NULL;
}

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID reserved) {
    (void)self;
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) storage_start();
    if (reason == DLL_THREAD_ATTACH) storage_enter_thread();
    if (reason == DLL_THREAD_DETACH) storage_leave_thread();
    return TRUE;
}

void WINAPI b7_GetSystemTimeAsFileTime(LPFILETIME time) {
    storage_for_new_modules(__builtin_return_address(0));
    GetSystemTimeAsFileTime(time);
}

static HMODULE load_from(const WCHAR *folder, size_t length, const WCHAR *name, HANDLE file, DWORD flags) {
    WCHAR path[MAX_PATH];
    if (length + 1 + wcslen(name) >= MAX_PATH) {
        SetLastError(ERROR_FILENAME_EXCED_RANGE);
        return NULL;
    }
    wmemcpy(path, folder, length);
    path[length] = L'\\';
    wcscpy(path + length + 1, name);
    return LoadLibraryExW(path, file, flags);
}

static HMODULE load_ourselves(void) {
    HMODULE module = NULL;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCWSTR)SELF, &module);
    return module;
}

static HMODULE load_directwrite(void) {
    WCHAR path[MAX_PATH];
    const DWORD length = GetModuleFileNameW(SELF, path, MAX_PATH);
    const WCHAR *slash = length && length < MAX_PATH ? wcsrchr(path, L'\\') : NULL;
    if (!slash) return NULL;
    return load_from(path, (size_t)(slash - path), L"dwritemin.dll", NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
}

static void load_what_a_sandbox_needs(void) {
    static const WCHAR *const names[] = {L"ws2_32.dll", L"shlwapi.dll", L"imm32.dll",
                                         L"psapi.dll",  L"setupapi.dll", L"usp10.dll"};
    size_t i;
    if (!wcsstr(GetCommandLineW(), L" --type=")) return;
    for (i = 0; i < sizeof names / sizeof *names; i++) LoadLibraryW(names[i]);
}

static HMODULE load(const WCHAR *path, HANDLE file, DWORD flags) {
    const DWORD search = flags & SEARCH_FLAGS;
    const WCHAR *slash = wcsrchr(path, L'\\'), *name = slash ? slash + 1 : path;
    HMODULE module;
    if (!_wcsnicmp(name, L"api-ms-win-", 11) || !_wcsnicmp(name, L"ext-ms-win-", 11)) {
        SetLastError(ERROR_MOD_NOT_FOUND);
        return NULL;
    }
    if (!_wcsicmp(name, L"dwrite.dll")) return load_directwrite();
    if (!_wcsicmp(name, L"b7xp.dll") || !_wcsicmp(name, L"dxgi.dll")) return load_ourselves();
    flags &= ~SEARCH_FLAGS;
    if (flags & (LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE | LOAD_LIBRARY_AS_IMAGE_RESOURCE))
        flags = (flags & ~DATA_FLAGS) | LOAD_LIBRARY_AS_DATAFILE;
    if (search == LOAD_LIBRARY_SEARCH_SYSTEM32 && !slash) {
        WCHAR folder[MAX_PATH];
        const UINT length = GetSystemDirectoryW(folder, MAX_PATH);
        return load_from(folder, length, name, file, flags);
    }
    if (search && path[0] && path[1] == L':' && !(flags & LOAD_LIBRARY_AS_DATAFILE)) flags |= LOAD_WITH_ALTERED_SEARCH_PATH;
    module = LoadLibraryExW(path, file, flags);
    if (module && !_wcsicmp(name, L"msedge.dll")) load_what_a_sandbox_needs();
    return module;
}

HMODULE WINAPI b7_LoadLibraryExW(LPCWSTR path, HANDLE file, DWORD flags) { return load(path, file, flags); }

HMODULE WINAPI b7_LoadLibraryW(LPCWSTR path) { return load(path, NULL, 0); }

HMODULE WINAPI b7_LoadLibraryExA(LPCSTR path, HANDLE file, DWORD flags) {
    WCHAR wide[MAX_PATH];
    return MultiByteToWideChar(CP_ACP, 0, path, -1, wide, MAX_PATH) ? load(wide, file, flags) : NULL;
}

HMODULE WINAPI b7_LoadLibraryA(LPCSTR path) { return b7_LoadLibraryExA(path, NULL, 0); }

static void WINAPI no_unloaded_modules(ULONG **size, ULONG **count, void **trace) {
    static ULONG none[2];
    static void *nowhere;
    *size = &none[0];
    *count = &none[1];
    *trace = &nowhere;
}

FARPROC WINAPI b7_GetProcAddress(HMODULE module, LPCSTR name) {
    const FARPROC found = GetProcAddress(module, name);
    if (found || IS_INTRESOURCE(name)) return found;
    if (module == GetModuleHandleW(L"kernel32.dll")) return GetProcAddress(SELF, name);
    if (!strcmp(name, "RtlGetUnloadEventTraceEx")) return (FARPROC)(void *)no_unloaded_modules;
    if (!strcmp(name, "DWriteCreateFactory")) return GetProcAddress(module, "DWriteCoreCreateFactory");
    return NULL;
}
