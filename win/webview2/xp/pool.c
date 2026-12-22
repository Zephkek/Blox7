#include "b7xp.h"

#include "../../boot/xp.h"

typedef struct {
    LONG holders;
} Pool;

typedef struct {
    PTP_WORK_CALLBACK call;
    PTP_SIMPLE_CALLBACK simple_call;
    void *context;
    volatile LONG holders, waiting, cancelled;
    HANDLE idle;
} Work;

typedef struct Shot Shot;

typedef struct {
    PTP_WAIT_CALLBACK call;
    void *context;
    SRWLOCK lock;
    Shot *armed;
    ULONGLONG shots, unwanted;
    LONG running, coming;
    volatile LONG holders;
} Wait;

struct Shot {
    Wait *wait;
    HANDLE registered;
    ULONGLONG number;
    BOOL started;
    volatile LONG holders;
};

typedef struct {
    void *unused[8];
} Instance;

static void *make(SIZE_T size) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size); }

PTP_POOL WINAPI b7_CreateThreadpool(PVOID reserved) {
    (void)reserved;
    return make(sizeof(Pool));
}

void WINAPI b7_CloseThreadpool(PTP_POOL pool) { HeapFree(GetProcessHeap(), 0, pool); }

void WINAPI b7_SetThreadpoolThreadMaximum(PTP_POOL pool, DWORD count) {
    (void)pool;
    (void)count;
}

BOOL WINAPI b7_SetThreadpoolThreadMinimum(PTP_POOL pool, DWORD count) {
    (void)pool;
    (void)count;
    return TRUE;
}

BOOL WINAPI b7_CallbackMayRunLong(PTP_CALLBACK_INSTANCE instance) {
    (void)instance;
    return TRUE;
}

static void let_go(Work *work) {
    if (InterlockedDecrement(&work->holders)) return;
    if (work->idle) CloseHandle(work->idle);
    HeapFree(GetProcessHeap(), 0, work);
}

static DWORD WINAPI run_work(LPVOID parameter) {
    Work *work = parameter;
    Instance instance = {0};
    if (work->simple_call) work->simple_call((PTP_CALLBACK_INSTANCE)&instance, work->context);
    else if (!work->cancelled) work->call((PTP_CALLBACK_INSTANCE)&instance, work->context, (PTP_WORK)work);
    if (!InterlockedDecrement(&work->waiting) && work->idle) SetEvent(work->idle);
    let_go(work);
    return 0;
}

static BOOL queue(Work *work) {
    InterlockedIncrement(&work->holders);
    InterlockedIncrement(&work->waiting);
    if (QueueUserWorkItem(run_work, work, WT_EXECUTELONGFUNCTION)) return TRUE;
    InterlockedDecrement(&work->waiting);
    let_go(work);
    return FALSE;
}

PTP_WORK WINAPI b7_CreateThreadpoolWork(PTP_WORK_CALLBACK call, PVOID context, PTP_CALLBACK_ENVIRON environment) {
    Work *work = make(sizeof *work);
    (void)environment;
    if (!work) return NULL;
    work->call = call;
    work->context = context;
    work->holders = 1;
    work->idle = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (work->idle) return (PTP_WORK)work;
    let_go(work);
    return NULL;
}

void WINAPI b7_SubmitThreadpoolWork(PTP_WORK handle) {
    ((Work *)handle)->cancelled = FALSE;
    while (!queue((Work *)handle)) Sleep(10);
}

void WINAPI b7_WaitForThreadpoolWorkCallbacks(PTP_WORK handle, BOOL cancel) {
    Work *work = (Work *)handle;
    if (cancel) work->cancelled = TRUE;
    while (work->waiting) WaitForSingleObject(work->idle, 50);
}

void WINAPI b7_CloseThreadpoolWork(PTP_WORK handle) { let_go((Work *)handle); }

BOOL WINAPI b7_TrySubmitThreadpoolCallback(PTP_SIMPLE_CALLBACK call, PVOID context, PTP_CALLBACK_ENVIRON environment) {
    Work *work = make(sizeof *work);
    BOOL queued;
    (void)environment;
    if (!work) return refuse(ERROR_NOT_ENOUGH_MEMORY);
    work->simple_call = call;
    work->context = context;
    work->holders = 1;
    queued = queue(work);
    let_go(work);
    return queued;
}

static void let_go_of_wait(Wait *wait) {
    if (!InterlockedDecrement(&wait->holders)) HeapFree(GetProcessHeap(), 0, wait);
}

static void let_go_of_shot(Shot *shot) {
    if (!InterlockedDecrement(&shot->holders)) HeapFree(GetProcessHeap(), 0, shot);
}

