#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#include "xp.h"

#include <errno.h>
#include <locale.h>
#include <stdlib.h>
#include <winternl.h>

#define HELD 1ll
#define READERS_NEXT 2ll
#define PROMISED 4ll
#define READER (1ll << 3)
#define READERS (((1ll << 29) - 1) << 3)
#define WRITER_WAITS (1ll << 32)
#define WRITERS_WAITING (0xFFFFll << 32)
#define READER_WAITS (1ll << 48)
#define READERS_WAITING (0x7FFFll << 48)
#define SPINS 200
#define KEYED_EVENT_WAIT_AND_WAKE 3
#define THREAD_IS_TERMINATING 0xC000004Bu
#define INVALID_PARAMETER_2 0xC00000F0u
#define INVALID_PARAMETER_3 0xC00000F1u
#define VISTA_HELD 1ll
#define VISTA_WAITS 2ll
#define VISTA_FLAGS 15ll
#define VISTA_READER 16ll
#define IN_SECTION 0x80000000u
#define ONCE_RUNS 1ll
#define ONCE_DONE 2ll
#define ONCE_RUNS_ASYNC 3ll
#define ONCE_STATE 3ll
#define ONCE_WAITER 4ll

typedef BOOLEAN (NTAPI *ending_fn)(void);
typedef LONG (NTAPI *keyed_fn)(HANDLE, void *, BOOLEAN, LARGE_INTEGER *);
typedef LONG (NTAPI *open_keyed_fn)(HANDLE *, ACCESS_MASK, const OBJECT_ATTRIBUTES *);
typedef LONG (NTAPI *create_keyed_fn)(HANDLE *, ACCESS_MASK, const OBJECT_ATTRIBUTES *, ULONG);

static void *volatile g_keyed;
static keyed_fn volatile g_keyed_wait, g_keyed_release;
static ending_fn volatile g_ending;
static volatile int g_spins;

static void find_keyed_event(void) {
    static WCHAR name[] = L"\\KernelObjects\\CritSecOutOfMemoryEvent";
    UNICODE_STRING text = {sizeof name - sizeof(WCHAR), sizeof name, name};
    OBJECT_ATTRIBUTES object;
    SYSTEM_INFO system;
    HANDLE event;
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    open_keyed_fn open = (open_keyed_fn)(void *)GetProcAddress(ntdll, "NtOpenKeyedEvent");
    create_keyed_fn create = (create_keyed_fn)(void *)GetProcAddress(ntdll, "NtCreateKeyedEvent");
    g_keyed_wait = (keyed_fn)(void *)GetProcAddress(ntdll, "NtWaitForKeyedEvent");
    g_keyed_release = (keyed_fn)(void *)GetProcAddress(ntdll, "NtReleaseKeyedEvent");
    g_ending = (ending_fn)(void *)GetProcAddress(ntdll, "RtlDllShutdownInProgress");
    GetSystemInfo(&system);
    g_spins = system.dwNumberOfProcessors > 1 ? SPINS : 0;
    InitializeObjectAttributes(&object, &text, 0, NULL, NULL);
    if (open(&event, KEYED_EVENT_WAIT_AND_WAKE, &object) < 0 && create(&event, KEYED_EVENT_WAIT_AND_WAKE, NULL, 0) < 0)
        FatalAppExitW(0, L"Windows has no memory left for locks.");
    if (InterlockedCompareExchangePointer(&g_keyed, event, NULL)) CloseHandle(event);
}

static BOOL others_are_gone(void) {
    if (!g_keyed) find_keyed_event();
    return g_ending();
}

static void sleep_on(void *key) {
    if (others_are_gone()) TerminateProcess(GetCurrentProcess(), THREAD_IS_TERMINATING);
    g_keyed_wait(g_keyed, key, FALSE, NULL);
}

static void wake_on(void *key, LONG64 count) {
    if (others_are_gone()) return;
    while (count-- > 0) g_keyed_release(g_keyed, key, FALSE, NULL);
}

