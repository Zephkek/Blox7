#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#include <stdio.h>
#include <string.h>

#include "../boot/xp.c"

#define THREADS 12
#define ROUNDS 60000

static SRWLOCK g_lock, g_gate, g_queue_lock;
static CONDITION_VARIABLE g_filled, g_emptied, g_start;
static volatile LONG g_inside_writers, g_inside_readers, g_broken, g_most_readers, g_tried, g_got;
static long long g_count, g_mirror;
static int g_queue[8], g_head, g_size, g_open;
static volatile LONG64 g_sent, g_received;
static int g_failed;

static void check(int ok, const char *what) {
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    fflush(stdout);
    if (!ok) g_failed++;
}

static DWORD WINAPI mixed(void *seed_at) {
    unsigned seed = (unsigned)(size_t)seed_at * 2654435761u + 1;
    int i;
    xp_AcquireSRWLockExclusive(&g_gate);
    while (!g_open) xp_SleepConditionVariableSRW(&g_start, &g_gate, INFINITE, 0);
    xp_ReleaseSRWLockExclusive(&g_gate);
    for (i = 0; i < ROUNDS; i++) {
        seed = seed * 1664525 + 1013904223;
        if (seed >> 30 == 0 || (seed >> 28 & 3) == 1) {
            BOOL held = TRUE;
            if (seed >> 27 & 1) {
                InterlockedIncrement(&g_tried);
                held = xp_TryAcquireSRWLockExclusive(&g_lock);
                if (held) InterlockedIncrement(&g_got);
            } else {
                xp_AcquireSRWLockExclusive(&g_lock);
            }
            if (!held) continue;
            if (InterlockedIncrement(&g_inside_writers) != 1 || g_inside_readers) InterlockedIncrement(&g_broken);
            g_count++;
            if (!(seed & 0xFF00)) Sleep(0);
            g_mirror++;
            InterlockedDecrement(&g_inside_writers);
            xp_ReleaseSRWLockExclusive(&g_lock);
        } else {
            LONG now;
            xp_AcquireSRWLockShared(&g_lock);
            now = InterlockedIncrement(&g_inside_readers);
            if (g_inside_writers || g_count != g_mirror) InterlockedIncrement(&g_broken);
            if (now > g_most_readers) g_most_readers = now;
            if (!(seed & 0xFF00)) Sleep(0);
            InterlockedDecrement(&g_inside_readers);
            xp_ReleaseSRWLockShared(&g_lock);
        }
    }
    return 0;
}

static DWORD WINAPI sender(void *n) {
    int i;
    for (i = 0; i < ROUNDS; i++) {
        xp_AcquireSRWLockExclusive(&g_queue_lock);
        while (g_size == 8) xp_SleepConditionVariableSRW(&g_emptied, &g_queue_lock, (DWORD)(size_t)n & 1 ? 1 : INFINITE, 0);
        g_queue[(g_head + g_size++) % 8] = i;
        xp_ReleaseSRWLockExclusive(&g_queue_lock);
        xp_WakeConditionVariable(&g_filled);
        InterlockedExchangeAdd64(&g_sent, i);
    }
    return 0;
}

static DWORD WINAPI receiver(void *n) {
    int i, item;
    for (i = 0; i < ROUNDS; i++) {
        xp_AcquireSRWLockExclusive(&g_queue_lock);
        while (!g_size) xp_SleepConditionVariableSRW(&g_filled, &g_queue_lock, (DWORD)(size_t)n & 1 ? 1 : INFINITE, 0);
        item = g_queue[g_head];
        g_head = (g_head + 1) % 8;
        g_size--;
        xp_ReleaseSRWLockExclusive(&g_queue_lock);
        xp_WakeConditionVariable(&g_emptied);
        InterlockedExchangeAdd64(&g_received, item);
    }
    return 0;
}

static SRWLOCK g_fair_lock, g_own_lock;
static CONDITION_VARIABLE g_own_filled;
static volatile LONG g_stop, g_longest[2], g_turns[2], g_own[8], g_taken, g_flagged;
static volatile LONG g_x, g_y, g_round, g_seen_by_plain, g_ready, g_both_missed;

static void spin_for(int loops) {
    volatile int i;
    for (i = 0; i < loops; i++) {}
}

static DWORD WINAPI crowd(void *readers) {
    while (!g_stop) {
        if (readers) {
            xp_AcquireSRWLockShared(&g_fair_lock);
            spin_for(20000);
            xp_ReleaseSRWLockShared(&g_fair_lock);
        } else {
            xp_AcquireSRWLockExclusive(&g_fair_lock);
            spin_for(2000);
            xp_ReleaseSRWLockExclusive(&g_fair_lock);
        }
    }
    return 0;
}

