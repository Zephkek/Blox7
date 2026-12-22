#include "b7xp.h"

#include <intrin.h>
#include <powrprof.h>
#include <wchar.h>

#define INTERRUPT_TIME ((const volatile ULONG *)0x7FFE0008)
#define THREAD_BASICS 0
#define LARGEST_MEMORY_MODULE (16ull << 20)

typedef LONG (NTAPI *QueryThread)(HANDLE, int, void *, ULONG, ULONG *);

BOOL WINAPI b7_QueryUnbiasedInterruptTime(PULONGLONG time) {
    ULONG low, high;
    if (!time) return refuse(ERROR_INVALID_PARAMETER);
    do {
        high = INTERRUPT_TIME[1];
        low = INTERRUPT_TIME[0];
    } while (high != INTERRUPT_TIME[2]);
    *time = ((ULONGLONG)high << 32) | low;
    return TRUE;
}

static ULONGLONG clock_rate(void) {
    static volatile ULONGLONG rate;
    if (!rate) {
        DWORD mhz = 0, size = sizeof mhz;
        HKEY key;
        if (!SYSTEM("advapi32.dll", RegOpenKeyExW)(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", 0,
                                                   KEY_READ, &key)) {
            SYSTEM("advapi32.dll", RegQueryValueExW)(key, L"~MHz", NULL, NULL, (BYTE *)&mhz, &size);
            SYSTEM("advapi32.dll", RegCloseKey)(key);
        }
        rate = (mhz ? mhz : 2000) * 1000000ull;
    }
    return rate;
}

static ULONGLONG number(FILETIME time) { return ((ULONGLONG)time.dwHighDateTime << 32) | time.dwLowDateTime; }

static ULONG64 cycles(FILETIME kernel, FILETIME user) {
    return (ULONG64)((unsigned __int128)(number(kernel) + number(user)) * clock_rate() / 10000000);
}

BOOL WINAPI b7_QueryThreadCycleTime(HANDLE thread, PULONG64 out) {
    FILETIME created, ended, kernel, user;
    if (!GetThreadTimes(thread, &created, &ended, &kernel, &user)) return FALSE;
    *out = cycles(kernel, user);
    return TRUE;
}

BOOL WINAPI b7_QueryProcessCycleTime(HANDLE process, PULONG64 out) {
    FILETIME created, ended, kernel, user;
    if (!GetProcessTimes(process, &created, &ended, &kernel, &user)) return FALSE;
    *out = cycles(kernel, user);
    return TRUE;
}

BOOL WINAPI b7_GetProductInfo(DWORD major, DWORD minor, DWORD pack, DWORD pack_minor, PDWORD type) {
    (void)major;
    (void)minor;
    (void)pack;
    (void)pack_minor;
    *type = PRODUCT_PROFESSIONAL;
    return TRUE;
}

BOOL WINAPI b7_GetPhysicallyInstalledSystemMemory(PULONGLONG kilobytes) {
    MEMORYSTATUSEX memory = {.dwLength = sizeof memory};
    if (!GlobalMemoryStatusEx(&memory)) return FALSE;
    *kilobytes = (memory.ullTotalPhys + LARGEST_MEMORY_MODULE - 1) / LARGEST_MEMORY_MODULE * (LARGEST_MEMORY_MODULE >> 10);
    return TRUE;
}

static KAFFINITY processors(void) {
    DWORD_PTR process, system;
    SYSTEM_INFO info;
    if (GetProcessAffinityMask(GetCurrentProcess(), &process, &system) && system) return system;
    GetSystemInfo(&info);
    return info.dwActiveProcessorMask;
}

DWORD WINAPI b7_GetMaximumProcessorCount(WORD group) {
    return group == 0 || group == ALL_PROCESSOR_GROUPS ? (DWORD)__builtin_popcountll(processors()) : 0;
}

WORD WINAPI b7_GetMaximumProcessorGroupCount(void) { return 1; }

