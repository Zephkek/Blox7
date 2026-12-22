#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#include "xp.h"

#include <intrin.h>
#include <string.h>
#include <tlhelp32.h>
#include <winternl.h>

#define ROOM 256
#define NEAR_THE_START 16
#define THREAD_STORAGE_AT 0x58

typedef LONG (NTAPI *query_thread_fn)(HANDLE, int, void *, ULONG, ULONG *);
typedef BOOL (WINAPI *dll_main_fn)(HMODULE, DWORD, void *);
typedef struct { LONG status; char *teb; HANDLE process, thread; ULONG_PTR affinity; LONG priority, base_priority; } thread_basics;

extern ULONG _tls_index;
extern const IMAGE_TLS_DIRECTORY64 _tls_used;

static __thread __attribute__((aligned(16), section(".tls$"))) volatile char t_room[ROOM] = {0};
static HMODULE g_room_taken_by;

static BOOL WINAPI initialize_section(LPCRITICAL_SECTION section, DWORD spins, DWORD flags) {
    (void)flags;
    return InitializeCriticalSectionAndSpinCount(section, spins);
}

static void *stand_in(const char *name) { return strcmp(name, "InitializeCriticalSectionEx") ? NULL : (void *)initialize_section; }

static const IMAGE_DATA_DIRECTORY *directory(const BYTE *base, int which) {
    const IMAGE_NT_HEADERS64 *nt = (const IMAGE_NT_HEADERS64 *)(base + ((const IMAGE_DOS_HEADER *)base)->e_lfanew);
    return &nt->OptionalHeader.DataDirectory[which];
}

static const IMAGE_TLS_DIRECTORY64 *thread_storage(const BYTE *base) {
    const IMAGE_DATA_DIRECTORY *where = directory(base, IMAGE_DIRECTORY_ENTRY_TLS);
    return where->VirtualAddress ? (const IMAGE_TLS_DIRECTORY64 *)(base + where->VirtualAddress) : NULL;
}

static BOOL refuse(DWORD error) {
    SetLastError(error);
    return FALSE;
}

static BOOL each_import(BYTE *base, BOOL fill, BOOL *stands_in) {
    const IMAGE_DATA_DIRECTORY *where = directory(base, IMAGE_DIRECTORY_ENTRY_IMPORT);
    const IMAGE_IMPORT_DESCRIPTOR *one = (const IMAGE_IMPORT_DESCRIPTOR *)(base + where->VirtualAddress);
    for (; where->VirtualAddress && one->Name; one++) {
        const HMODULE dll = LoadLibraryA((const char *)base + one->Name);
        const IMAGE_THUNK_DATA64 *name = (const IMAGE_THUNK_DATA64 *)(base + (one->OriginalFirstThunk ? one->OriginalFirstThunk : one->FirstThunk));
        IMAGE_THUNK_DATA64 *slot = (IMAGE_THUNK_DATA64 *)(base + one->FirstThunk);
        if (!dll) return FALSE;
        for (; name->u1.AddressOfData; name++, slot++) {
            const BOOL numbered = IMAGE_SNAP_BY_ORDINAL64(name->u1.Ordinal) != 0;
            const char *text = numbered ? (const char *)IMAGE_ORDINAL64(name->u1.Ordinal) : (const char *)((const IMAGE_IMPORT_BY_NAME *)(base + name->u1.AddressOfData))->Name;
            void *found = (void *)GetProcAddress(dll, text);
            DWORD old;
            if (!found && !numbered && (found = stand_in(text)) != NULL) *stands_in = TRUE;
            if (!found) return refuse(ERROR_PROC_NOT_FOUND);
            if (!fill) continue;
            if (!VirtualProtect(slot, sizeof *slot, PAGE_READWRITE, &old)) return FALSE;
            slot->u1.Function = (ULONGLONG)(ULONG_PTR)found;
            VirtualProtect(slot, sizeof *slot, old, &old);
        }
    }
    return TRUE;
}