static DWORD WINAPI lonely_one(void *reader) {
    const int kind = reader != NULL;
    while (!g_stop) {
        const DWORD before = GetTickCount();
        LONG waited;
        if (reader) xp_AcquireSRWLockShared(&g_fair_lock);
        else xp_AcquireSRWLockExclusive(&g_fair_lock);
        waited = (LONG)(GetTickCount() - before);
        if (waited > g_longest[kind]) g_longest[kind] = waited;
        g_turns[kind]++;
        if (reader) xp_ReleaseSRWLockShared(&g_fair_lock);
        else xp_ReleaseSRWLockExclusive(&g_fair_lock);
    }
    return 0;
}

static void fairness(int reader) {
    HANDLE threads[7];
    char text[160];
    int i;
    g_stop = 0;
    for (i = 0; i < 6; i++) threads[i] = CreateThread(NULL, 0, crowd, (void *)(size_t)!reader, 0, NULL);
    threads[6] = CreateThread(NULL, 0, lonely_one, (void *)(size_t)reader, 0, NULL);
    Sleep(3000);
    InterlockedExchange(&g_stop, 1);
    snprintf(text, sizeof text, "one %s among six busy %s waits %ld ms at most (%ld turns)", reader ? "reader" : "writer", reader ? "writers" : "readers", g_longest[reader],
             g_turns[reader]);
    check(WaitForMultipleObjects(7, threads, TRUE, 20000) != WAIT_TIMEOUT && g_longest[reader] < 200 && g_turns[reader] > 300, text);
    for (i = 0; i < 7; i++) CloseHandle(threads[i]);
}

static DWORD WINAPI own_waiter(void *n) {
    const size_t me = (size_t)n;
    for (;;) {
        xp_AcquireSRWLockExclusive(&g_own_lock);
        while (!g_own[me] && !g_stop) xp_SleepConditionVariableSRW(&g_own_filled, &g_own_lock, me & 4 ? 1 : INFINITE, 0);
        if (!g_own[me]) break;
        g_own[me] = 0;
        g_taken++;
        xp_ReleaseSRWLockExclusive(&g_own_lock);
    }
    xp_ReleaseSRWLockExclusive(&g_own_lock);
    return 0;
}

static DWORD WINAPI own_waker(void *seed_at) {
    unsigned seed = (unsigned)(size_t)seed_at * 2654435761u + 1;
    while (!g_stop) {
        int which, marked = 0;
        seed = seed * 1664525 + 1013904223;
        which = seed >> 29;
        xp_AcquireSRWLockExclusive(&g_own_lock);
        if (!g_own[which] && !g_stop) {
            g_own[which] = marked = 1;
            g_flagged++;
        }
        xp_ReleaseSRWLockExclusive(&g_own_lock);
        if (marked) xp_WakeAllConditionVariable(&g_own_filled);
        else SwitchToThread();
    }
    return 0;
}

static void nobody_misses_a_wake(void) {
    HANDLE threads[10];
    char text[160];
    int i, stuck = 0;
    LONG before = -1;
    g_stop = 0;
    for (i = 0; i < 8; i++) threads[i] = CreateThread(NULL, 0, own_waiter, (void *)(size_t)i, 0, NULL);
    for (i = 8; i < 10; i++) threads[i] = CreateThread(NULL, 0, own_waker, (void *)(size_t)i, 0, NULL);
    for (i = 0; i < 10 && !stuck; i++) {
        int k;
        Sleep(500);
        stuck = g_taken == before;
        before = g_taken;
        for (k = 0; k < 8; k++) {
            int tries = 0;
            while (g_own[k] && tries < 2000) {
                const LONG at = g_taken;
                Sleep(1);
                if (at == g_taken || ++tries > 1000) tries++;
            }
            stuck |= tries >= 2000;
        }
    }
    snprintf(text, sizeof text, "eight waiters on one condition, each woken for itself: %ld wakes, %ld taken", g_flagged, g_taken);
    check(!stuck, text);
    xp_AcquireSRWLockExclusive(&g_own_lock);
    g_stop = 1;
    xp_ReleaseSRWLockExclusive(&g_own_lock);
    xp_WakeAllConditionVariable(&g_own_filled);
    check(WaitForMultipleObjects(10, threads, TRUE, 20000) != WAIT_TIMEOUT && !g_own_filled.Ptr && !g_own_lock.Ptr, "and all of them end");
}

static DWORD WINAPI plain_side(void *unused) {
    LONG round = 0;
    (void)unused;
    while (!g_stop) {
        if (g_round == round) continue;
        round = g_round;
        g_x = 1;
        __asm__ volatile("" : : : "memory");
        g_seen_by_plain = g_y;
        __asm__ volatile("" : : : "memory");
        g_ready = round;
    }
    return 0;
}

