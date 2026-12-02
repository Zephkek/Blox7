#include <windows.h>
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
    (void)group;
    GetSystemInfo(&info);
    return info.dwNumberOfProcessors;
}

static FARPROC kernel32(const char *name) { return GetProcAddress(GetModuleHandleW(L"kernel32.dll"), name); }

static BOOLEAN WINAPI try_lock_first(PSRWLOCK lock) {
    try_lock_fn real = (try_lock_fn)(void *)kernel32("TryAcquireSRWLockExclusive");
    __imp_TryAcquireSRWLockExclusive = real ? real : try_lock_vista;
    return __imp_TryAcquireSRWLockExclusive(lock);
}

static DWORD WINAPI count_first(WORD group) {
    count_fn real = (count_fn)(void *)kernel32("GetActiveProcessorCount");
    __imp_GetActiveProcessorCount = real ? real : count_vista;
    return __imp_GetActiveProcessorCount(group);
}

__attribute__((constructor)) static void bind_at_start(void) {
    try_lock_fn lock = (try_lock_fn)(void *)kernel32("TryAcquireSRWLockExclusive");
    count_fn count = (count_fn)(void *)kernel32("GetActiveProcessorCount");
    __imp_TryAcquireSRWLockExclusive = lock ? lock : try_lock_vista;
    __imp_GetActiveProcessorCount = count ? count : count_vista;
}
