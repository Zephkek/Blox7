#define _WIN32_WINNT 0x0601
#include <windows.h>
#include <cfgmgr32.h>
#include <setupapi.h>
#include <intrin.h>
#include <stddef.h>

typedef struct {
    LONG ExitStatus;
    PVOID TebBaseAddress;
    PVOID UniqueProcess;
    PVOID UniqueThread;
    KAFFINITY AffinityMask;
    LONG Priority;
    LONG BasePriority;
} B7_THREAD_BASIC_INFORMATION;

enum {
    TRY_SRW_EXCLUSIVE, TRY_SRW_SHARED, MAX_PROCESSORS, MAX_GROUPS, GROUP_AFFINITY_OF, NT_QUERY_THREAD, PROCESSOR_INFO,
    POWER_CREATE, POWER_SET, POWER_CLEAR, UNBIASED_TIME, FAIL_FAST, RESOLVE_LOCALE, WER_MODULE, REMOTE_THREAD,
    MESSAGE_FILTER, CLOSE_TOUCH, REGISTER_TOUCH, DISPLAY_SIZES, DISPLAY_QUERY, DISPLAY_INFO, GET_AFFINITY, SET_AFFINITY,
    WINDOW_STORE, DEVNODE_CFGMGR, DEVICE_ID, DEVINFO_CREATE, DEVINFO_OPEN, DEVINFO_PROPERTY, DEVINFO_DESTROY,
    POWER_REGISTER, POWER_UNREGISTER, SSPI_ENCODE, SSPI_FREE, SSPI_LOCAL_FREE, SSPI_PROMPT, MF_DEVICE_SOURCE,
    MF_ENUM_DEVICES, MFT_ENUM_EX, MF_SOURCE_READER, SLOTS
};

static void *volatile g_slots[SLOTS];
static volatile LONG g_power[4];
static HANDLE g_power_wake;
static INIT_ONCE g_power_once = INIT_ONCE_STATIC_INIT;

void *memset(void *to, int value, size_t count) {
    __stosb((unsigned char *)to, (unsigned char)value, count);
    return to;
}

void *memcpy(void *to, const void *from, size_t count) {
    __movsb((unsigned char *)to, (const unsigned char *)from, count);
    return to;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(instance);
    return TRUE;
}

static FARPROC system_proc(const wchar_t *dll, const char *name) {
    HMODULE module = GetModuleHandleW(dll);
    if (module == NULL) {
        wchar_t path[MAX_PATH];
        UINT n = GetSystemDirectoryW(path, MAX_PATH);
        UINT i = 0;
        if (n == 0 || n >= MAX_PATH - 32) return NULL;
        path[n++] = L'\\';
        while (dll[i] && n < MAX_PATH - 1) path[n++] = dll[i++];
        path[n] = 0;
        module = LoadLibraryW(path);
    }
    return module ? GetProcAddress(module, name) : NULL;
}

static void *lookup(int slot, const wchar_t *dll, const char *name) {
    void *p = g_slots[slot];
    if (p == NULL) {
        p = (void *)system_proc(dll, name);
        if (p == NULL) p = (void *)1;
        InterlockedExchangePointer(&g_slots[slot], p);
    }
    return p == (void *)1 ? NULL : p;
}

static int vista(void) {
    const volatile ULONG *nt = (const volatile ULONG *)0x7FFE026C;
    return nt[0] == 6 && nt[1] == 0;
}

static void *real(int slot, const wchar_t *dll, const char *name) { return vista() ? NULL : lookup(slot, dll, name); }

static unsigned count_bits(ULONG_PTR value) {
    unsigned n = 0;
    for (; value; value &= value - 1) n++;
    return n;
}

static KAFFINITY system_mask(void) {
    DWORD_PTR process = 0, system = 0;
    if (!GetProcessAffinityMask(GetCurrentProcess(), &process, &system) || system == 0) {
        SYSTEM_INFO info;
        GetSystemInfo(&info);
        return info.dwActiveProcessorMask;
    }
    return system;
}

BOOLEAN WINAPI b7_TryAcquireSRWLockExclusive(PSRWLOCK lock) {
    BOOLEAN(WINAPI * fn)(PSRWLOCK) = real(TRY_SRW_EXCLUSIVE, L"kernel32.dll", "TryAcquireSRWLockExclusive");
    if (fn) return fn(lock);
    return !_interlockedbittestandset64((LONG64 *)&lock->Ptr, 0);
}