static void barrier(void) {
    HANDLE thread;
    char text[160];
    LONG i;
    const DWORD until = GetTickCount() + 3000;
    g_stop = 0;
    thread = CreateThread(NULL, 0, plain_side, NULL, 0, NULL);
    for (i = 1; GetTickCount() < until; i++) {
        LONG seen;
        g_x = g_y = 0;
        MemoryBarrier();
        g_round = i;
        spin_for(i & 63);
        g_y = 1;
        FlushProcessWriteBuffers();
        seen = g_x;
        while (g_ready != i) YieldProcessor();
        if (!seen && !g_seen_by_plain) g_both_missed++;
    }
    g_stop = 1;
    WaitForSingleObject(thread, INFINITE);
    snprintf(text, sizeof text, "FlushProcessWriteBuffers empties the other processor's buffer (%ld rounds, %ld times both sides missed the other's write)", i, g_both_missed);
    check(!g_both_missed, text);
}

#define LANES 4
#define SECTION_LANE 3
#define MILL_THREADS 48
#define ROUND_MS 400
#define STUCK_MS 30000

struct lane {
    SRWLOCK lock;
    CRITICAL_SECTION section;
    CONDITION_VARIABLE more, turned;
    volatile LONG writers, readers;
    volatile LONG64 a, b, tokens, made, used, turn;
};

struct hand {
    struct lane *lane;
    volatile LONG waits;
    volatile LONG64 seen;
};

static struct lane g_lanes[LANES];
static struct hand g_hands[MILL_THREADS];
static HANDLE g_go, g_home;
static volatile LONG g_working, g_draining, g_mill_over, g_mill_broken, g_at_home;
static volatile LONG64 g_actions[8], g_timed_out, g_timed_woken, g_forever_woken, g_tries_got;

static void mill_wrong(void) { InterlockedIncrement(&g_mill_broken); }

static BOOL is_section(const struct lane *lane) { return lane == &g_lanes[SECTION_LANE]; }

static void writer_in(struct lane *lane) {
    if (InterlockedIncrement(&lane->writers) != 1 || lane->readers || lane->a != lane->b) mill_wrong();
}

static void writer_out(struct lane *lane) { InterlockedDecrement(&lane->writers); }

static void reader_in(struct lane *lane) {
    InterlockedIncrement(&lane->readers);
    if (lane->writers || lane->a != lane->b) mill_wrong();
}

static void reader_out(struct lane *lane) {
    if (lane->writers) mill_wrong();
    InterlockedDecrement(&lane->readers);
}

static void enter_writer(struct lane *lane) {
    if (is_section(lane)) EnterCriticalSection(&lane->section);
    else xp_AcquireSRWLockExclusive(&lane->lock);
    writer_in(lane);
}

static void leave_writer(struct lane *lane) {
    writer_out(lane);
    if (is_section(lane)) LeaveCriticalSection(&lane->section);
    else xp_ReleaseSRWLockExclusive(&lane->lock);
}

static BOOL sleeps(struct hand *hand, struct lane *lane, DWORD ms, int kind) {
    BOOL woken;
    if (kind == 2) reader_out(lane);
    else writer_out(lane);
    hand->waits = ms == INFINITE ? kind : 0;
    if (is_section(lane)) woken = xp_SleepConditionVariableCS(kind == 1 ? &lane->more : &lane->turned, &lane->section, ms);
    else woken = xp_SleepConditionVariableSRW(kind == 1 ? &lane->more : &lane->turned, &lane->lock, ms, kind == 2 ? CONDITION_VARIABLE_LOCKMODE_SHARED : 0);
    if (!woken && (ms == INFINITE || GetLastError() != ERROR_TIMEOUT)) mill_wrong();
    hand->waits = 0;
    if (kind == 2) reader_in(lane);
    else writer_in(lane);
    InterlockedIncrement64(!woken ? &g_timed_out : ms == INFINITE ? &g_forever_woken : &g_timed_woken);
    return woken;
}

static void take_token(struct hand *hand, struct lane *lane, unsigned random) {
    const DWORD ms = random & 3 ? random >> 2 & 7 : INFINITE;
    int late = 0;
    enter_writer(lane);
    while (!lane->tokens && !g_draining && late < 3) late += !sleeps(hand, lane, ms, 1);
    if (lane->tokens) {
        lane->tokens--;
        lane->used++;
    }
    leave_writer(lane);
}