static BOOL swap(volatile LONG64 *state, LONG64 *seen, LONG64 next) {
    const LONG64 was = InterlockedCompareExchange64(state, next, *seen);
    const BOOL done = was == *seen;
    *seen = was;
    return done;
}

static void *readers_key(PSRWLOCK lock) { return (char *)lock + 2; }

void WINAPI xp_AcquireSRWLockExclusive(PSRWLOCK lock) {
    volatile LONG64 *state = (volatile LONG64 *)&lock->Ptr;
    LONG64 seen = *state, promise = 0;
    int spins = 0;
    for (;;) {
        if (!(seen & (HELD | READERS | PROMISED)) || (seen & promise)) {
            if (swap(state, &seen, (seen & ~promise) | HELD)) return;
        } else if (spins++ < g_spins) {
            YieldProcessor();
            seen = *state;
        } else if (swap(state, &seen, seen + WRITER_WAITS)) {
            sleep_on(lock);
            seen = *state;
            promise = PROMISED;
            spins = 0;
        }
    }
}

BOOLEAN WINAPI xp_TryAcquireSRWLockExclusive(PSRWLOCK lock) {
    volatile LONG64 *state = (volatile LONG64 *)&lock->Ptr;
    LONG64 seen = *state;
    while (!(seen & (HELD | READERS | PROMISED)))
        if (swap(state, &seen, seen | HELD)) return TRUE;
    return FALSE;
}

void WINAPI xp_AcquireSRWLockShared(PSRWLOCK lock) {
    volatile LONG64 *state = (volatile LONG64 *)&lock->Ptr;
    LONG64 seen = *state;
    int spins = 0;
    for (;;) {
        if (!(seen & (HELD | PROMISED)) && !((seen & READERS) && (seen & WRITERS_WAITING))) {
            if (swap(state, &seen, seen + READER)) return;
        } else if (spins++ < g_spins) {
            YieldProcessor();
            seen = *state;
        } else if (swap(state, &seen, seen + READER_WAITS)) {
            sleep_on(readers_key(lock));
            return;
        }
    }
}

BOOLEAN WINAPI xp_TryAcquireSRWLockShared(PSRWLOCK lock) {
    volatile LONG64 *state = (volatile LONG64 *)&lock->Ptr;
    LONG64 seen = *state;
    while (!(seen & (HELD | PROMISED)) && !((seen & READERS) && (seen & WRITERS_WAITING)))
        if (swap(state, &seen, seen + READER)) return TRUE;
    return FALSE;
}

static BOOLEAN WINAPI vista_TryAcquireSRWLockShared(PSRWLOCK lock) {
    volatile LONG64 *state = (volatile LONG64 *)&lock->Ptr;
    LONG64 seen = *state;
    while (!(seen & VISTA_HELD) || (!(seen & VISTA_WAITS) && (seen & ~VISTA_FLAGS)))
        if (swap(state, &seen, seen & VISTA_WAITS ? seen | VISTA_HELD : (seen + VISTA_READER) | VISTA_HELD)) return TRUE;
    return FALSE;
}

static void give_up(PSRWLOCK lock, LONG64 share) {
    volatile LONG64 *state = (volatile LONG64 *)&lock->Ptr;
    LONG64 seen = *state;
    for (;;) {
        LONG64 next = seen - share, readers = 0;
        BOOL writer = FALSE;
        if (!(next & READERS)) {
            readers = (next & READERS_WAITING) / READER_WAITS;
            writer = (next & WRITERS_WAITING) && !(readers && (next & READERS_NEXT));
            if (writer) next = (next | (readers ? READERS_NEXT : 0) | (share == READER ? PROMISED : 0)) - WRITER_WAITS;
            else next = (next & ~(READERS_NEXT | READERS_WAITING)) + readers * READER;
        }
        if (!swap(state, &seen, next)) continue;
        if (writer) wake_on(lock, 1);
        else if (readers) wake_on(readers_key(lock), readers);
        return;
    }
}