static void fill_threads(const void *first, size_t size) {
    query_thread_fn query = (query_thread_fn)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread");
    HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 entry;
    BOOL more;
    if (all == INVALID_HANDLE_VALUE) return;
    entry.dwSize = sizeof entry;
    for (more = Thread32First(all, &entry); more; more = Thread32Next(all, &entry)) {
        thread_basics basics = {0};
        HANDLE thread;
        char **blocks;
        if (entry.th32OwnerProcessID != GetCurrentProcessId() || !(thread = OpenThread(THREAD_QUERY_INFORMATION, FALSE, entry.th32ThreadID))) continue;
        if (query(thread, 0, &basics, sizeof basics, NULL) >= 0 && basics.teb && (blocks = *(char **volatile *)(basics.teb + THREAD_STORAGE_AT)) != NULL)
            memcpy(blocks[_tls_index], first, size);
        CloseHandle(thread);
    }
    CloseHandle(all);
}

static BOOL give_thread_storage(HMODULE lib) {
    const IMAGE_TLS_DIRECTORY64 *wants = thread_storage((const BYTE *)lib);
    const char *mine = ((char **)__readgsqword(THREAD_STORAGE_AT))[_tls_index];
    const size_t skipped = (size_t)((const char *)t_room - mine);
    char first[ROOM] = {0};
    size_t size, given;
    DWORD old;
    if (!wants) return TRUE;
    given = (size_t)(wants->EndAddressOfRawData - wants->StartAddressOfRawData);
    size = given + wants->SizeOfZeroFill;
    if ((g_room_taken_by && g_room_taken_by != lib) || skipped > NEAR_THE_START || size > ROOM || (wants->AddressOfCallBacks && *(const ULONGLONG *)wants->AddressOfCallBacks))
        return refuse(ERROR_NOT_SUPPORTED);
    g_room_taken_by = lib;
    memcpy(first, (const void *)wants->StartAddressOfRawData, given);
    if (!VirtualProtect((void *)_tls_used.StartAddressOfRawData, size, PAGE_READWRITE, &old)) return FALSE;
    memcpy((void *)_tls_used.StartAddressOfRawData, first, size);
    fill_threads(first, size);
    *(ULONG *)wants->AddressOfIndex = _tls_index;
    return TRUE;
}

static BOOL attach(HMODULE lib) {
    const IMAGE_NT_HEADERS64 *nt = (const IMAGE_NT_HEADERS64 *)((const BYTE *)lib + ((const IMAGE_DOS_HEADER *)lib)->e_lfanew);
    const DWORD entry = nt->OptionalHeader.AddressOfEntryPoint;
    return !entry || ((dll_main_fn)(void *)((BYTE *)lib + entry))(lib, DLL_PROCESS_ATTACH, NULL) || refuse(ERROR_DLL_INIT_FAILED);
}

BOOL xp_loads(void) { return !GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "InitializeCriticalSectionEx"); }

HMODULE WINAPI xp_load(const WCHAR *path) {
    static SRWLOCK lock = SRWLOCK_INIT;
    const BOOL ours = wcschr(path, L'\\') || wcschr(path, L'/');
    HMODULE lib = NULL;
    BOOL stands_in = FALSE;
    if (!ours || !xp_loads()) return LoadLibraryExW(path, NULL, ours ? LOAD_WITH_ALTERED_SEARCH_PATH : 0);
    AcquireSRWLockExclusive(&lock);
    if (!GetModuleHandleW(path) && (lib = LoadLibraryExW(path, NULL, DONT_RESOLVE_DLL_REFERENCES)) != NULL) {
        BOOL ready = each_import((BYTE *)lib, FALSE, &stands_in);
        if (ready && !stands_in && !thread_storage((const BYTE *)lib)) {
            FreeLibrary(lib);
            lib = NULL;
        } else if (!ready || !give_thread_storage(lib) || !each_import((BYTE *)lib, TRUE, &stands_in) || !attach(lib)) {
            const DWORD error = GetLastError();
            if (g_room_taken_by == lib) g_room_taken_by = NULL;
            FreeLibrary(lib);
            ReleaseSRWLockExclusive(&lock);
            SetLastError(error);
            return NULL;
        }
    }
    if (!lib) lib = LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    ReleaseSRWLockExclusive(&lock);
    return lib;
}