static void wait_for_turn(struct hand *hand, struct lane *lane, unsigned random) {
    const DWORD ms = random & 1 ? random >> 2 & 15 : INFINITE;
    BOOL woken = TRUE;
    if (is_section(lane)) {
        enter_writer(lane);
        hand->seen = lane->turn;
        while (lane->turn == hand->seen && !g_draining && woken) woken = sleeps(hand, lane, ms, 3);
        leave_writer(lane);
        return;
    }
    xp_AcquireSRWLockShared(&lane->lock);
    reader_in(lane);
    hand->seen = lane->turn;
    while (lane->turn == hand->seen && !g_draining && woken) woken = sleeps(hand, lane, ms, 2);
    reader_out(lane);
    xp_ReleaseSRWLockShared(&lane->lock);
}

static void one_action(struct hand *hand, struct lane *lane, int action, BOOL both, unsigned random) {
    switch (action) {
        case 0:
            enter_writer(lane);
            lane->a++;
            if (both) Sleep(0);
            lane->b++;
            leave_writer(lane);
            break;
        case 1:
            if (is_section(lane)) break;
            xp_AcquireSRWLockShared(&lane->lock);
            reader_in(lane);
            if (both) SwitchToThread();
            reader_out(lane);
            xp_ReleaseSRWLockShared(&lane->lock);
            break;
        case 2:
            if (is_section(lane)) break;
            if (both && xp_TryAcquireSRWLockExclusive(&lane->lock)) {
                InterlockedIncrement64(&g_tries_got);
                writer_in(lane);
                writer_out(lane);
                xp_ReleaseSRWLockExclusive(&lane->lock);
            } else if (!both && xp_TryAcquireSRWLockShared(&lane->lock)) {
                InterlockedIncrement64(&g_tries_got);
                reader_in(lane);
                reader_out(lane);
                xp_ReleaseSRWLockShared(&lane->lock);
            }
            break;
        case 3:
        case 4:
            enter_writer(lane);
            lane->tokens++;
            lane->made++;
            if (both) xp_WakeConditionVariable(&lane->more);
            leave_writer(lane);
            if (!both) xp_WakeConditionVariable(&lane->more);
            break;
        case 5:
            take_token(hand, lane, random);
            break;
        case 6:
            enter_writer(lane);
            lane->turn++;
            if (both) xp_WakeAllConditionVariable(&lane->turned);
            leave_writer(lane);
            if (!both) xp_WakeAllConditionVariable(&lane->turned);
            break;
        case 7:
            wait_for_turn(hand, lane, random);
            break;
    }
}

static DWORD WINAPI mill_hand(void *number) {
    const size_t me = (size_t)number;
    struct hand *hand = &g_hands[me];
    unsigned random = (unsigned)me * 2654435761u + 12345;
    if (me % 8 == 1) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    if (me % 8 == 2) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (;;) {
        InterlockedIncrement(&g_at_home);
        SetEvent(g_home);
        WaitForSingleObject(g_go, INFINITE);
        if (g_mill_over) return 0;
        while (!g_working && g_draining) Sleep(0);
        while (g_working) {
            const int action = (random = random * 1664525 + 1013904223) >> 28 & 7;
            hand->lane = &g_lanes[random >> 25 & 3];
            InterlockedIncrement64(&g_actions[action]);
            one_action(hand, hand->lane, action, random >> 27 & 1, random >> 8);
        }
    }
}

static int forgotten(void) {
    int i, found = 0;
    for (i = 0; i < MILL_THREADS; i++) {
        const struct hand *hand = &g_hands[i];
        const LONG waits = hand->waits;
        if (waits && (waits == 1 ? hand->lane->tokens > 0 : hand->lane->turn != hand->seen)) found++;
    }
    return found;
}

