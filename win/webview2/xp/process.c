#include "b7xp.h"

#include "../../boot/xp.h"

#define FIRST_HANDLE 4
#define HANDLE_STEP 4
#define LAST_HANDLE 0x100000
#define NEW_PROCESS_RIGHTS 0xF000
#define NEW_THREAD_RIGHTS 0xFC00

typedef struct {
    DWORD_PTR kind;
    SIZE_T size;
    void *value;
} Attribute;

typedef struct {
    DWORD room, count;
    Attribute at[1];
} Attributes;

typedef struct {
    HANDLE *handles;
    DWORD count, room;
} HandleList;

static SRWLOCK g_starting;

BOOL WINAPI b7_InitializeProcThreadAttributeList(LPPROC_THREAD_ATTRIBUTE_LIST list, DWORD count, DWORD flags, PSIZE_T size) {
    const SIZE_T need = offsetof(Attributes, at) + (count ? count : 1) * sizeof(Attribute);
    const BOOL fits = list && *size >= need;
    (void)flags;
    *size = need;
    if (!fits) return refuse(ERROR_INSUFFICIENT_BUFFER);
    ((Attributes *)list)->room = count;
    ((Attributes *)list)->count = 0;
    return TRUE;
}

BOOL WINAPI b7_UpdateProcThreadAttribute(LPPROC_THREAD_ATTRIBUTE_LIST list, DWORD flags, DWORD_PTR kind, PVOID value, SIZE_T size,
                                         PVOID previous, PSIZE_T returned) {
    Attributes *attributes = (Attributes *)list;
    (void)flags;
    (void)previous;
    (void)returned;
    if (kind != PROC_THREAD_ATTRIBUTE_HANDLE_LIST) return refuse(ERROR_NOT_SUPPORTED);
    if (attributes->count >= attributes->room || size % sizeof(HANDLE)) return refuse(ERROR_BAD_LENGTH);
    attributes->at[attributes->count].kind = kind;
    attributes->at[attributes->count].value = value;
    attributes->at[attributes->count].size = size;
    attributes->count++;
    return TRUE;
}

void WINAPI b7_DeleteProcThreadAttributeList(LPPROC_THREAD_ATTRIBUTE_LIST list) { ((Attributes *)list)->count = 0; }

static BOOL allowed(const Attributes *attributes, HANDLE handle) {
    DWORD i;
    SIZE_T n;
    for (i = 0; i < attributes->count; i++)
        for (n = 0; n < attributes->at[i].size / sizeof(HANDLE); n++)
            if (((const HANDLE *)attributes->at[i].value)[n] == handle) return TRUE;
    return FALSE;
}

static BOOL remember(HandleList *list, HANDLE handle) {
    if (list->count == list->room) {
        const DWORD room = list->room ? list->room * 2 : 64;
        const HANDLE heap = GetProcessHeap();
        HANDLE *more = list->handles ? HeapReAlloc(heap, 0, list->handles, room * sizeof(HANDLE))
                                     : HeapAlloc(heap, 0, room * sizeof(HANDLE));
        if (!more) return FALSE;
        list->handles = more;
        list->room = room;
    }
    list->handles[list->count++] = handle;
    return TRUE;
}

static BOOL keep_others_private(const Attributes *attributes, HandleList *hidden) {
    DWORD left = 0;
    ULONG_PTR value;
    if (!GetProcessHandleCount(GetCurrentProcess(), &left)) return FALSE;
    for (value = FIRST_HANDLE; left && value < LAST_HANDLE; value += HANDLE_STEP) {
        const HANDLE handle = (HANDLE)value;
        DWORD flags;
        if (!GetHandleInformation(handle, &flags)) continue;
        left--;
        if (!(flags & HANDLE_FLAG_INHERIT) || allowed(attributes, handle)) continue;
        if (!remember(hidden, handle)) return refuse(ERROR_NOT_ENOUGH_MEMORY);
        SetHandleInformation(handle, HANDLE_FLAG_INHERIT, 0);
    }
    return TRUE;
}