BOOLEAN WINAPI b7_TryAcquireSRWLockShared(PSRWLOCK lock) {
    BOOLEAN(WINAPI * fn)(PSRWLOCK) = real(TRY_SRW_SHARED, L"kernel32.dll", "TryAcquireSRWLockShared");
    volatile LONG64 *word = (volatile LONG64 *)&lock->Ptr;
    LONG64 seen;
    if (fn) return fn(lock);
    seen = *word;
    for (;;) {
        LONG64 next, before;
        if (seen == 0) next = 0x11;
        else if ((seen & 0xF) == 1 && (seen >> 4) != 0) next = seen + 0x10;
        else return FALSE;
        before = _InterlockedCompareExchange64(word, next, seen);
        if (before == seen) return TRUE;
        seen = before;
    }
}

DWORD WINAPI b7_GetMaximumProcessorCount(WORD group) {
    DWORD(WINAPI * fn)(WORD) = real(MAX_PROCESSORS, L"kernel32.dll", "GetMaximumProcessorCount");
    if (fn) return fn(group);
    return group == 0 || group == ALL_PROCESSOR_GROUPS ? count_bits(system_mask()) : 0;
}

WORD WINAPI b7_GetMaximumProcessorGroupCount(void) {
    WORD(WINAPI * fn)(void) = real(MAX_GROUPS, L"kernel32.dll", "GetMaximumProcessorGroupCount");
    return fn ? fn() : 1;
}

BOOL WINAPI b7_GetThreadGroupAffinity(HANDLE thread, PGROUP_AFFINITY affinity) {
    BOOL(WINAPI * fn)(HANDLE, PGROUP_AFFINITY) = real(GROUP_AFFINITY_OF, L"kernel32.dll", "GetThreadGroupAffinity");
    LONG(NTAPI * query)(HANDLE, int, PVOID, ULONG, PULONG);
    B7_THREAD_BASIC_INFORMATION info;
    if (fn) return fn(thread, affinity);
    query = lookup(NT_QUERY_THREAD, L"ntdll.dll", "NtQueryInformationThread");
    if (affinity == NULL || query == NULL || query(thread, 0, &info, sizeof info, NULL) < 0) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    affinity->Mask = info.AffinityMask;
    affinity->Group = 0;
    affinity->Reserved[0] = affinity->Reserved[1] = affinity->Reserved[2] = 0;
    return TRUE;
}

static DWORD put_record(BYTE *out, DWORD used, DWORD room, LOGICAL_PROCESSOR_RELATIONSHIP kind, DWORD size,
                        const void *body, DWORD body_size) {
    if (out != NULL && used + size <= room) {
        PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX record = (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)(out + used);
        memset(record, 0, size);
        record->Relationship = kind;
        record->Size = size;
        memcpy((BYTE *)record + 8, body, body_size);
    }
    return used + size;
}