static void CALLBACK run_wait(PVOID parameter, BOOLEAN timed_out) {
    Shot *shot = parameter;
    Wait *wait = shot->wait;
    Instance instance = {0};
    BOOL was_armed, wanted;
    xp_AcquireSRWLockExclusive(&wait->lock);
    shot->started = TRUE;
    was_armed = wait->armed == shot;
    if (was_armed) wait->armed = NULL;
    else wait->coming--;
    wanted = shot->number > wait->unwanted;
    wait->running++;
    xp_ReleaseSRWLockExclusive(&wait->lock);
    if (wanted) wait->call((PTP_CALLBACK_INSTANCE)&instance, wait->context, (PTP_WAIT)wait, timed_out ? WAIT_TIMEOUT : WAIT_OBJECT_0);
    xp_AcquireSRWLockExclusive(&wait->lock);
    wait->running--;
    xp_ReleaseSRWLockExclusive(&wait->lock);
    if (was_armed) {
        UnregisterWait(shot->registered);
        let_go_of_shot(shot);
    }
    let_go_of_shot(shot);
    let_go_of_wait(wait);
}

static void disarm(Wait *wait, Shot *shot) {
    if (UnregisterWait(shot->registered) && !shot->started) {
        xp_AcquireSRWLockExclusive(&wait->lock);
        wait->coming--;
        xp_ReleaseSRWLockExclusive(&wait->lock);
        let_go_of_shot(shot);
        let_go_of_wait(wait);
    }
    let_go_of_shot(shot);
}

PTP_WAIT WINAPI b7_CreateThreadpoolWait(PTP_WAIT_CALLBACK call, PVOID context, PTP_CALLBACK_ENVIRON environment) {
    Wait *wait = make(sizeof *wait);
    (void)environment;
    if (!wait) return NULL;
    wait->call = call;
    wait->context = context;
    wait->holders = 1;
    return (PTP_WAIT)wait;
}

static DWORD milliseconds_until(const FILETIME *time) {
    ULARGE_INTEGER at = {{time->dwLowDateTime, time->dwHighDateTime}}, now;
    FILETIME clock;
    LONGLONG left = -(LONGLONG)at.QuadPart;
    if (left <= 0) {
        GetSystemTimeAsFileTime(&clock);
        now.LowPart = clock.dwLowDateTime;
        now.HighPart = clock.dwHighDateTime;
        left = (LONGLONG)(at.QuadPart - now.QuadPart);
    }
    if (left <= 0) return 0;
    return left / 10000 < INFINITE ? (DWORD)(left / 10000) : INFINITE - 1;
}

void WINAPI b7_SetThreadpoolWait(PTP_WAIT handle, HANDLE object, PFILETIME timeout) {
    Wait *wait = (Wait *)handle;
    Shot *next = object ? make(sizeof *next) : NULL, *before;
    BOOL failed = FALSE;
    xp_AcquireSRWLockExclusive(&wait->lock);
    while ((before = wait->armed) != NULL) {
        wait->armed = NULL;
        wait->coming++;
        xp_ReleaseSRWLockExclusive(&wait->lock);
        disarm(wait, before);
        xp_AcquireSRWLockExclusive(&wait->lock);
    }
    if (next) {
        next->wait = wait;
        next->holders = 2;
        next->number = ++wait->shots;
        wait->armed = next;
        InterlockedIncrement(&wait->holders);
        failed = !RegisterWaitForSingleObject(&next->registered, object, run_wait, next,
                                              timeout ? milliseconds_until(timeout) : INFINITE,
                                              WT_EXECUTEONLYONCE | WT_EXECUTELONGFUNCTION);
        if (failed) wait->armed = NULL;
    }
    xp_ReleaseSRWLockExclusive(&wait->lock);
    if (!failed) return;
    HeapFree(GetProcessHeap(), 0, next);
    let_go_of_wait(wait);
}

void WINAPI b7_WaitForThreadpoolWaitCallbacks(PTP_WAIT handle, BOOL cancel) {
    Wait *wait = (Wait *)handle;
    xp_AcquireSRWLockExclusive(&wait->lock);
    if (cancel) wait->unwanted = wait->armed ? wait->armed->number - 1 : wait->shots;
    while (wait->running + (cancel ? 0 : wait->coming)) {
        xp_ReleaseSRWLockExclusive(&wait->lock);
        Sleep(1);
        xp_AcquireSRWLockExclusive(&wait->lock);
    }
    xp_ReleaseSRWLockExclusive(&wait->lock);
}

void WINAPI b7_CloseThreadpoolWait(PTP_WAIT handle) {
    b7_SetThreadpoolWait(handle, NULL, NULL);
    let_go_of_wait((Wait *)handle);
}