BOOL WINAPI b7_GetThreadGroupAffinity(HANDLE thread, PGROUP_AFFINITY out) {
    struct {
        LONG exit_status;
        PVOID teb, process, thread;
        KAFFINITY affinity;
        LONG priority, base_priority;
    } basics;
    const LONG status = NATIVE(QueryThread, "NtQueryInformationThread")(thread, THREAD_BASICS, &basics, sizeof basics, NULL);
    if (status < 0) return refuse_status(status);
    memset(out, 0, sizeof *out);
    out->Mask = basics.affinity;
    return TRUE;
}

static DWORD add_record(void *out, DWORD used, DWORD room, LOGICAL_PROCESSOR_RELATIONSHIP kind, const void *body, DWORD size) {
    const DWORD whole = offsetof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, Processor) + size;
    if (out && used + whole <= room) {
        PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX record = (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)((BYTE *)out + used);
        record->Relationship = kind;
        record->Size = whole;
        memcpy(&record->Processor, body, size);
    }
    return used + whole;
}

static DWORD add_processor(void *out, DWORD used, DWORD room, const SYSTEM_LOGICAL_PROCESSOR_INFORMATION *from) {
    PROCESSOR_RELATIONSHIP processor = {.GroupCount = 1};
    NUMA_NODE_RELATIONSHIP node = {.NodeNumber = from->NumaNode.NodeNumber};
    CACHE_RELATIONSHIP cache = {.Level = from->Cache.Level,
                                .Associativity = from->Cache.Associativity,
                                .LineSize = from->Cache.LineSize,
                                .CacheSize = from->Cache.Size,
                                .Type = from->Cache.Type};
    processor.GroupMask[0].Mask = node.GroupMask.Mask = cache.GroupMask.Mask = from->ProcessorMask;
    switch (from->Relationship) {
        case RelationProcessorCore: processor.Flags = from->ProcessorCore.Flags ? LTP_PC_SMT : 0; __attribute__((fallthrough));
        case RelationProcessorPackage: return add_record(out, used, room, from->Relationship, &processor, sizeof processor);
        case RelationNumaNode: return add_record(out, used, room, RelationNumaNode, &node, sizeof node);
        case RelationCache: return add_record(out, used, room, RelationCache, &cache, sizeof cache);
        default: return used;
    }
}

BOOL WINAPI b7_GetLogicalProcessorInformationEx(LOGICAL_PROCESSOR_RELATIONSHIP kind, PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX out,
                                                PDWORD length) {
    const DWORD room = out ? *length : 0;
    const HANDLE heap = GetProcessHeap();
    SYSTEM_LOGICAL_PROCESSOR_INFORMATION *list;
    DWORD size = 0, used = 0, i;
    BOOL read;
    GetLogicalProcessorInformation(NULL, &size);
    list = HeapAlloc(heap, 0, size);
    if (!list) return refuse(ERROR_NOT_ENOUGH_MEMORY);
    read = GetLogicalProcessorInformation(list, &size);
    for (i = 0; read && i < size / sizeof *list; i++)
        if (kind == RelationAll || kind == list[i].Relationship) used = add_processor(out, used, room, &list[i]);
    HeapFree(heap, 0, list);
    if (!read) return FALSE;
    if (kind == RelationAll || kind == RelationGroup) {
        GROUP_RELATIONSHIP group = {.MaximumGroupCount = 1, .ActiveGroupCount = 1};
        group.GroupInfo[0].ActiveProcessorMask = processors();
        group.GroupInfo[0].ActiveProcessorCount = (BYTE)__builtin_popcountll(processors());
        group.GroupInfo[0].MaximumProcessorCount = group.GroupInfo[0].ActiveProcessorCount;
        used = add_record(out, used, room, RelationGroup, &group, sizeof group);
    }
    *length = used;
    return used <= room || refuse(ERROR_INSUFFICIENT_BUFFER);
}

static volatile LONG g_awake[PowerRequestExecutionRequired + 1];
static HANDLE g_awake_changed;

static DWORD WINAPI keep_awake(LPVOID parameter) {
    (void)parameter;
    for (;;) {
        EXECUTION_STATE state = ES_CONTINUOUS;
        if (g_awake[PowerRequestDisplayRequired] > 0) state |= ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED;
        if (g_awake[PowerRequestSystemRequired] > 0 || g_awake[PowerRequestExecutionRequired] > 0) state |= ES_SYSTEM_REQUIRED;
        SetThreadExecutionState(state);
        WaitForSingleObject(g_awake_changed, INFINITE);
    }
}