BOOL WINAPI b7_GetLogicalProcessorInformationEx(LOGICAL_PROCESSOR_RELATIONSHIP wanted,
                                                PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX buffer, PDWORD length) {
    BOOL(WINAPI * fn)(LOGICAL_PROCESSOR_RELATIONSHIP, PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, PDWORD) =
        real(PROCESSOR_INFO, L"kernel32.dll", "GetLogicalProcessorInformationEx");
    SYSTEM_LOGICAL_PROCESSOR_INFORMATION *items;
    DWORD bytes = 0, count, i, used = 0, room;
    HANDLE heap = GetProcessHeap();
    if (fn) return fn(wanted, buffer, length);
    if (length == NULL) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    room = buffer ? *length : 0;
    GetLogicalProcessorInformation(NULL, &bytes);
    if (bytes == 0) return FALSE;
    items = HeapAlloc(heap, 0, bytes);
    if (items == NULL || !GetLogicalProcessorInformation(items, &bytes)) {
        if (items) HeapFree(heap, 0, items);
        return FALSE;
    }
    count = bytes / sizeof *items;
    for (i = 0; i < count; i++) {
        const SYSTEM_LOGICAL_PROCESSOR_INFORMATION *it = &items[i];
        LOGICAL_PROCESSOR_RELATIONSHIP kind = it->Relationship;
        if (wanted != RelationAll && wanted != kind) continue;
        if (kind == RelationProcessorCore || kind == RelationProcessorPackage) {
            BYTE body[offsetof(PROCESSOR_RELATIONSHIP, GroupMask) + sizeof(GROUP_AFFINITY)] = {0};
            PROCESSOR_RELATIONSHIP *p = (PROCESSOR_RELATIONSHIP *)body;
            p->Flags = kind == RelationProcessorCore && it->ProcessorCore.Flags ? LTP_PC_SMT : 0;
            p->GroupCount = 1;
            p->GroupMask[0].Mask = it->ProcessorMask;
            used = put_record((BYTE *)buffer, used, room, kind, 8 + sizeof body, body, sizeof body);
        } else if (kind == RelationNumaNode) {
            NUMA_NODE_RELATIONSHIP n;
            memset(&n, 0, sizeof n);
            n.NodeNumber = it->NumaNode.NodeNumber;
            n.GroupMask.Mask = it->ProcessorMask;
            used = put_record((BYTE *)buffer, used, room, kind, 8 + sizeof n, &n, sizeof n);
        } else if (kind == RelationCache) {
            CACHE_RELATIONSHIP c;
            memset(&c, 0, sizeof c);
            c.Level = it->Cache.Level;
            c.Associativity = it->Cache.Associativity;
            c.LineSize = it->Cache.LineSize;
            c.CacheSize = it->Cache.Size;
            c.Type = it->Cache.Type;
            c.GroupMask.Mask = it->ProcessorMask;
            used = put_record((BYTE *)buffer, used, room, kind, 8 + sizeof c, &c, sizeof c);
        }
    }
    HeapFree(heap, 0, items);
    if (wanted == RelationGroup || wanted == RelationAll) {
        BYTE body[offsetof(GROUP_RELATIONSHIP, GroupInfo) + sizeof(PROCESSOR_GROUP_INFO)] = {0};
        GROUP_RELATIONSHIP *g = (GROUP_RELATIONSHIP *)body;
        KAFFINITY mask = system_mask();
        g->MaximumGroupCount = 1;
        g->ActiveGroupCount = 1;
        g->GroupInfo[0].MaximumProcessorCount = (BYTE)count_bits(mask);
        g->GroupInfo[0].ActiveProcessorCount = (BYTE)count_bits(mask);
        g->GroupInfo[0].ActiveProcessorMask = mask;
        used = put_record((BYTE *)buffer, used, room, RelationGroup, 8 + sizeof body, body, sizeof body);
    }
    *length = used;
    if (buffer == NULL || used > room) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    return TRUE;
}

static DWORD WINAPI keep_awake(LPVOID unused) {
    (void)unused;
    for (;;) {
        EXECUTION_STATE state = ES_CONTINUOUS;
        if (g_power[PowerRequestDisplayRequired] > 0) state |= ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED;
        if (g_power[PowerRequestSystemRequired] > 0 || g_power[PowerRequestExecutionRequired] > 0)
            state |= ES_SYSTEM_REQUIRED;
        if (g_power[PowerRequestAwayModeRequired] > 0) state |= ES_AWAYMODE_REQUIRED | ES_SYSTEM_REQUIRED;
        SetThreadExecutionState(state);
        WaitForSingleObject(g_power_wake, INFINITE);
    }
}

static BOOL CALLBACK start_keep_awake(PINIT_ONCE once, PVOID parameter, PVOID *context) {
    HANDLE thread = NULL;
    (void)once;
    (void)parameter;
    (void)context;
    g_power_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (g_power_wake) thread = CreateThread(NULL, 0, keep_awake, NULL, 0, NULL);
    if (thread == NULL) return FALSE;
    CloseHandle(thread);
    return TRUE;
}

static BOOL change_power(HANDLE request, POWER_REQUEST_TYPE type, LONG step) {
    if (request == NULL || request == INVALID_HANDLE_VALUE || (unsigned)type > PowerRequestExecutionRequired) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (!InitOnceExecuteOnce(&g_power_once, start_keep_awake, NULL, NULL)) return FALSE;
    if (InterlockedExchangeAdd(&g_power[type], step) + step < 0) InterlockedExchangeAdd(&g_power[type], -step);
    SetEvent(g_power_wake);
    return TRUE;
}

