#include "layer.h"
#include <stddef.h>

typedef struct {
    LONG ExitStatus;
    PVOID TebBaseAddress;
    PVOID UniqueProcess;
    PVOID UniqueThread;
    KAFFINITY AffinityMask;
    LONG Priority;
    LONG BasePriority;
} ThreadBasicInformation;

NTSYSAPI LONG NTAPI NtQueryInformationThread(HANDLE thread, int what, PVOID out, ULONG size, PULONG written);

static DWORD count_bits(ULONG_PTR value) {
    DWORD n = 0;

    for (; value; value &= value - 1) n++;
    return n;
}

static KAFFINITY system_mask(void) {
    DWORD_PTR process = 0, system = 0;
    SYSTEM_INFO info;

    if (GetProcessAffinityMask(GetCurrentProcess(), &process, &system) && system) return system;
    GetSystemInfo(&info);
    return info.dwActiveProcessorMask;
}

BOOLEAN WINAPI s7_TryAcquireSRWLockExclusive(PSRWLOCK lock) {
    return !_interlockedbittestandset64((LONG64 *)&lock->Ptr, 0);
}

BOOLEAN WINAPI s7_TryAcquireSRWLockShared(PSRWLOCK lock) {
    volatile LONG64 *word = (volatile LONG64 *)&lock->Ptr;
    LONG64 seen = *word;

    for (;;) {
        LONG64 next, before;

        if (!seen) next = 0x11;
        else if ((seen & 0xF) == 1 && (seen >> 4)) next = seen + 0x10;
        else return FALSE;
        before = _InterlockedCompareExchange64(word, next, seen);
        if (before == seen) return TRUE;
        seen = before;
    }
}

DWORD WINAPI s7_GetActiveProcessorCount(WORD group) {
    if (group && group != ALL_PROCESSOR_GROUPS) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return 0;
    }
    return count_bits(system_mask());
}

VOID WINAPI s7_GetCurrentProcessorNumberEx(PPROCESSOR_NUMBER number) {
    number->Group = 0;
    number->Number = (BYTE)GetCurrentProcessorNumber();
    number->Reserved = 0;
}

BOOL WINAPI s7_GetThreadGroupAffinity(HANDLE thread, PGROUP_AFFINITY affinity) {
    ThreadBasicInformation info;

    if (!affinity || NtQueryInformationThread(thread, 0, &info, sizeof(info), NULL) < 0) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    affinity->Mask = info.AffinityMask;
    affinity->Group = 0;
    affinity->Reserved[0] = affinity->Reserved[1] = affinity->Reserved[2] = 0;
    return TRUE;
}

BOOL WINAPI s7_SetThreadGroupAffinity(HANDLE thread, const GROUP_AFFINITY *affinity, PGROUP_AFFINITY previous) {
    DWORD_PTR old;

    if (!affinity || affinity->Group || affinity->Reserved[0] || affinity->Reserved[1] || affinity->Reserved[2]) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    old = SetThreadAffinityMask(thread, affinity->Mask);
    if (!old) return FALSE;
    if (previous) {
        previous->Mask = old;
        previous->Group = 0;
        previous->Reserved[0] = previous->Reserved[1] = previous->Reserved[2] = 0;
    }
    return TRUE;
}

static DWORD put_record(BYTE *out, DWORD used, DWORD room, LOGICAL_PROCESSOR_RELATIONSHIP kind, DWORD size,
                        const void *body, DWORD body_size) {
    if (out && used + size <= room) {
        PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX record = (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)(out + used);

        memset(record, 0, size);
        record->Relationship = kind;
        record->Size = size;
        memcpy((BYTE *)record + 8, body, body_size);
    }
    return used + size;
}

BOOL WINAPI s7_GetLogicalProcessorInformationEx(LOGICAL_PROCESSOR_RELATIONSHIP wanted,
                                                PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX buffer, PDWORD length) {
    SYSTEM_LOGICAL_PROCESSOR_INFORMATION *items;
    HANDLE heap = GetProcessHeap();
    DWORD bytes = 0, count, i, used = 0, room;

    if (!length || (wanted > RelationGroup && wanted != RelationAll)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    room = buffer ? *length : 0;
    GetLogicalProcessorInformation(NULL, &bytes);
    if (!bytes) return FALSE;
    items = HeapAlloc(heap, 0, bytes);
    if (!items) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }
    if (!GetLogicalProcessorInformation(items, &bytes)) {
        HeapFree(heap, 0, items);
        return FALSE;
    }
    count = bytes / sizeof(*items);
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
            used = put_record((BYTE *)buffer, used, room, kind, 8 + sizeof(body), body, sizeof(body));
        } else if (kind == RelationNumaNode) {
            NUMA_NODE_RELATIONSHIP n;

            memset(&n, 0, sizeof(n));
            n.NodeNumber = it->NumaNode.NodeNumber;
            n.GroupMask.Mask = it->ProcessorMask;
            used = put_record((BYTE *)buffer, used, room, kind, 8 + sizeof(n), &n, sizeof(n));
        } else if (kind == RelationCache) {
            CACHE_RELATIONSHIP c;

            memset(&c, 0, sizeof(c));
            c.Level = it->Cache.Level;
            c.Associativity = it->Cache.Associativity;
            c.LineSize = it->Cache.LineSize;
            c.CacheSize = it->Cache.Size;
            c.Type = it->Cache.Type;
            c.GroupMask.Mask = it->ProcessorMask;
            used = put_record((BYTE *)buffer, used, room, kind, 8 + sizeof(c), &c, sizeof(c));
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
        used = put_record((BYTE *)buffer, used, room, RelationGroup, 8 + sizeof(body), body, sizeof(body));
    }
    *length = used;
    if (!buffer || used > room) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    return TRUE;
}

HANDLE WINAPI s7_FindFirstFileExW(LPCWSTR name, FINDEX_INFO_LEVELS level, LPVOID data, FINDEX_SEARCH_OPS search,
                                  LPVOID filter, DWORD flags) {
    if (level == FindExInfoBasic) level = FindExInfoStandard;
    return FindFirstFileExW(name, level, data, search, filter, flags & ~FIND_FIRST_EX_LARGE_FETCH);
}

HANDLE WINAPI s7_FindFirstFileExA(LPCSTR name, FINDEX_INFO_LEVELS level, LPVOID data, FINDEX_SEARCH_OPS search,
                                  LPVOID filter, DWORD flags) {
    if (level == FindExInfoBasic) level = FindExInfoStandard;
    return FindFirstFileExA(name, level, data, search, filter, flags & ~FIND_FIRST_EX_LARGE_FETCH);
}