static BOOL change_awake(HANDLE request, POWER_REQUEST_TYPE type, LONG step) {
    if (!request || request == INVALID_HANDLE_VALUE || (unsigned)type > PowerRequestExecutionRequired)
        return refuse(ERROR_INVALID_PARAMETER);
    if (!g_awake_changed) {
        const HANDLE changed = CreateEventW(NULL, FALSE, FALSE, NULL);
        HANDLE thread = NULL;
        if (!changed) return FALSE;
        if (InterlockedCompareExchangePointer(&g_awake_changed, changed, NULL)) CloseHandle(changed);
        else thread = CreateThread(NULL, 0, keep_awake, NULL, 0, NULL);
        if (thread) CloseHandle(thread);
    }
    InterlockedExchangeAdd(&g_awake[type], step);
    SetEvent(g_awake_changed);
    return TRUE;
}

HANDLE WINAPI b7_PowerCreateRequest(PREASON_CONTEXT context) {
    const HANDLE request = CreateEventW(NULL, TRUE, FALSE, NULL);
    (void)context;
    return request ? request : INVALID_HANDLE_VALUE;
}

BOOL WINAPI b7_PowerSetRequest(HANDLE request, POWER_REQUEST_TYPE type) { return change_awake(request, type, 1); }

BOOL WINAPI b7_PowerClearRequest(HANDLE request, POWER_REQUEST_TYPE type) { return change_awake(request, type, -1); }

POWER_PLATFORM_ROLE WINAPI b7_PowerDeterminePlatformRoleEx(ULONG version) {
    SYSTEM_POWER_STATUS status;
    (void)version;
    return GetSystemPowerStatus(&status) && !(status.BatteryFlag & 128) ? PlatformRoleMobile : PlatformRoleDesktop;
}

DWORD WINAPI b7_GetDynamicTimeZoneInformation(PDYNAMIC_TIME_ZONE_INFORMATION out) {
    TIME_ZONE_INFORMATION now;
    const DWORD season = GetTimeZoneInformation(&now);
    HKEY zones, zone;
    DWORD i;
    memset(out, 0, sizeof *out);
    memcpy(out, &now, offsetof(DYNAMIC_TIME_ZONE_INFORMATION, TimeZoneKeyName));
    if (season == TIME_ZONE_ID_INVALID ||
        SYSTEM("advapi32.dll", RegOpenKeyExW)(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Time Zones", 0,
                                              KEY_READ, &zones))
        return season;
    for (i = 0; !out->TimeZoneKeyName[0]; i++) {
        WCHAR name[128], standard[128] = {0};
        DWORD length = 128, size = sizeof standard - sizeof(WCHAR);
        if (SYSTEM("advapi32.dll", RegEnumKeyExW)(zones, i, name, &length, NULL, NULL, NULL, NULL)) break;
        if (SYSTEM("advapi32.dll", RegOpenKeyExW)(zones, name, 0, KEY_READ, &zone)) continue;
        if (!SYSTEM("advapi32.dll", RegQueryValueExW)(zone, L"Std", NULL, NULL, (BYTE *)standard, &size) &&
            !wcsncmp(standard, now.StandardName, sizeof now.StandardName / sizeof(WCHAR) - 1))
            wcscpy(out->TimeZoneKeyName, name);
        SYSTEM("advapi32.dll", RegCloseKey)(zone);
    }
    SYSTEM("advapi32.dll", RegCloseKey)(zones);
    return season;
}

LSTATUS WINAPI b7_RegSetKeyValueW(HKEY key, LPCWSTR path, LPCWSTR name, DWORD type, LPCVOID data, DWORD size) {
    HKEY opened;
    LSTATUS status =
        SYSTEM("advapi32.dll", RegCreateKeyExW)(key, path ? path : L"", 0, NULL, 0, KEY_SET_VALUE, NULL, &opened, NULL);
    if (status) return status;
    status = SYSTEM("advapi32.dll", RegSetValueExW)(opened, name, 0, type, data, size);
    SYSTEM("advapi32.dll", RegCloseKey)(opened);
    return status;
}