void WINAPI xp_ReleaseSRWLockExclusive(PSRWLOCK lock) { give_up(lock, HELD); }

void WINAPI xp_ReleaseSRWLockShared(PSRWLOCK lock) { give_up(lock, READER); }

struct sleeper {
    struct sleeper *older, *newer;
    HANDLE event;
    BOOL waits;
};

static struct sleeper *lock_sleepers(PCONDITION_VARIABLE condition) {
    volatile LONG64 *state = (volatile LONG64 *)&condition->Ptr;
    int tries;
    for (tries = 0;; tries++) {
        LONG64 seen = *state;
        if (!(seen & 1) && swap(state, &seen, seen | 1)) return (struct sleeper *)seen;
        if (tries < g_spins) YieldProcessor();
        else if (others_are_gone()) return NULL;
        else Sleep(tries < SPINS + 16 ? 0 : 1);
    }
}

static void unlock_sleepers(PCONDITION_VARIABLE condition, struct sleeper *newest) {
    InterlockedExchange64((volatile LONG64 *)&condition->Ptr, (LONG64)newest);
}

static struct sleeper *take_out(struct sleeper *newest, struct sleeper *one) {
    if (one->older) one->older->newer = one->newer;
    if (one->newer) one->newer->older = one->older;
    one->waits = FALSE;
    return one == newest ? one->older : newest;
}

static void wake_sleeper(struct sleeper *one) {
    if (one->event) SetEvent(one->event);
    else wake_on(one, 1);
}

static void leave_lock(void *lock, ULONG kind) {
    if (kind == IN_SECTION) LeaveCriticalSection(lock);
    else if (kind == CONDITION_VARIABLE_LOCKMODE_SHARED) xp_ReleaseSRWLockShared(lock);
    else xp_ReleaseSRWLockExclusive(lock);
}

static void enter_lock(void *lock, ULONG kind) {
    if (kind == IN_SECTION) EnterCriticalSection(lock);
    else if (kind == CONDITION_VARIABLE_LOCKMODE_SHARED) xp_AcquireSRWLockShared(lock);
    else xp_AcquireSRWLockExclusive(lock);
}

static BOOL sleep_until_woken(PCONDITION_VARIABLE condition, void *lock, DWORD ms, ULONG kind) {
    struct sleeper me = {NULL, NULL, NULL, TRUE};
    BOOL woken = TRUE;
    if (ms != INFINITE && !(me.event = CreateEventW(NULL, FALSE, FALSE, NULL))) {
        leave_lock(lock, kind);
        Sleep(ms < 10 ? ms : 10);
        enter_lock(lock, kind);
        return TRUE;
    }
    me.older = lock_sleepers(condition);
    if (me.older) me.older->newer = &me;
    unlock_sleepers(condition, &me);
    leave_lock(lock, kind);
    if (!me.event) {
        sleep_on(&me);
    } else {
        if (WaitForSingleObject(me.event, ms) == WAIT_TIMEOUT) {
            struct sleeper *newest = lock_sleepers(condition);
            woken = !me.waits;
            unlock_sleepers(condition, woken ? newest : take_out(newest, &me));
            if (woken) WaitForSingleObject(me.event, INFINITE);
        }
        CloseHandle(me.event);
    }
    enter_lock(lock, kind);
    if (!woken) SetLastError(ERROR_TIMEOUT);
    return woken;
}

static BOOL refuse(DWORD error) {
    SetLastError(error);
    return FALSE;
}

BOOL WINAPI xp_SleepConditionVariableSRW(PCONDITION_VARIABLE condition, PSRWLOCK lock, DWORD ms, ULONG flags) {
    if (flags & ~CONDITION_VARIABLE_LOCKMODE_SHARED) return refuse(ERROR_INVALID_PARAMETER);
    return sleep_until_woken(condition, lock, ms, flags);
}