static void mill(int seconds) {
    static HANDLE threads[MILL_THREADS];
    const DWORD from = GetTickCount();
    char text[300];
    LONG64 actions = 0;
    int i, rounds = 0, lost = 0, stuck = 0, unclean = 0;
    g_go = CreateSemaphoreW(NULL, 0, MILL_THREADS, NULL);
    g_home = CreateEventW(NULL, FALSE, FALSE, NULL);
    InitializeCriticalSection(&g_lanes[SECTION_LANE].section);
    for (i = 0; i < MILL_THREADS; i++) threads[i] = CreateThread(NULL, 65536, mill_hand, (void *)(size_t)i, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    while (!lost && !stuck && !g_mill_broken) {
        DWORD since = GetTickCount();
        while (g_at_home != MILL_THREADS && GetTickCount() - since < STUCK_MS) WaitForSingleObject(g_home, 100);
        if (g_at_home != MILL_THREADS) {
            stuck = MILL_THREADS - g_at_home;
            break;
        }
        for (i = 0; i < LANES; i++) {
            const struct lane *lane = &g_lanes[i];
            unclean += lane->lock.Ptr || lane->more.Ptr || lane->turned.Ptr || lane->made != lane->used + lane->tokens || lane->a != lane->b || lane->writers || lane->readers;
        }
        if (unclean || GetTickCount() - from >= (DWORD)seconds * 1000) break;
        rounds++;
        g_at_home = 0;
        InterlockedExchange(&g_working, 1);
        InterlockedExchange(&g_draining, 0);
        ReleaseSemaphore(g_go, MILL_THREADS, NULL);
        Sleep(ROUND_MS);
        InterlockedExchange(&g_working, 0);
        since = GetTickCount();
        while ((lost = forgotten()) && GetTickCount() - since < STUCK_MS) Sleep(1);
        for (i = 0; i < LANES; i++) {
            enter_writer(&g_lanes[i]);
            InterlockedExchange(&g_draining, 1);
            leave_writer(&g_lanes[i]);
        }
        for (i = 0; i < LANES; i++) {
            xp_WakeAllConditionVariable(&g_lanes[i].more);
            xp_WakeAllConditionVariable(&g_lanes[i].turned);
        }
    }
    for (i = 0; i < 8; i++) actions += g_actions[i];
    snprintf(text, sizeof text, "%d threads for %lu s: %lld actions, %lld endless waits woken, %lld with a time limit woken, %lld timed out, %lld tries got it, %d rounds", MILL_THREADS,
             (GetTickCount() - from) / 1000, actions, g_forever_woken, g_timed_woken, g_timed_out, g_tries_got, rounds);
    check(!lost && !stuck && !unclean && !g_mill_broken, text);
    if (lost || stuck || unclean || g_mill_broken) printf("     %d forgotten, %d stuck, %d unclean, %ld wrong\n", lost, stuck, unclean, g_mill_broken);
    g_mill_over = 1;
    ReleaseSemaphore(g_go, MILL_THREADS, NULL);
    if (!stuck) WaitForMultipleObjects(MILL_THREADS, threads, TRUE, 10000);
}

#define REACHED L"Local\\xplocks-reached"
#define PASSED L"Local\\xplocks-passed"

static SRWLOCK g_orphan;
static int g_at_the_end;

static void tell(const WCHAR *name) {
    HANDLE event = OpenEventW(EVENT_MODIFY_STATE, FALSE, name);
    if (!event) return;
    SetEvent(event);
    CloseHandle(event);
}

static DWORD WINAPI holds_it(void *unused) {
    (void)unused;
    xp_AcquireSRWLockExclusive(&g_orphan);
    Sleep(INFINITE);
    return 0;
}

static DWORD WINAPI waits_for_it(void *unused) {
    (void)unused;
    xp_AcquireSRWLockExclusive(&g_orphan);
    return 0;
}

static void NTAPI at_the_end(void *module, DWORD reason, void *reserved) {
    (void)module; (void)reserved;
    if (reason != DLL_PROCESS_DETACH || !g_at_the_end) return;
    tell(REACHED);
    if (g_at_the_end == 1) xp_AcquireSRWLockExclusive(&g_orphan);
    if (g_at_the_end == 2) xp_ReleaseSRWLockExclusive(&g_orphan);
    tell(PASSED);
}

extern const IMAGE_TLS_DIRECTORY64 _tls_used;
__attribute__((used)) static const void *const g_thread_storage = &_tls_used;
__attribute__((section(".CRT$XLY"), used)) static const PIMAGE_TLS_CALLBACK g_at_the_end_at = at_the_end;

static void left_alone(const char *what) {
    if (!strcmp(what, "dead-owner")) {
        CreateThread(NULL, 0, holds_it, NULL, 0, NULL);
        g_at_the_end = 1;
    } else {
        xp_AcquireSRWLockExclusive(&g_orphan);
        CreateThread(NULL, 0, waits_for_it, NULL, 0, NULL);
        g_at_the_end = 2;
    }
    Sleep(300);
    ExitProcess(5);
}

static void ends_alone(const char *what, BOOL passes) {
    char path[MAX_PATH], line[MAX_PATH + 40], text[160];
    STARTUPINFOA start = {0};
    PROCESS_INFORMATION process;
    HANDLE reached = CreateEventW(NULL, FALSE, FALSE, REACHED), passed = CreateEventW(NULL, FALSE, FALSE, PASSED);
    DWORD code = 0, waited = WAIT_TIMEOUT;
    start.cb = sizeof start;
    GetModuleFileNameA(NULL, path, sizeof path);
    snprintf(line, sizeof line, "\"%s\" %s", path, what);
    if (CreateProcessA(NULL, line, NULL, NULL, FALSE, 0, NULL, NULL, &start, &process)) {
        waited = WaitForSingleObject(process.hProcess, 10000);
        if (waited == WAIT_TIMEOUT) TerminateProcess(process.hProcess, 99);
        GetExitCodeProcess(process.hProcess, &code);
    }
    snprintf(text, sizeof text, "a program ends with a lock left behind (%s): code %lx", what, code);
    check(waited != WAIT_TIMEOUT && !WaitForSingleObject(reached, 0) && (WaitForSingleObject(passed, 0) == WAIT_OBJECT_0) == passes && (code == 5 || (!passes && code == THREAD_IS_TERMINATING)), text);
    CloseHandle(reached);
    CloseHandle(passed);
}

static DWORD WINAPI takes_it(void *lock) {
    xp_AcquireSRWLockExclusive(lock);
    return 0;
}

static void one_event_for_all_modules(void) {
    static WCHAR name[] = L"\\KernelObjects\\CritSecOutOfMemoryEvent";
    static SRWLOCK lock;
    UNICODE_STRING text = {sizeof name - sizeof(WCHAR), sizeof name, name};
    OBJECT_ATTRIBUTES object;
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    HANDLE event = NULL, thread;
    LARGE_INTEGER second;
    LONG result = -1;
    second.QuadPart = -10000000;
    InitializeObjectAttributes(&object, &text, 0, NULL, NULL);
    xp_AcquireSRWLockExclusive(&lock);
    thread = CreateThread(NULL, 0, takes_it, &lock, 0, NULL);
    Sleep(200);
    lock.Ptr = NULL;
    if (((open_keyed_fn)(void *)GetProcAddress(ntdll, "NtOpenKeyedEvent"))(&event, 3, &object) >= 0)
        result = ((keyed_fn)(void *)GetProcAddress(ntdll, "NtReleaseKeyedEvent"))(event, &lock, FALSE, &second);
    check(!result && WaitForSingleObject(thread, 5000) == WAIT_OBJECT_0, "a thread that waits in one module is woken by another");
}

#define ONCES 20000
#define ONCE_THREADS 16
#define ONCE_RESULTS 0x5A387427C80E4FE2ull

static INIT_ONCE g_onces[ONCES];
static volatile LONG g_inside[ONCES], g_runs[ONCES], g_once_wrong, g_once_failed;

static BOOL CALLBACK start_it(PINIT_ONCE once, PVOID number, PVOID *context) {
    const size_t at = (size_t)number;
    static volatile LONG turns;
    const LONG turn = InterlockedIncrement(&turns);
    BOOL good = turn % 3 != 0;
    if (InterlockedIncrement(&g_inside[at]) != 1 || g_runs[at] || once != &g_onces[at]) InterlockedIncrement(&g_once_wrong);
    if (!(turn & 7)) Sleep(turn & 63 ? 0 : 1);
    if (good) {
        *context = (void *)((at + 1) << INIT_ONCE_CTX_RESERVED_BITS);
        g_runs[at]++;
    } else {
        InterlockedIncrement(&g_once_failed);
        SetLastError(ERROR_RETRY);
    }
    InterlockedDecrement(&g_inside[at]);
    return good;
}

static DWORD WINAPI starts_all(void *unused) {
    size_t i;
    (void)unused;
    for (i = 0; i < ONCES; i++) {
        void *context = NULL;
        BOOL pending = TRUE;
        while (!xp_InitOnceExecuteOnce(&g_onces[i], start_it, (void *)i, &context))
            if (GetLastError() != ERROR_RETRY) InterlockedIncrement(&g_once_wrong);
        if (context != (void *)((i + 1) << INIT_ONCE_CTX_RESERVED_BITS) || g_runs[i] != 1) InterlockedIncrement(&g_once_wrong);
        if (!xp_InitOnceBeginInitialize(&g_onces[i], INIT_ONCE_CHECK_ONLY, &pending, NULL) || pending) InterlockedIncrement(&g_once_wrong);
    }
    return 0;
}

static DWORD WINAPI starts_all_async(void *won_at) {
    size_t i;
    LONG won = 0;
    for (i = 0; i < ONCES; i++) {
        void *context = NULL, *mine = (void *)((size_t)(GetCurrentThreadId() + 1) << INIT_ONCE_CTX_RESERVED_BITS);
        BOOL pending = FALSE;
        if (!xp_InitOnceBeginInitialize(&g_onces[i], INIT_ONCE_ASYNC, &pending, &context)) InterlockedIncrement(&g_once_wrong);
        if (!pending) continue;
        if (xp_InitOnceComplete(&g_onces[i], INIT_ONCE_ASYNC, mine)) won++;
        else if (GetLastError() != ERROR_GEN_FAILURE) InterlockedIncrement(&g_once_wrong);
        if (!xp_InitOnceBeginInitialize(&g_onces[i], INIT_ONCE_CHECK_ONLY, &pending, &context) || pending || !context) InterlockedIncrement(&g_once_wrong);
    }
    InterlockedExchangeAdd(won_at, won);
    return 0;
}

typedef BOOL (WINAPI *begin_fn)(PINIT_ONCE, DWORD, PBOOL, LPVOID *);
typedef BOOL (WINAPI *complete_fn)(PINIT_ONCE, DWORD, LPVOID);

static unsigned long long mix(unsigned long long sum, unsigned long long value) { return (sum ^ value) * 1099511628211ull; }

static unsigned long long once_results(begin_fn begin, complete_fn complete) {
    static const ULONG_PTR states[] = {0, 1, 3, 0x1232, 2}, contexts[] = {0, 0x40, 0x41, 0x42, 0x43};
    unsigned long long sum = 14695981039346656037ull;
    DWORD flags;
    size_t s, c;
    for (s = 0; s < 5; s++) {
        for (flags = 0; flags < 16; flags++) {
            for (c = 0; c < 2; c++) {
                INIT_ONCE once = {(void *)states[s]};
                BOOL pending = 77;
                void *context = (void *)0x55;
                if (states[s] == 1 && !flags) continue;
                SetLastError(1234);
                sum = mix(sum, begin(&once, flags, &pending, c ? &context : NULL));
                sum = mix(mix(mix(mix(sum, GetLastError()), pending), (ULONG_PTR)context), (ULONG_PTR)once.Ptr);
            }
            for (c = 0; c < 5; c++) {
                INIT_ONCE once = {(void *)states[s]};
                SetLastError(1234);
                sum = mix(sum, complete(&once, flags, (void *)contexts[c]));
                sum = mix(mix(sum, GetLastError()), (ULONG_PTR)once.Ptr);
            }
        }
    }
    return sum;
}

static void once(void) {
    HANDLE threads[ONCE_THREADS];
    HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
    const begin_fn begin = (begin_fn)(void *)GetProcAddress(kernel32, "InitOnceBeginInitialize");
    const complete_fn complete = (complete_fn)(void *)GetProcAddress(kernel32, "InitOnceComplete");
    const unsigned long long own = once_results(xp_InitOnceBeginInitialize, xp_InitOnceComplete);
    char text[200];
    LONG won = 0;
    int i;
    snprintf(text, sizeof text, "InitOnce answers every flag in every state like %s (%llx)", begin ? "this Windows" : "Windows 11", own);
    check(own == ONCE_RESULTS && (!begin || own == once_results(begin, complete)), text);
    for (i = 0; i < ONCE_THREADS; i++) threads[i] = CreateThread(NULL, 0, starts_all, NULL, 0, NULL);
    i = WaitForMultipleObjects(ONCE_THREADS, threads, TRUE, 120000) != WAIT_TIMEOUT;
    snprintf(text, sizeof text, "%d threads start %d things once each, %ld starts failed and were tried again (%ld wrong)", ONCE_THREADS, ONCES, g_once_failed, g_once_wrong);
    check(i && !g_once_wrong, text);
    memset(g_onces, 0, sizeof g_onces);
    for (i = 0; i < ONCE_THREADS; i++) threads[i] = CreateThread(NULL, 0, starts_all_async, &won, 0, NULL);
    i = WaitForMultipleObjects(ONCE_THREADS, threads, TRUE, 120000) != WAIT_TIMEOUT;
    snprintf(text, sizeof text, "the same without waiting for each other: %ld of %d finished by one (%ld wrong)", won, ONCES, g_once_wrong);
    check(i && !g_once_wrong && won == ONCES, text);
}

static void ticks(void) {
    char text[160];
    const DWORD until = GetTickCount() + 1500;
    unsigned long long count = 0, wrong = 0, steps = 0, last = xp_GetTickCount64();
    while (GetTickCount() < until) {
        const DWORD before = GetTickCount();
        const ULONGLONG now = xp_GetTickCount64();
        const DWORD after = GetTickCount();
        count++;
        steps += now != last;
        wrong += now < last || (DWORD)now - before > after - before;
        last = now;
    }
    snprintf(text, sizeof text, "GetTickCount64 lies between two calls of GetTickCount (%llu times, %llu steps, %llu wrong)", count, steps, wrong);
    check(!wrong && steps > 50, text);
}

static SRWLOCK g_vista_lock;
static volatile LONG g_vista_wrong, g_vista_got, g_vista_writers, g_vista_readers;

static DWORD WINAPI on_windows_own_lock(void *seed_at) {
    unsigned random = (unsigned)(size_t)seed_at * 2654435761u + 1;
    int i;
    for (i = 0; i < 200000; i++) {
        const unsigned kind = (random = random * 1664525 + 1013904223) >> 29;
        if (kind < 2) {
            AcquireSRWLockExclusive(&g_vista_lock);
            if (InterlockedIncrement(&g_vista_writers) != 1 || g_vista_readers) InterlockedIncrement(&g_vista_wrong);
            InterlockedDecrement(&g_vista_writers);
            ReleaseSRWLockExclusive(&g_vista_lock);
        } else {
            if (kind > 4 && !vista_TryAcquireSRWLockShared(&g_vista_lock)) continue;
            if (kind <= 4) AcquireSRWLockShared(&g_vista_lock);
            else InterlockedIncrement(&g_vista_got);
            InterlockedIncrement(&g_vista_readers);
            if (g_vista_writers) InterlockedIncrement(&g_vista_wrong);
            InterlockedDecrement(&g_vista_readers);
            ReleaseSRWLockShared(&g_vista_lock);
        }
    }
    return 0;
}

static void windows_own_lock(void) {
    HANDLE threads[8];
    char text[160];
    int i;
    if (!GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "AcquireSRWLockShared")) return;
    for (i = 0; i < 8; i++) threads[i] = CreateThread(NULL, 0, on_windows_own_lock, (void *)(size_t)(i + 1), 0, NULL);
    i = WaitForMultipleObjects(8, threads, TRUE, 60000) != WAIT_TIMEOUT;
    snprintf(text, sizeof text, "the try for readers fits Windows' own lock (%ld got it, %ld wrong)", g_vista_got, g_vista_wrong);
    check(i && !g_vista_wrong && g_vista_got && !g_vista_lock.Ptr, text);
}

