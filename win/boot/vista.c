#include "xp.h"
#include <intrin.h>

typedef BOOLEAN (WINAPI *try_lock_fn)(PSRWLOCK);
typedef DWORD (WINAPI *count_fn)(WORD);

static BOOLEAN WINAPI try_lock_first(PSRWLOCK lock);
static DWORD WINAPI count_first(WORD group);

try_lock_fn __imp_TryAcquireSRWLockExclusive = try_lock_first;
count_fn __imp_GetActiveProcessorCount = count_first;

static BOOLEAN WINAPI try_lock_vista(PSRWLOCK lock) {
    return !_interlockedbittestandset64((LONG64 *)&lock->Ptr, 0);
}

static DWORD WINAPI count_vista(WORD group) {
    SYSTEM_INFO info;
    if (group != 0 && group != ALL_PROCESSOR_GROUPS) return 0;
    GetSystemInfo(&info);
    return info.dwNumberOfProcessors;
}

__attribute__((constructor)) static void bind_imports(void) {
    HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
    try_lock_fn try_lock = (try_lock_fn)(void *)GetProcAddress(kernel32, "TryAcquireSRWLockExclusive");
    count_fn count = (count_fn)(void *)GetProcAddress(kernel32, "GetActiveProcessorCount");
    __imp_TryAcquireSRWLockExclusive = try_lock ? try_lock : GetProcAddress(kernel32, "AcquireSRWLockExclusive") ? try_lock_vista : xp_TryAcquireSRWLockExclusive;
    __imp_GetActiveProcessorCount = count ? count : count_vista;
}

static BOOLEAN WINAPI try_lock_first(PSRWLOCK lock) {
    bind_imports();
    return __imp_TryAcquireSRWLockExclusive(lock);
}

static DWORD WINAPI count_first(WORD group) {
    bind_imports();
    return __imp_GetActiveProcessorCount(group);
}