BOOL WINAPI xp_SleepConditionVariableCS(PCONDITION_VARIABLE condition, PCRITICAL_SECTION section, DWORD ms) {
    return sleep_until_woken(condition, section, ms, IN_SECTION);
}

void WINAPI xp_WakeConditionVariable(PCONDITION_VARIABLE condition) {
    struct sleeper *newest, *oldest;
    MemoryBarrier();
    if (!condition->Ptr) return;
    newest = oldest = lock_sleepers(condition);
    while (oldest && oldest->older) oldest = oldest->older;
    unlock_sleepers(condition, oldest ? take_out(newest, oldest) : NULL);
    if (oldest) wake_sleeper(oldest);
}

void WINAPI xp_WakeAllConditionVariable(PCONDITION_VARIABLE condition) {
    struct sleeper *one, *newer = NULL;
    MemoryBarrier();
    if (!condition->Ptr) return;
    for (one = lock_sleepers(condition); one; one = one->older) {
        one->waits = FALSE;
        newer = one;
    }
    unlock_sleepers(condition, NULL);
    for (one = newer; one; one = newer) {
        newer = one->newer;
        wake_sleeper(one);
    }
}

BOOL WINAPI xp_InitOnceBeginInitialize(PINIT_ONCE once, DWORD flags, PBOOL pending, LPVOID *context) {
    volatile LONG64 *state = (volatile LONG64 *)&once->Ptr;
    LONG64 seen = *state;
    if (flags && flags != INIT_ONCE_CHECK_ONLY && flags != INIT_ONCE_ASYNC) return refuse(ERROR_INVALID_PARAMETER);
    for (;;) {
        const LONG64 now = seen & ONCE_STATE;
        if (now == ONCE_DONE) {
            if (context) *context = (void *)(seen - ONCE_DONE);
            *pending = FALSE;
            return TRUE;
        }
        if (flags == INIT_ONCE_CHECK_ONLY) return refuse(ERROR_GEN_FAILURE);
        if (now && (now == ONCE_RUNS_ASYNC) != (flags == INIT_ONCE_ASYNC)) return refuse(ERROR_INVALID_PARAMETER);
        if (now == ONCE_RUNS) {
            if (!swap(state, &seen, seen + ONCE_WAITER)) continue;
            sleep_on(once);
            seen = *state;
        } else if (now || swap(state, &seen, flags ? ONCE_RUNS_ASYNC : ONCE_RUNS)) {
            *pending = TRUE;
            return TRUE;
        }
    }
}

BOOL WINAPI xp_InitOnceComplete(PINIT_ONCE once, DWORD flags, LPVOID context) {
    volatile LONG64 *state = (volatile LONG64 *)&once->Ptr;
    LONG64 seen = *state;
    const BOOL failed = flags == INIT_ONCE_INIT_FAILED;
    if ((flags && !failed && flags != INIT_ONCE_ASYNC) || ((LONG64)context & ONCE_STATE) || (failed && context)) return refuse(ERROR_INVALID_PARAMETER);
    do {
        const LONG64 now = seen & ONCE_STATE;
        if (!now || now == ONCE_DONE) return refuse(ERROR_GEN_FAILURE);
        if ((now == ONCE_RUNS_ASYNC) != (flags == INIT_ONCE_ASYNC)) return refuse(ERROR_INVALID_PARAMETER);
    } while (!swap(state, &seen, failed ? 0 : (LONG64)context | ONCE_DONE));
    wake_on(once, seen / ONCE_WAITER);
    return TRUE;
}

BOOL WINAPI xp_InitOnceExecuteOnce(PINIT_ONCE once, PINIT_ONCE_FN start, PVOID parameter, LPVOID *context) {
    BOOL pending = FALSE;
    if (!xp_InitOnceBeginInitialize(once, 0, &pending, context)) RaiseException(INVALID_PARAMETER_2, EXCEPTION_NONCONTINUABLE, 0, NULL);
    if (!pending) return TRUE;
    if (!start(once, parameter, context)) {
        xp_InitOnceComplete(once, INIT_ONCE_INIT_FAILED, NULL);
        return FALSE;
    }
    if (!xp_InitOnceComplete(once, 0, context ? *context : NULL)) RaiseException(INVALID_PARAMETER_3, EXCEPTION_NONCONTINUABLE, 0, NULL);
    return TRUE;
}