static void share_again(const HandleList *hidden) {
    DWORD i;
    for (i = 0; i < hidden->count; i++) SetHandleInformation(hidden->handles[i], HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    if (hidden->handles) HeapFree(GetProcessHeap(), 0, hidden->handles);
}

static BOOL start(HANDLE token, LPCWSTR program, LPWSTR command, LPSECURITY_ATTRIBUTES process, LPSECURITY_ATTRIBUTES thread,
                  BOOL inherit, DWORD flags, LPVOID environment, LPCWSTR folder, LPSTARTUPINFOW startup,
                  LPPROCESS_INFORMATION information) {
    const Attributes *attributes =
        flags & EXTENDED_STARTUPINFO_PRESENT ? (const Attributes *)((STARTUPINFOEXW *)startup)->lpAttributeList : NULL;
    STARTUPINFOW plain = *startup;
    HandleList hidden = {0};
    BOOL done = TRUE;
    DWORD error;
    plain.cb = sizeof plain;
    flags &= ~(EXTENDED_STARTUPINFO_PRESENT | INHERIT_PARENT_AFFINITY);
    xp_AcquireSRWLockExclusive(&g_starting);
    if (inherit && attributes && attributes->count) done = keep_others_private(attributes, &hidden);
    if (done)
        done = token ? SYSTEM("advapi32.dll", CreateProcessAsUserW)(token, program, command, process, thread, inherit, flags,
                                                                    environment, folder, &plain, information)
                     : CreateProcessW(program, command, process, thread, inherit, flags, environment, folder, &plain, information);
    error = GetLastError();
    share_again(&hidden);
    xp_ReleaseSRWLockExclusive(&g_starting);
    return done || refuse(error);
}

BOOL WINAPI b7_CreateProcessW(LPCWSTR program, LPWSTR command, LPSECURITY_ATTRIBUTES process, LPSECURITY_ATTRIBUTES thread,
                              BOOL inherit, DWORD flags, LPVOID environment, LPCWSTR folder, LPSTARTUPINFOW startup,
                              LPPROCESS_INFORMATION information) {
    return start(NULL, program, command, process, thread, inherit, flags, environment, folder, startup, information);
}

BOOL WINAPI b7_CreateProcessAsUserW(HANDLE token, LPCWSTR program, LPWSTR command, LPSECURITY_ATTRIBUTES process,
                                    LPSECURITY_ATTRIBUTES thread, BOOL inherit, DWORD flags, LPVOID environment, LPCWSTR folder,
                                    LPSTARTUPINFOW startup, LPPROCESS_INFORMATION information) {
    return start(token, program, command, process, thread, inherit, flags, environment, folder, startup, information);
}

HANDLE WINAPI b7_CreateRemoteThreadEx(HANDLE process, LPSECURITY_ATTRIBUTES security, SIZE_T stack, LPTHREAD_START_ROUTINE function,
                                      LPVOID parameter, DWORD flags, LPPROC_THREAD_ATTRIBUTE_LIST list, LPDWORD id) {
    (void)list;
    return CreateRemoteThread(process, security, stack, function, parameter, flags, id);
}

static DWORD process_rights(DWORD access) {
    if (access & PROCESS_QUERY_LIMITED_INFORMATION) access |= PROCESS_QUERY_INFORMATION;
    return access & ~NEW_PROCESS_RIGHTS;
}

static DWORD thread_rights(DWORD access) {
    if (access & THREAD_QUERY_LIMITED_INFORMATION) access |= THREAD_QUERY_INFORMATION;
    if (access & THREAD_SET_LIMITED_INFORMATION) access |= THREAD_SET_INFORMATION;
    return access & ~NEW_THREAD_RIGHTS;
}

HANDLE WINAPI b7_OpenProcess(DWORD access, BOOL inherit, DWORD id) { return OpenProcess(process_rights(access), inherit, id); }

HANDLE WINAPI b7_OpenThread(DWORD access, BOOL inherit, DWORD id) { return OpenThread(thread_rights(access), inherit, id); }

BOOL WINAPI b7_DuplicateHandle(HANDLE from, HANDLE handle, HANDLE to, LPHANDLE out, DWORD access, BOOL inherit, DWORD options) {
    BOOL done = DuplicateHandle(from, handle, to, out, access, inherit, options);
    if (done || options & DUPLICATE_SAME_ACCESS || GetLastError() != ERROR_ACCESS_DENIED) return done;
    if (process_rights(access) != access) done = DuplicateHandle(from, handle, to, out, process_rights(access), inherit, options);
    if (!done && thread_rights(access) != access)
        done = DuplicateHandle(from, handle, to, out, thread_rights(access), inherit, options);
    return done;
}

BOOL WINAPI b7_SetThreadPriority(HANDLE thread, int priority) {
    if (priority == THREAD_MODE_BACKGROUND_BEGIN) priority = THREAD_PRIORITY_LOWEST;
    if (priority == THREAD_MODE_BACKGROUND_END) priority = THREAD_PRIORITY_NORMAL;
    return SetThreadPriority(thread, priority);
}

BOOL WINAPI b7_SetPriorityClass(HANDLE process, DWORD priority) {
    if (priority == PROCESS_MODE_BACKGROUND_BEGIN) priority = IDLE_PRIORITY_CLASS;
    if (priority == PROCESS_MODE_BACKGROUND_END) priority = NORMAL_PRIORITY_CLASS;
    return SetPriorityClass(process, priority);
}

void WINAPI b7_RaiseFailFastException(PEXCEPTION_RECORD record, PCONTEXT context, DWORD flags) {
    (void)context;
    (void)flags;
    TerminateProcess(GetCurrentProcess(), record ? record->ExceptionCode : 0xC0000602);
}