LSTATUS WINAPI b7_RegQueryValueExW(HKEY key, LPCWSTR name, LPDWORD reserved, LPDWORD type, LPBYTE data, LPDWORD size) {
    static const DWORD no_account_control = 0;
    BOOL room;
    if (!name || _wcsicmp(name, L"EnableLUA"))
        return SYSTEM("advapi32.dll", RegQueryValueExW)(key, name, reserved, type, data, size);
    if (data && !size) return ERROR_INVALID_PARAMETER;
    room = data && *size >= sizeof no_account_control;
    if (type) *type = REG_DWORD;
    if (size) *size = sizeof no_account_control;
    if (room) memcpy(data, &no_account_control, sizeof no_account_control);
    return data && !room ? ERROR_MORE_DATA : ERROR_SUCCESS;
}

NTSTATUS WINAPI b7_BCryptGenRandom(PVOID algorithm, PUCHAR out, ULONG size, ULONG flags) {
    typedef BOOLEAN (WINAPI *Fill)(PVOID, ULONG);
    const Fill fill = (Fill)(void *)system_proc(L"advapi32.dll", "SystemFunction036");
    (void)algorithm;
    (void)flags;
    return fill && fill(out, size) ? 0 : (NTSTATUS)0xC0000001;
}

HRESULT WINAPI b7_RegisterApplicationRestart(PCWSTR command, DWORD flags) {
    (void)command;
    (void)flags;
    return S_OK;
}

HRESULT WINAPI b7_UnregisterApplicationRestart(void) { return S_OK; }

ULONG WINAPI b7_EventRegister(LPCGUID provider, PVOID call, PVOID context, PULONGLONG handle) {
    (void)provider;
    (void)call;
    (void)context;
    *handle = 0;
    return ERROR_SUCCESS;
}

ULONG WINAPI b7_EventUnregister(ULONGLONG handle) {
    (void)handle;
    return ERROR_SUCCESS;
}

ULONG WINAPI b7_EventWrite(ULONGLONG handle, LPCVOID event, ULONG count, PVOID data) {
    (void)handle;
    (void)event;
    (void)count;
    (void)data;
    return ERROR_SUCCESS;
}

ULONG WINAPI b7_EventWriteTransfer(ULONGLONG handle, LPCVOID event, LPCGUID activity, LPCGUID related, ULONG count, PVOID data) {
    (void)activity;
    (void)related;
    return b7_EventWrite(handle, event, count, data);
}

typedef struct {
    GUID set;
    ULONG size, id, name_offset, name_size;
} Counters;

ULONG WINAPI b7_PerfStartProviderEx(LPGUID provider, PVOID context, HANDLE *handle) {
    (void)provider;
    (void)context;
    *handle = GetCurrentProcess();
    return ERROR_SUCCESS;
}

ULONG WINAPI b7_PerfStopProvider(HANDLE handle) {
    (void)handle;
    return ERROR_SUCCESS;
}

ULONG WINAPI b7_PerfSetCounterSetInfo(HANDLE handle, PVOID set, ULONG size) {
    (void)handle;
    (void)set;
    (void)size;
    return ERROR_SUCCESS;
}

ULONG WINAPI b7_PerfSetCounterRefValue(HANDLE handle, PVOID instance, ULONG id, PVOID value) {
    (void)handle;
    (void)instance;
    (void)id;
    (void)value;
    return ERROR_SUCCESS;
}

PVOID WINAPI b7_PerfCreateInstance(HANDLE handle, LPCGUID set, PCWSTR name, ULONG id) {
    const ULONG size = (ULONG)((wcslen(name) + 1) * sizeof(WCHAR));
    Counters *counters = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *counters + size);
    (void)handle;
    if (!counters) return NULL;
    counters->set = *set;
    counters->size = sizeof *counters + size;
    counters->id = id;
    counters->name_offset = sizeof *counters;
    counters->name_size = size;
    memcpy(counters + 1, name, size);
    return counters;
}

ULONG WINAPI b7_PerfDeleteInstance(HANDLE handle, PVOID instance) {
    (void)handle;
    HeapFree(GetProcessHeap(), 0, instance);
    return ERROR_SUCCESS;
}