HANDLE WINAPI b7_PowerCreateRequest(PREASON_CONTEXT context) {
    HANDLE(WINAPI * fn)(PREASON_CONTEXT) = real(POWER_CREATE, L"kernel32.dll", "PowerCreateRequest");
    HANDLE request;
    if (fn) return fn(context);
    request = CreateEventW(NULL, TRUE, FALSE, NULL);
    return request ? request : INVALID_HANDLE_VALUE;
}

BOOL WINAPI b7_PowerSetRequest(HANDLE request, POWER_REQUEST_TYPE type) {
    BOOL(WINAPI * fn)(HANDLE, POWER_REQUEST_TYPE) = real(POWER_SET, L"kernel32.dll", "PowerSetRequest");
    if (fn) return fn(request, type);
    return change_power(request, type, 1);
}

BOOL WINAPI b7_PowerClearRequest(HANDLE request, POWER_REQUEST_TYPE type) {
    BOOL(WINAPI * fn)(HANDLE, POWER_REQUEST_TYPE) = real(POWER_CLEAR, L"kernel32.dll", "PowerClearRequest");
    if (fn) return fn(request, type);
    return change_power(request, type, -1);
}

BOOL WINAPI b7_QueryUnbiasedInterruptTime(PULONGLONG time) {
    BOOL(WINAPI * fn)(PULONGLONG) = real(UNBIASED_TIME, L"kernel32.dll", "QueryUnbiasedInterruptTime");
    volatile ULONG *shared = (volatile ULONG *)0x7FFE0008;
    ULONG low, high;
    if (fn) return fn(time);
    if (time == NULL) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    do {
        high = shared[1];
        low = shared[0];
    } while (high != shared[2]);
    *time = ((ULONGLONG)high << 32) | low;
    return TRUE;
}

void WINAPI b7_RaiseFailFastException(PEXCEPTION_RECORD record, PCONTEXT context, DWORD flags) {
    void(WINAPI * fn)(PEXCEPTION_RECORD, PCONTEXT, DWORD) = real(FAIL_FAST, L"kernel32.dll", "RaiseFailFastException");
    if (fn) {
        fn(record, context, flags);
        return;
    }
    TerminateProcess(GetCurrentProcess(), record ? record->ExceptionCode : 0xC0000602);
}

static const struct {
    const wchar_t *neutral, *specific;
} g_neutral[] = {
    {L"bn", L"bn-BD"}, {L"bs", L"bs-Latn-BA"}, {L"es", L"es-ES"}, {L"iu", L"iu-Latn-CA"}, {L"mn-Cyrl", L"mn-MN"},
    {L"no", L"nb-NO"}, {L"pa-Guru", L"pa-IN"}, {L"sma", L"sma-SE"}, {L"smj", L"smj-SE"}, {L"sr", L"sr-Latn-CS"},
    {L"sr-Cyrl", L"sr-Cyrl-CS"}, {L"sr-Latn", L"sr-Latn-CS"}, {L"zh-Hans", L"zh-CN"}, {L"zh-Hant", L"zh-TW"},
};

typedef struct {
    const wchar_t *language;
    int length, count;
    wchar_t only[LOCALE_NAME_MAX_LENGTH], usual[LOCALE_NAME_MAX_LENGTH];
} Candidates;

static wchar_t lower(wchar_t c) { return c >= L'A' && c <= L'Z' ? (wchar_t)(c + 32) : c; }

static int same_name(const wchar_t *a, const wchar_t *b, int count) {
    int i;
    for (i = 0; i < count; i++) {
        if (lower(a[i]) != lower(b[i])) return 0;
        if (!a[i]) return 1;
    }
    return 1;
}

static int name_length(const wchar_t *name) {
    int n = 0;
    while (name[n]) n++;
    return n;
}

static void copy_name(wchar_t *to, const wchar_t *from) {
    int i = 0;
    for (; from[i] && i < LOCALE_NAME_MAX_LENGTH - 1; i++) to[i] = from[i];
    to[i] = 0;
}