int main(int argc, char **argv) {
    HANDLE threads[THREADS];
    CONDITION_VARIABLE lonely = CONDITION_VARIABLE_INIT;
    SRWLOCK lock = SRWLOCK_INIT;
    DWORD before, waited;
    BOOL woken;
    int i;
    char text[160];
    if (argc == 3 && !strcmp(argv[1], "mill")) {
        mill(atoi(argv[2]));
        printf("%s\n", g_failed ? "FAILED" : "all passed");
        return g_failed != 0;
    }
    if (argc == 2) left_alone(argv[1]);
    for (i = 0; i < THREADS; i++) threads[i] = CreateThread(NULL, 0, mixed, (void *)(size_t)(i + 1), 0, NULL);
    Sleep(100);
    xp_AcquireSRWLockExclusive(&g_gate);
    g_open = 1;
    xp_ReleaseSRWLockExclusive(&g_gate);
    xp_WakeAllConditionVariable(&g_start);
    check(WaitForMultipleObjects(THREADS, threads, TRUE, 60000) != WAIT_TIMEOUT, "readers and writers all finish");
    snprintf(text, sizeof text, "never two writers, never a reader beside a writer (%ld broken, up to %ld readers at once, %ld of %ld tries got it)", g_broken, g_most_readers,
             g_got, g_tried);
    check(!g_broken && g_count == g_mirror, text);
    check(!g_lock.Ptr && !g_gate.Ptr && !g_start.Ptr, "the locks are empty afterwards");
    for (i = 0; i < THREADS; i++) CloseHandle(threads[i]);
    for (i = 0; i < 8; i++) threads[i] = CreateThread(NULL, 0, i & 1 ? receiver : sender, (void *)(size_t)(i / 2), 0, NULL);
    check(WaitForMultipleObjects(8, threads, TRUE, 60000) != WAIT_TIMEOUT, "four senders and four receivers all finish, half of them with short time limits");
    check(g_sent == g_received && !g_size, "everything sent was received once");
    check(!g_queue_lock.Ptr && !g_filled.Ptr && !g_emptied.Ptr, "nobody is left waiting");
    xp_AcquireSRWLockExclusive(&lock);
    before = GetTickCount();
    woken = xp_SleepConditionVariableSRW(&lonely, &lock, 200, 0);
    waited = GetTickCount() - before;
    snprintf(text, sizeof text, "a wait of 200 ms ends after %lu ms with ERROR_TIMEOUT", waited);
    check(!woken && GetLastError() == ERROR_TIMEOUT && waited >= 180 && waited < 400 && !lonely.Ptr, text);
    check(!xp_TryAcquireSRWLockExclusive(&lock), "a held lock can't be taken again");
    xp_ReleaseSRWLockExclusive(&lock);
    xp_AcquireSRWLockShared(&lock);
    check(!xp_TryAcquireSRWLockExclusive(&lock), "a lock held by a reader can't be taken by a writer");
    xp_ReleaseSRWLockShared(&lock);
    check(xp_TryAcquireSRWLockExclusive(&lock), "a free lock can");
    fairness(0);
    fairness(1);
    nobody_misses_a_wake();
    barrier();
    one_event_for_all_modules();
    ends_alone("dead-owner", FALSE);
    ends_alone("dead-waiter", TRUE);
    once();
    ticks();
    windows_own_lock();
    mill(5);
    printf("%s\n", g_failed ? "FAILED" : "all passed");
    return g_failed != 0;
}