ULONGLONG WINAPI xp_GetTickCount64(void) {
    const volatile ULONG64 *count = (const volatile ULONG64 *)(uintptr_t)0x7FFE0320u;
    const volatile ULONG *multiplier = (const volatile ULONG *)(uintptr_t)0x7FFE0004u;
    return (ULONGLONG)((unsigned __int128)*count * *multiplier >> 24);
}

static void WINAPI xp_FlushProcessWriteBuffers(void) {
    static SRWLOCK lock;
    static volatile LONG *page;
    DWORD old;
    xp_AcquireSRWLockExclusive(&lock);
    if (!page) page = VirtualAlloc(NULL, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (page && VirtualProtect((void *)page, 4096, PAGE_READWRITE, &old)) {
        InterlockedIncrement(page);
        VirtualProtect((void *)page, 4096, PAGE_NOACCESS, &old);
    }
    xp_ReleaseSRWLockExclusive(&lock);
}

static UINT WINAPI xp_GetErrorMode(void) {
    const UINT mode = SetErrorMode(SEM_FAILCRITICALERRORS);
    SetErrorMode(mode);
    return mode;
}

static double crt_strtod_l(const char *text, char **end, _locale_t locale) {
    (void)locale;
    return strtod(text, end);
}

static int crt_mbtowc_l(wchar_t *to, const char *from, size_t size, _locale_t locale) {
    (void)locale;
    return mbtowc(to, from, size);
}

static errno_t crt_wcrtomb_s(size_t *written, char *to, size_t size, wchar_t from, mbstate_t *state) {
    (void)state;
    if (to && (!size || from > 0xFF)) {
        if (written) *written = (size_t)-1;
        return from > 0xFF ? EILSEQ : ERANGE;
    }
    if (to) *to = (char)from;
    if (written) *written = 1;
    return 0;
}

#define FIRST(type, name, takes, gives)                 \
    static type WINAPI first_##name takes;              \
    type(WINAPI *__imp_##name) takes = first_##name;    \
    static type WINAPI first_##name takes {             \
        bind_imports();                                 \
        return __imp_##name gives;                      \
    }

static void bind_imports(void);

FIRST(void, AcquireSRWLockExclusive, (PSRWLOCK lock), (lock))
FIRST(void, ReleaseSRWLockExclusive, (PSRWLOCK lock), (lock))
FIRST(void, AcquireSRWLockShared, (PSRWLOCK lock), (lock))
FIRST(void, ReleaseSRWLockShared, (PSRWLOCK lock), (lock))
FIRST(BOOLEAN, TryAcquireSRWLockShared, (PSRWLOCK lock), (lock))
FIRST(BOOL, SleepConditionVariableSRW, (PCONDITION_VARIABLE condition, PSRWLOCK lock, DWORD ms, ULONG flags), (condition, lock, ms, flags))
FIRST(BOOL, SleepConditionVariableCS, (PCONDITION_VARIABLE condition, PCRITICAL_SECTION section, DWORD ms), (condition, section, ms))
FIRST(void, WakeConditionVariable, (PCONDITION_VARIABLE condition), (condition))
FIRST(void, WakeAllConditionVariable, (PCONDITION_VARIABLE condition), (condition))
FIRST(BOOL, InitOnceBeginInitialize, (PINIT_ONCE once, DWORD flags, PBOOL pending, LPVOID *context), (once, flags, pending, context))
FIRST(BOOL, InitOnceComplete, (PINIT_ONCE once, DWORD flags, LPVOID context), (once, flags, context))
FIRST(BOOL, InitOnceExecuteOnce, (PINIT_ONCE once, PINIT_ONCE_FN start, PVOID parameter, LPVOID *context), (once, start, parameter, context))
FIRST(ULONGLONG, GetTickCount64, (void), ())
FIRST(void, FlushProcessWriteBuffers, (void), ())
FIRST(UINT, GetErrorMode, (void), ())
FIRST(double, _strtod_l, (const char *text, char **end, _locale_t locale), (text, end, locale))
FIRST(int, _mbtowc_l, (wchar_t *to, const char *from, size_t size, _locale_t locale), (to, from, size, locale))
FIRST(errno_t, wcrtomb_s, (size_t *written, char *to, size_t size, wchar_t from, mbstate_t *state), (written, to, size, from, state))

#define THUNK(name) __asm__(".section .text$" #name ",\"xr\"\n.globl " #name "\n" #name ":\n\tjmpq *__imp_" #name "(%rip)\n.text\n")
THUNK(AcquireSRWLockExclusive);
THUNK(ReleaseSRWLockExclusive);
THUNK(AcquireSRWLockShared);
THUNK(ReleaseSRWLockShared);
THUNK(TryAcquireSRWLockShared);
THUNK(SleepConditionVariableSRW);
THUNK(SleepConditionVariableCS);
THUNK(WakeConditionVariable);
THUNK(WakeAllConditionVariable);
THUNK(InitOnceBeginInitialize);
THUNK(InitOnceComplete);
THUNK(InitOnceExecuteOnce);
THUNK(GetTickCount64);
THUNK(FlushProcessWriteBuffers);
THUNK(GetErrorMode);
THUNK(_strtod_l);
THUNK(_mbtowc_l);
THUNK(wcrtomb_s);

#define BIND(dll, name, own)                                                     \
    do {                                                                         \
        void *found = dll ? (void *)GetProcAddress(dll, #name) : NULL;           \
        *(void **)&__imp_##name = found ? found : (void *)own;                   \
    } while (0)

__attribute__((constructor)) static void bind_imports(void) {
    HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll"), msvcrt = GetModuleHandleW(L"msvcrt.dll");
    BIND(kernel32, AcquireSRWLockExclusive, xp_AcquireSRWLockExclusive);
    BIND(kernel32, ReleaseSRWLockExclusive, xp_ReleaseSRWLockExclusive);
    BIND(kernel32, AcquireSRWLockShared, xp_AcquireSRWLockShared);
    BIND(kernel32, ReleaseSRWLockShared, xp_ReleaseSRWLockShared);
    BIND(kernel32, TryAcquireSRWLockShared, (__imp_AcquireSRWLockShared == xp_AcquireSRWLockShared ? xp_TryAcquireSRWLockShared : vista_TryAcquireSRWLockShared));
    BIND(kernel32, SleepConditionVariableSRW, xp_SleepConditionVariableSRW);
    BIND(kernel32, SleepConditionVariableCS, xp_SleepConditionVariableCS);
    BIND(kernel32, WakeConditionVariable, xp_WakeConditionVariable);
    BIND(kernel32, WakeAllConditionVariable, xp_WakeAllConditionVariable);
    BIND(kernel32, InitOnceBeginInitialize, xp_InitOnceBeginInitialize);
    BIND(kernel32, InitOnceComplete, xp_InitOnceComplete);
    BIND(kernel32, InitOnceExecuteOnce, xp_InitOnceExecuteOnce);
    BIND(kernel32, GetTickCount64, xp_GetTickCount64);
    BIND(kernel32, FlushProcessWriteBuffers, xp_FlushProcessWriteBuffers);
    BIND(kernel32, GetErrorMode, xp_GetErrorMode);
    BIND(msvcrt, _strtod_l, crt_strtod_l);
    BIND(msvcrt, _mbtowc_l, crt_mbtowc_l);
    BIND(msvcrt, wcrtomb_s, crt_wcrtomb_s);
    if (__imp_AcquireSRWLockExclusive == xp_AcquireSRWLockExclusive && !g_keyed) find_keyed_event();
}
