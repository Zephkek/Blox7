#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#include "xp.h"

#include <stdlib.h>
#include <string.h>
#include <tlhelp32.h>

#define STATUS_NO_MORE_ENTRIES_ ((LONG)0x8000001A)
#define STATUS_NOT_SUPPORTED_ ((LONG)0xC00000BB)
#define OBJECT_NAME 1
#define OBJECT_NAME_ROOM (sizeof(struct object_name) + 65536)
#define MOST_THREADS 2048
#define THREAD_RIGHTS (STANDARD_RIGHTS_REQUIRED | SYNCHRONIZE | 0x3FF)

typedef LONG (NTAPI *query_object_fn)(HANDLE, int, void *, ULONG, ULONG *);
struct object_name { USHORT length, room; WCHAR *text; };

static BOOL WINAPI no_file_information(HANDLE file, int kind, void *information, DWORD size) {
    (void)file; (void)kind; (void)information; (void)size;
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
}

static BOOLEAN WINAPI no_symbolic_link(const WCHAR *link, const WCHAR *target, DWORD flags) {
    (void)link; (void)target; (void)flags;
    SetLastError(ERROR_INVALID_FUNCTION);
    return FALSE;
}

static DWORD WINAPI final_path(HANDLE file, WCHAR *path, DWORD room, DWORD flags) {
    query_object_fn query = (query_object_fn)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryObject");
    struct object_name *name;
    DWORD length = 0;
    if (flags != VOLUME_NAME_NT) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return 0;
    }
    name = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, OBJECT_NAME_ROOM);
    if (!name) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    if (query(file, OBJECT_NAME, name, OBJECT_NAME_ROOM, NULL) >= 0 && name->length) {
        length = name->length / sizeof(WCHAR);
        if (length < room) {
            memcpy(path, name->text, length * sizeof(WCHAR));
            path[length] = 0;
        } else {
            length++;
        }
    } else {
        SetLastError(ERROR_INVALID_HANDLE);
    }
    HeapFree(GetProcessHeap(), 0, name);
    return length;
}

static SRWLOCK g_threads_lock;
static DWORD g_threads[MOST_THREADS];
static int g_thread_count;

static int thread_order(const void *a, const void *b) {
    const DWORD x = *(const DWORD *)a, y = *(const DWORD *)b;
    return (x > y) - (x < y);
}

static void list_threads(void) {
    THREADENTRY32 entry;
    HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    BOOL more;
    g_thread_count = 0;
    if (all == INVALID_HANDLE_VALUE) return;
    entry.dwSize = sizeof entry;
    for (more = Thread32First(all, &entry); more && g_thread_count < MOST_THREADS; more = Thread32Next(all, &entry))
        if (entry.th32OwnerProcessID == GetCurrentProcessId()) g_threads[g_thread_count++] = entry.th32ThreadID;
    CloseHandle(all);
    qsort(g_threads, (size_t)g_thread_count, sizeof g_threads[0], thread_order);
}

static LONG NTAPI next_thread(HANDLE process, HANDLE thread, ACCESS_MASK access, ULONG attributes, ULONG flags, HANDLE *next) {
    const DWORD last = thread ? GetThreadId(thread) : 0;
    HANDLE found = NULL;
    int i;
    (void)attributes; (void)flags;
    if (process != GetCurrentProcess()) return STATUS_NOT_SUPPORTED_;
    xp_AcquireSRWLockExclusive(&g_threads_lock);
    if (!thread) list_threads();
    for (i = 0; i < g_thread_count && !found; i++)
        if (g_threads[i] > last) found = OpenThread(access & THREAD_RIGHTS, FALSE, g_threads[i]);
    xp_ReleaseSRWLockExclusive(&g_threads_lock);
    *next = found;
    return found ? 0 : STATUS_NO_MORE_ENTRIES_;
}

static BOOL WINAPI no_cycles(HANDLE of, ULONG64 *cycles) {
    (void)of;
    *cycles = 0;
    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE;
}

static LONG NTAPI no_dll_notification(ULONG flags, void *callback, void *context, void **cookie) {
    (void)flags; (void)callback; (void)context;
    *cookie = NULL;
    return STATUS_NOT_SUPPORTED_;
}

void *xp_instead(const char *name) {
    if ((ULONG_PTR)name <= 0xffff || strcmp(name, "GetLogicalProcessorInformation") || !xp_loads()) return NULL;
    return (void *)xp_GetLogicalProcessorInformation;
}

void *xp_call(const char *name) {
    static const struct { const char *name; void *call; } calls[] = {
        {"GetTickCount64", (void *)xp_GetTickCount64},
        {"SetFileInformationByHandle", (void *)no_file_information},
        {"CreateSymbolicLinkW", (void *)no_symbolic_link},
        {"GetFinalPathNameByHandleW", (void *)final_path},
        {"QueryThreadCycleTime", (void *)no_cycles},
        {"QueryProcessCycleTime", (void *)no_cycles},
        {"NtGetNextThread", (void *)next_thread},
        {"LdrRegisterDllNotification", (void *)no_dll_notification},
        {"AcquireSRWLockExclusive", (void *)xp_AcquireSRWLockExclusive},
        {"ReleaseSRWLockExclusive", (void *)xp_ReleaseSRWLockExclusive},
        {"AcquireSRWLockShared", (void *)xp_AcquireSRWLockShared},
        {"ReleaseSRWLockShared", (void *)xp_ReleaseSRWLockShared},
        {"TryAcquireSRWLockExclusive", (void *)xp_TryAcquireSRWLockExclusive},
        {"SleepConditionVariableSRW", (void *)xp_SleepConditionVariableSRW},
        {"WakeConditionVariable", (void *)xp_WakeConditionVariable},
        {"WakeAllConditionVariable", (void *)xp_WakeAllConditionVariable},
        {"xp_watch_crashes", (void *)xp_watch_crashes},
    };
    size_t i;
    for (i = 0; i < sizeof calls / sizeof calls[0]; i++)
        if (!strcmp(name, calls[i].name)) return calls[i].call;
    return NULL;
}