static BOOL CALLBACK each_locale(LPWSTR name, DWORD flags, LPARAM context) {
    Candidates *c = (Candidates *)context;
    int i;
    (void)flags;
    if (!same_name(name, c->language, c->length) || name[c->length] != L'-') return TRUE;
    for (i = 0; name[i]; i++)
        if (name[i] == L'_') return TRUE;
    c->count++;
    copy_name(c->only, name);
    if (!c->usual[0] && SUBLANGID(LANGIDFROMLCID(LocaleNameToLCID(name, 0))) == SUBLANG_DEFAULT)
        copy_name(c->usual, name);
    return TRUE;
}

static int put_name(const wchar_t *name, LPWSTR out, int room) {
    int i, size = name_length(name) + 1;
    if (out == NULL || room == 0) return size;
    if (room < size) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    for (i = 0; i < size; i++) out[i] = name[i];
    return size;
}

int WINAPI b7_ResolveLocaleName(LPCWSTR name, LPWSTR out, int room) {
    int(WINAPI * fn)(LPCWSTR, LPWSTR, int) = real(RESOLVE_LOCALE, L"kernel32.dll", "ResolveLocaleName");
    wchar_t work[LOCALE_NAME_MAX_LENGTH];
    if (fn) return fn(name, out, room);
    if (name == NULL) {
        if (!GetUserDefaultLocaleName(work, LOCALE_NAME_MAX_LENGTH)) return 0;
    } else {
        copy_name(work, name);
    }
    for (;;) {
        Candidates c;
        LCID lcid = LocaleNameToLCID(work, 0);
        unsigned i;
        int end;
        if (lcid != 0) {
            wchar_t found[LOCALE_NAME_MAX_LENGTH];
            if (!LCIDToLocaleName(lcid, found, LOCALE_NAME_MAX_LENGTH, 0)) return 0;
            return put_name(found, out, room);
        }
        for (i = 0; i < sizeof g_neutral / sizeof g_neutral[0]; i++)
            if (same_name(work, g_neutral[i].neutral, LOCALE_NAME_MAX_LENGTH))
                return put_name(g_neutral[i].specific, out, room);
        memset(&c, 0, sizeof c);
        c.language = work;
        c.length = name_length(work);
        if (c.length > 0) EnumSystemLocalesEx(each_locale, LOCALE_WINDOWS, (LPARAM)&c, NULL);
        if (c.count == 1) return put_name(c.only, out, room);
        if (c.usual[0]) return put_name(c.usual, out, room);
        for (end = c.length; end > 0 && work[end - 1] != L'-'; end--) {
        }
        if (end == 0 || c.length - end == 4) return put_name(L"", out, room);
        work[end - 1] = 0;
    }
}

HRESULT WINAPI b7_WerRegisterRuntimeExceptionModule(PCWSTR dll, PVOID context) {
    HRESULT(WINAPI * fn)(PCWSTR, PVOID) = real(WER_MODULE, L"kernel32.dll", "WerRegisterRuntimeExceptionModule");
    return fn ? fn(dll, context) : E_NOTIMPL;
}

HANDLE WINAPI b7_CreateRemoteThreadEx(HANDLE process, LPSECURITY_ATTRIBUTES security, SIZE_T stack,
                                      LPTHREAD_START_ROUTINE start, LPVOID parameter, DWORD flags,
                                      LPPROC_THREAD_ATTRIBUTE_LIST attributes, LPDWORD id) {
    HANDLE(WINAPI * fn)(HANDLE, LPSECURITY_ATTRIBUTES, SIZE_T, LPTHREAD_START_ROUTINE, LPVOID, DWORD,
                        LPPROC_THREAD_ATTRIBUTE_LIST, LPDWORD) =
        real(REMOTE_THREAD, L"kernel32.dll", "CreateRemoteThreadEx");
    if (fn) return fn(process, security, stack, start, parameter, flags, attributes, id);
    return CreateRemoteThread(process, security, stack, start, parameter, flags, id);
}

BOOL WINAPI b7_ChangeWindowMessageFilterEx(HWND window, UINT message, DWORD action, PCHANGEFILTERSTRUCT status) {
    BOOL(WINAPI * fn)(HWND, UINT, DWORD, PCHANGEFILTERSTRUCT) =
        real(MESSAGE_FILTER, L"user32.dll", "ChangeWindowMessageFilterEx");
    if (fn) return fn(window, message, action, status);
    if (status) status->ExtStatus = MSGFLTINFO_NONE;
    if (action == MSGFLT_ALLOW) return ChangeWindowMessageFilter(message, MSGFLT_ADD);
    if (action == MSGFLT_RESET || action == MSGFLT_DISALLOW) return TRUE;
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
}

BOOL WINAPI b7_CloseTouchInputHandle(HANDLE input) {
    BOOL(WINAPI * fn)(HANDLE) = real(CLOSE_TOUCH, L"user32.dll", "CloseTouchInputHandle");
    if (fn) return fn(input);
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
}

BOOL WINAPI b7_RegisterTouchWindow(HWND window, ULONG flags) {
    BOOL(WINAPI * fn)(HWND, ULONG) = real(REGISTER_TOUCH, L"user32.dll", "RegisterTouchWindow");
    if (fn) return fn(window, flags);
    SetLastError(ERROR_NOT_SUPPORTED);
    return FALSE;
}

LONG WINAPI b7_GetDisplayConfigBufferSizes(UINT32 flags, UINT32 *paths, UINT32 *modes) {
    LONG(WINAPI * fn)(UINT32, UINT32 *, UINT32 *) = real(DISPLAY_SIZES, L"user32.dll", "GetDisplayConfigBufferSizes");
    if (fn) return fn(flags, paths, modes);
    if (paths) *paths = 0;
    if (modes) *modes = 0;
    return ERROR_NOT_SUPPORTED;
}

LONG WINAPI b7_QueryDisplayConfig(UINT32 flags, UINT32 *path_count, void *paths, UINT32 *mode_count, void *modes,
                                  void *topology) {
    LONG(WINAPI * fn)(UINT32, UINT32 *, void *, UINT32 *, void *, void *) =
        real(DISPLAY_QUERY, L"user32.dll", "QueryDisplayConfig");
    if (fn) return fn(flags, path_count, paths, mode_count, modes, topology);
    return ERROR_NOT_SUPPORTED;
}

LONG WINAPI b7_DisplayConfigGetDeviceInfo(void *header) {
    LONG(WINAPI * fn)(void *) = real(DISPLAY_INFO, L"user32.dll", "DisplayConfigGetDeviceInfo");
    if (fn) return fn(header);
    return ERROR_NOT_SUPPORTED;
}

BOOL WINAPI b7_GetWindowDisplayAffinity(HWND window, DWORD *affinity) {
    BOOL(WINAPI * fn)(HWND, DWORD *) = real(GET_AFFINITY, L"user32.dll", "GetWindowDisplayAffinity");
    if (fn) return fn(window, affinity);
    if (affinity == NULL || !IsWindow(window)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    *affinity = 0;
    return TRUE;
}

BOOL WINAPI b7_SetWindowDisplayAffinity(HWND window, DWORD affinity) {
    BOOL(WINAPI * fn)(HWND, DWORD) = real(SET_AFFINITY, L"user32.dll", "SetWindowDisplayAffinity");
    if (fn) return fn(window, affinity);
    if (affinity == 0) return TRUE;
    SetLastError(ERROR_NOT_SUPPORTED);
    return FALSE;
}

HRESULT WINAPI b7_SHGetPropertyStoreForWindow(HWND window, REFIID id, void **out) {
    HRESULT(WINAPI * fn)(HWND, REFIID, void **) = real(WINDOW_STORE, L"shell32.dll", "SHGetPropertyStoreForWindow");
    if (fn) return fn(window, id, out);
    if (out) *out = NULL;
    return E_NOTIMPL;
}

CONFIGRET WINAPI b7_CM_Get_DevNode_PropertyW(DEVINST node, const DEVPROPKEY *key, DEVPROPTYPE *type, PBYTE buffer,
                                             PULONG size, ULONG flags) {
    CONFIGRET(WINAPI * fn)(DEVINST, const DEVPROPKEY *, DEVPROPTYPE *, PBYTE, PULONG, ULONG) =
        real(DEVNODE_CFGMGR, L"cfgmgr32.dll", "CM_Get_DevNode_PropertyW");
    CONFIGRET(WINAPI * device_id)(DEVINST, PWSTR, ULONG, ULONG);
    HDEVINFO(WINAPI * create)(const GUID *, HWND);
    BOOL(WINAPI * open)(HDEVINFO, PCWSTR, HWND, DWORD, PSP_DEVINFO_DATA);
    BOOL(WINAPI * get)(HDEVINFO, PSP_DEVINFO_DATA, const DEVPROPKEY *, DEVPROPTYPE *, PBYTE, DWORD, PDWORD, DWORD);
    BOOL(WINAPI * destroy)(HDEVINFO);
    wchar_t id[MAX_DEVICE_ID_LEN];
    SP_DEVINFO_DATA data;
    HDEVINFO set;
    DWORD need = 0, error = 0;
    CONFIGRET result;
    if (fn) return fn(node, key, type, buffer, size, flags);
    device_id = lookup(DEVICE_ID, L"setupapi.dll", "CM_Get_Device_IDW");
    create = lookup(DEVINFO_CREATE, L"setupapi.dll", "SetupDiCreateDeviceInfoList");
    open = lookup(DEVINFO_OPEN, L"setupapi.dll", "SetupDiOpenDeviceInfoW");
    get = lookup(DEVINFO_PROPERTY, L"setupapi.dll", "SetupDiGetDevicePropertyW");
    destroy = lookup(DEVINFO_DESTROY, L"setupapi.dll", "SetupDiDestroyDeviceInfoList");
    if (!device_id || !create || !open || !get || !destroy) return CR_CALL_NOT_IMPLEMENTED;
    if (key == NULL || type == NULL || size == NULL || (buffer == NULL && *size != 0)) return CR_INVALID_POINTER;
    if (flags != 0) return CR_INVALID_FLAG;
    result = device_id(node, id, MAX_DEVICE_ID_LEN, 0);
    if (result != CR_SUCCESS) return result;
    set = create(NULL, NULL);
    if (set == INVALID_HANDLE_VALUE) return CR_OUT_OF_MEMORY;
    memset(&data, 0, sizeof data);
    data.cbSize = sizeof data;
    if (!open(set, id, NULL, 0, &data)) {
        destroy(set);
        return CR_NO_SUCH_DEVNODE;
    }
    if (!get(set, &data, key, type, buffer, *size, &need, 0)) error = GetLastError();
    destroy(set);
    *size = need;
    if (error == 0) return CR_SUCCESS;
    if (error == ERROR_INSUFFICIENT_BUFFER) return CR_BUFFER_SMALL;
    if (error == ERROR_NOT_FOUND || error == ERROR_INVALID_REG_PROPERTY) return CR_NO_SUCH_VALUE;
    if (error == ERROR_NO_SUCH_DEVINST) return CR_NO_SUCH_DEVNODE;
    return CR_FAILURE;
}

DWORD WINAPI b7_PowerSettingRegisterNotification(LPCGUID setting, DWORD flags, HANDLE recipient, PVOID *handle) {
    DWORD(WINAPI * fn)(LPCGUID, DWORD, HANDLE, PVOID *) =
        real(POWER_REGISTER, L"powrprof.dll", "PowerSettingRegisterNotification");
    if (fn) return fn(setting, flags, recipient, handle);
    if (handle) *handle = NULL;
    return ERROR_NOT_SUPPORTED;
}

DWORD WINAPI b7_PowerSettingUnregisterNotification(PVOID handle) {
    DWORD(WINAPI * fn)(PVOID) = real(POWER_UNREGISTER, L"powrprof.dll", "PowerSettingUnregisterNotification");
    if (fn) return fn(handle);
    return ERROR_INVALID_HANDLE;
}

LONG WINAPI b7_SspiEncodeAuthIdentityAsStrings(PVOID identity, PCWSTR *user, PCWSTR *domain, PCWSTR *packed) {
    LONG(WINAPI * fn)(PVOID, PCWSTR *, PCWSTR *, PCWSTR *) =
        real(SSPI_ENCODE, L"secur32.dll", "SspiEncodeAuthIdentityAsStrings");
    if (fn) return fn(identity, user, domain, packed);
    return (LONG)0x80090302;
}

void WINAPI b7_SspiFreeAuthIdentity(PVOID identity) {
    void(WINAPI * fn)(PVOID) = real(SSPI_FREE, L"secur32.dll", "SspiFreeAuthIdentity");
    if (fn) fn(identity);
}

void WINAPI b7_SspiLocalFree(PVOID memory) {
    void(WINAPI * fn)(PVOID) = real(SSPI_LOCAL_FREE, L"secur32.dll", "SspiLocalFree");
    if (fn) fn(memory);
    else if (memory) LocalFree(memory);
}

DWORD WINAPI b7_SspiPromptForCredentialsW(PCWSTR target, PVOID ui, DWORD error, PCWSTR package, PVOID input,
                                          PVOID *output, int *save, DWORD flags) {
    DWORD(WINAPI * fn)(PCWSTR, PVOID, DWORD, PCWSTR, PVOID, PVOID *, int *, DWORD) =
        real(SSPI_PROMPT, L"credui.dll", "SspiPromptForCredentialsW");
    if (fn) return fn(target, ui, error, package, input, output, save, flags);
    if (output) *output = NULL;
    return ERROR_NOT_SUPPORTED;
}

HRESULT WINAPI b7_MFCreateDeviceSource(PVOID attributes, PVOID *source) {
    HRESULT(WINAPI * fn)(PVOID, PVOID *) = real(MF_DEVICE_SOURCE, L"mf.dll", "MFCreateDeviceSource");
    if (fn) return fn(attributes, source);
    if (source) *source = NULL;
    return E_NOTIMPL;
}

HRESULT WINAPI b7_MFEnumDeviceSources(PVOID attributes, PVOID **devices, UINT32 *count) {
    HRESULT(WINAPI * fn)(PVOID, PVOID **, UINT32 *) = real(MF_ENUM_DEVICES, L"mf.dll", "MFEnumDeviceSources");
    if (fn) return fn(attributes, devices, count);
    if (devices == NULL || count == NULL) return E_POINTER;
    *devices = NULL;
    *count = 0;
    return S_OK;
}

HRESULT WINAPI b7_MFTEnumEx(GUID category, UINT32 flags, const void *input, const void *output, PVOID **activates,
                            UINT32 *count) {
    HRESULT(WINAPI * fn)(GUID, UINT32, const void *, const void *, PVOID **, UINT32 *) =
        real(MFT_ENUM_EX, L"mfplat.dll", "MFTEnumEx");
    if (fn) return fn(category, flags, input, output, activates, count);
    if (activates == NULL || count == NULL) return E_POINTER;
    *activates = NULL;
    *count = 0;
    return S_OK;
}

HRESULT WINAPI b7_MFCreateSourceReaderFromMediaSource(PVOID source, PVOID attributes, PVOID *reader) {
    HRESULT(WINAPI * fn)(PVOID, PVOID, PVOID *) =
        real(MF_SOURCE_READER, L"mfreadwrite.dll", "MFCreateSourceReaderFromMediaSource");
    if (fn) return fn(source, attributes, reader);
    if (reader) *reader = NULL;
    return E_NOTIMPL;
}

HANDLE WINAPI b7_FindFirstFileExW(LPCWSTR name, FINDEX_INFO_LEVELS level, LPVOID data, FINDEX_SEARCH_OPS search,
                                  LPVOID filter, DWORD flags) {
    HANDLE found = FindFirstFileExW(name, level, data, search, filter, flags);
    if (found == INVALID_HANDLE_VALUE && GetLastError() == ERROR_INVALID_PARAMETER &&
        (level == FindExInfoBasic || (flags & FIND_FIRST_EX_LARGE_FETCH) != 0)) {
        found = FindFirstFileExW(name, FindExInfoStandard, data, search, filter, flags & ~FIND_FIRST_EX_LARGE_FETCH);
    }
    return found;
}

HANDLE WINAPI b7_FindFirstFileExA(LPCSTR name, FINDEX_INFO_LEVELS level, LPVOID data, FINDEX_SEARCH_OPS search,
                                  LPVOID filter, DWORD flags) {
    HANDLE found = FindFirstFileExA(name, level, data, search, filter, flags);
    if (found == INVALID_HANDLE_VALUE && GetLastError() == ERROR_INVALID_PARAMETER &&
        (level == FindExInfoBasic || (flags & FIND_FIRST_EX_LARGE_FETCH) != 0)) {
        found = FindFirstFileExA(name, FindExInfoStandard, data, search, filter, flags & ~FIND_FIRST_EX_LARGE_FETCH);
    }
    return found;
}
