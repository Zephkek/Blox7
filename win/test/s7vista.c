#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0601
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <shellapi.h>
#include <objbase.h>
#include <bcrypt.h>
#include <psapi.h>
#include <process.h>
#include <stdio.h>
#include <string.h>

#define IMP __declspec(dllimport)
IMP BOOL WINAPI ProcessPrng(PBYTE, SIZE_T);
IMP HRESULT WINAPI MFTEnumEx(GUID, UINT32, const void *, const void *, void ***, UINT32 *);
IMP void WINAPI RoFailFastWithErrorContext(HRESULT);

static int passed, failed;

static void check(int ok, const char *what, const char *format, ...) {
    va_list args;

    if (ok) passed++; else failed++;
    printf("%s %-34s ", ok ? "ok  " : "FAIL", what);
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
    printf("\n");
    fflush(stdout);
}

static FARPROC windows_has(const char *dll, const char *name) {
    HMODULE module = GetModuleHandleA(dll);

    if (!module) module = LoadLibraryA(dll);
    return module ? GetProcAddress(module, name) : NULL;
}

static int vista(void) {
    const volatile ULONG *nt = (const volatile ULONG *)0x7FFE026C;
    return nt[0] == 6 && nt[1] == 0;
}

static DWORD bits(ULONG_PTR value) {
    DWORD n = 0;

    for (; value; value &= value - 1) n++;
    return n;
}

static void *bound(const char *dll, const char *name) {
    BYTE *base = (BYTE *)GetModuleHandleW(NULL);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY *dir = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    IMAGE_IMPORT_DESCRIPTOR *d;

    for (d = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir->VirtualAddress); dir->VirtualAddress && d->Name; d++) {
        IMAGE_THUNK_DATA *names = (IMAGE_THUNK_DATA *)(base + d->OriginalFirstThunk);
        IMAGE_THUNK_DATA *slots = (IMAGE_THUNK_DATA *)(base + d->FirstThunk);

        if (_stricmp((const char *)(base + d->Name), dll)) continue;
        for (; names->u1.AddressOfData; names++, slots++)
            if (!IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal) &&
                !strcmp((const char *)((IMAGE_IMPORT_BY_NAME *)(base + names->u1.AddressOfData))->Name, name))
                return (void *)slots->u1.Function;
    }
    return NULL;
}

static void test_ours(void) {
    static const struct { const char *dll, *name; } items[] = {
        {"s7kernel.dll", "TryAcquireSRWLockExclusive"}, {"s7kernel.dll", "TryAcquireSRWLockShared"},
        {"s7kernel.dll", "GetActiveProcessorCount"}, {"s7kernel.dll", "GetCurrentProcessorNumberEx"},
        {"s7kernel.dll", "GetLogicalProcessorInformationEx"}, {"s7kernel.dll", "GetThreadGroupAffinity"},
        {"s7kernel.dll", "SetThreadGroupAffinity"}, {"s7kernel.dll", "FindFirstFileExW"}, {"s7kernel.dll", "FindFirstFileExA"},
        {"s7user.dll", "ChangeWindowMessageFilterEx"}, {"s7user.dll", "RegisterTouchWindow"},
        {"s7user.dll", "UnregisterTouchWindow"}, {"s7user.dll", "IsTouchWindow"}, {"s7user.dll", "GetTouchInputInfo"},
        {"s7user.dll", "CloseTouchInputHandle"}, {"s7shell.dll", "Shell_NotifyIconGetRect"},
        {"s7ole.dll", "CoGetApartmentType"}, {"s7bcp.dll", "ProcessPrng"},
        {"s7mf.dll", "MFTEnumEx"}, {"s7rt.dll", "RoFailFastWithErrorContext"},
    };
    int i, mine = 0;

    for (i = 0; i < (int)(sizeof(items) / sizeof(items[0])); i++) {
        HMODULE module = GetModuleHandleA(items[i].dll);
        void *theirs = module ? (void *)GetProcAddress(module, items[i].name) : NULL;

        if (theirs && theirs == bound(items[i].dll, items[i].name)) mine++;
        else printf("     %s!%s is not the one this test called\n", items[i].dll, items[i].name);
    }
    check(mine == (int)(sizeof(items) / sizeof(items[0])), "calls go to the vista layer", "%d of %d",
          mine, (int)(sizeof(items) / sizeof(items[0])));
}

static SRWLOCK g_lock = SRWLOCK_INIT;
static volatile LONG g_step;
static LONG g_guarded;

static unsigned __stdcall holder(void *arg) {
    (void)arg;
    AcquireSRWLockExclusive(&g_lock);
    InterlockedExchange(&g_step, 1);
    while (g_step != 2) Sleep(1);
    ReleaseSRWLockExclusive(&g_lock);
    return 0;
}

static unsigned __stdcall blocked(void *arg) {
    (void)arg;
    InterlockedExchange(&g_step, 3);
    AcquireSRWLockExclusive(&g_lock);
    ReleaseSRWLockExclusive(&g_lock);
    return 0;
}

static unsigned __stdcall hammer(void *arg) {
    int i;

    (void)arg;
    for (i = 0; i < 200000; i++) {
        if (i & 1) {
            while (!TryAcquireSRWLockExclusive(&g_lock)) YieldProcessor();
        } else {
            AcquireSRWLockExclusive(&g_lock);
        }
        g_guarded++;
        ReleaseSRWLockExclusive(&g_lock);
        if (i % 7 == 0 && TryAcquireSRWLockShared(&g_lock)) ReleaseSRWLockShared(&g_lock);
    }
    return 0;
}

static void test_locks(void) {
    typedef BOOLEAN(WINAPI * TryFn)(PSRWLOCK);
    TryFn native_x = (TryFn)(void *)windows_has("kernel32.dll", "TryAcquireSRWLockExclusive");
    TryFn native_s = (TryFn)(void *)windows_has("kernel32.dll", "TryAcquireSRWLockShared");
    SRWLOCK l = SRWLOCK_INIT;
    HANDLE threads[8];
    int a, b, c, d, e, i;

    a = TryAcquireSRWLockExclusive(&l);
    b = TryAcquireSRWLockExclusive(&l);
    c = TryAcquireSRWLockShared(&l);
    ReleaseSRWLockExclusive(&l);
    d = TryAcquireSRWLockShared(&l);
    e = TryAcquireSRWLockShared(&l);
    check(a && !b && !c && d && e, "try-lock: one thread", "exclusive %d then %d, shared while held %d, shared %d %d", a, b, c,
          d, e);
    a = TryAcquireSRWLockExclusive(&l);
    ReleaseSRWLockShared(&l);
    b = TryAcquireSRWLockExclusive(&l);
    ReleaseSRWLockShared(&l);
    c = TryAcquireSRWLockExclusive(&l);
    check(!a && !b && c && l.Ptr != NULL, "try-lock: shared owners counted", "exclusive with 2 readers %d, 1 reader %d, none %d",
          a, b, c);
    ReleaseSRWLockExclusive(&l);
    check(l.Ptr == NULL, "try-lock: word back to zero", "%p", l.Ptr);
    if (native_x && native_s && !vista()) {
        SRWLOCK m = SRWLOCK_INIT;
        int same = 1;

        same &= native_x(&m) == TRUE;
        same &= TryAcquireSRWLockExclusive(&m) == FALSE && native_x(&m) == FALSE;
        same &= TryAcquireSRWLockShared(&m) == FALSE && native_s(&m) == FALSE;
        ReleaseSRWLockExclusive(&m);
        same &= TryAcquireSRWLockShared(&m) == TRUE && native_s(&m) == TRUE;
        same &= TryAcquireSRWLockExclusive(&m) == FALSE && native_x(&m) == FALSE;
        ReleaseSRWLockShared(&m);
        ReleaseSRWLockShared(&m);
        same &= m.Ptr == NULL;
        check(same, "try-lock: same answers as windows", "every state agrees");
    }
    g_step = 0;
    threads[0] = (HANDLE)_beginthreadex(NULL, 0, holder, NULL, 0, NULL);
    while (g_step != 1) Sleep(1);
    a = TryAcquireSRWLockExclusive(&g_lock);
    b = TryAcquireSRWLockShared(&g_lock);
    threads[1] = (HANDLE)_beginthreadex(NULL, 0, blocked, NULL, 0, NULL);
    while (g_step != 3) Sleep(1);
    Sleep(50);
    c = TryAcquireSRWLockShared(&g_lock);
    InterlockedExchange(&g_step, 2);
    WaitForMultipleObjects(2, threads, TRUE, INFINITE);
    CloseHandle(threads[0]);
    CloseHandle(threads[1]);
    d = TryAcquireSRWLockExclusive(&g_lock);
    if (d) ReleaseSRWLockExclusive(&g_lock);
    check(!a && !b && !c && d, "try-lock: other thread holds it", "exclusive %d, shared %d, shared with a waiter %d, after %d", a,
          b, c, d);
    g_guarded = 0;
    for (i = 0; i < 8; i++) threads[i] = (HANDLE)_beginthreadex(NULL, 0, hammer, NULL, 0, NULL);
    WaitForMultipleObjects(8, threads, TRUE, INFINITE);
    for (i = 0; i < 8; i++) CloseHandle(threads[i]);
    check(g_guarded == 8 * 200000 && g_lock.Ptr == NULL, "try-lock: 8 threads mixed", "count %ld of %d", g_guarded, 8 * 200000);
}

static void test_processors(void) {
    typedef DWORD(WINAPI * CountFn)(WORD);
    CountFn native = (CountFn)(void *)windows_has("kernel32.dll", "GetActiveProcessorCount");
    SYSTEM_INFO info;
    DWORD_PTR process = 0, system = 0;
    DWORD all, zero, one, error, i, wrong = 0;
    PROCESSOR_NUMBER number;
    HANDLE self = GetCurrentThread();
    DWORD_PTR before;

    GetSystemInfo(&info);
    GetProcessAffinityMask(GetCurrentProcess(), &process, &system);
    all = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    zero = GetActiveProcessorCount(0);
    SetLastError(0);
    one = GetActiveProcessorCount(1);
    error = GetLastError();
    check(all == info.dwNumberOfProcessors && zero == all && all == bits(system) && !one && error == ERROR_INVALID_PARAMETER,
          "active processors", "%lu (windows says %lu), group 1 gives %lu error %lu", all, info.dwNumberOfProcessors, one, error);
    if (native && !vista())
        check(native(ALL_PROCESSOR_GROUPS) == all && native(0) == zero, "active processors: same as windows", "%lu and %lu",
              native(ALL_PROCESSOR_GROUPS), native(0));
    before = SetThreadAffinityMask(self, process & (~process + 1));
    for (i = 0; i < 64; i++) {
        if (!(process & ((DWORD_PTR)1 << i))) continue;
        SetThreadAffinityMask(self, (DWORD_PTR)1 << i);
        Sleep(0);
        memset(&number, 0xAA, sizeof(number));
        GetCurrentProcessorNumberEx(&number);
        if (number.Group || number.Number != i || number.Reserved) wrong++;
    }
    SetThreadAffinityMask(self, before);
    check(!wrong, "current processor number", "pinned to each of %lu processors, %lu wrong answers", all, wrong);
}

typedef struct {
    int relation;
    KAFFINITY mask;
    DWORD a, b, c, d, e;
} Record;

static int records(BOOL(WINAPI *query)(LOGICAL_PROCESSOR_RELATIONSHIP, PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, PDWORD),
                   LOGICAL_PROCESSOR_RELATIONSHIP wanted, Record *out, int room, int *sizes_ok) {
    DWORD length = 0, at = 0;
    BYTE *buffer;
    int n = 0;

    *sizes_ok = 0;
    if (query(wanted, NULL, &length) || GetLastError() != ERROR_INSUFFICIENT_BUFFER || !length) return -1;
    buffer = malloc(length);
    if (!buffer || !query(wanted, (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)buffer, &length)) {
        free(buffer);
        return -1;
    }
    *sizes_ok = 1;
    while (at < length && n < room) {
        PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX r = (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)(buffer + at);
        Record *x = &out[n];

        if (r->Size < 8 || at + r->Size > length) {
            *sizes_ok = 0;
            break;
        }
        if (r->Relationship > RelationGroup) {
            at += r->Size;
            continue;
        }
        memset(x, 0, sizeof(*x));
        n++;
        x->relation = r->Relationship;
        if (r->Relationship == RelationProcessorCore || r->Relationship == RelationProcessorPackage) {
            x->a = r->Processor.Flags & LTP_PC_SMT;
            x->b = r->Processor.GroupCount;
            x->mask = r->Processor.GroupMask[0].Mask;
            x->c = r->Processor.GroupMask[0].Group;
        } else if (r->Relationship == RelationNumaNode) {
            x->a = r->NumaNode.NodeNumber;
            x->mask = r->NumaNode.GroupMask.Mask;
        } else if (r->Relationship == RelationCache) {
            x->a = r->Cache.Level;
            x->b = r->Cache.Associativity;
            x->c = r->Cache.LineSize;
            x->d = r->Cache.CacheSize;
            x->e = r->Cache.Type;
            x->mask = r->Cache.GroupMask.Mask;
        } else if (r->Relationship == RelationGroup) {
            x->a = r->Group.ActiveGroupCount;
            x->b = r->Group.GroupInfo[0].ActiveProcessorCount;
            x->mask = r->Group.GroupInfo[0].ActiveProcessorMask;
        }
        at += r->Size;
    }
    free(buffer);
    return n;
}

static int same_records(const Record *a, int na, const Record *b, int nb) {
    int i, j, used[512] = {0};

    if (na != nb || na > 512) return 0;
    for (i = 0; i < na; i++) {
        for (j = 0; j < nb; j++)
            if (!used[j] && !memcmp(&a[i], &b[j], sizeof(Record))) break;
        if (j == nb) return 0;
        used[j] = 1;
    }
    return 1;
}

static void test_topology(void) {
    typedef BOOL(WINAPI * QueryFn)(LOGICAL_PROCESSOR_RELATIONSHIP, PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, PDWORD);
    static const struct { LOGICAL_PROCESSOR_RELATIONSHIP relation; const char *name; } kinds[] = {
        {RelationProcessorCore, "cores"}, {RelationNumaNode, "numa nodes"}, {RelationCache, "caches"},
        {RelationProcessorPackage, "packages"}, {RelationGroup, "groups"}, {RelationAll, "all"},
    };
    QueryFn native = (QueryFn)(void *)windows_has("kernel32.dll", "GetLogicalProcessorInformationEx");
    static Record ours[512], theirs[512];
    SYSTEM_LOGICAL_PROCESSOR_INFORMATION old[256];
    DWORD old_size = sizeof(old), cores = 0, i, length, error;
    KAFFINITY covered = 0;
    DWORD_PTR process = 0, system = 0;
    int k, n, m, sizes_ok, native_ok;

    GetProcessAffinityMask(GetCurrentProcess(), &process, &system);
    GetLogicalProcessorInformation(old, &old_size);
    for (i = 0; i < old_size / sizeof(old[0]); i++)
        if (old[i].Relationship == RelationProcessorCore) cores++;
    for (k = 0; k < (int)(sizeof(kinds) / sizeof(kinds[0])); k++) {
        n = records(GetLogicalProcessorInformationEx, kinds[k].relation, ours, 512, &sizes_ok);
        if (kinds[k].relation == RelationProcessorCore) {
            covered = 0;
            for (i = 0; i < (DWORD)n; i++) covered |= ours[i].mask;
            check(sizes_ok && n == (int)cores && covered == system, "topology: cores", "%d records (windows lists %lu), mask %llx",
                  n, cores, (unsigned long long)covered);
        } else if (kinds[k].relation == RelationGroup) {
            check(sizes_ok && n == 1 && ours[0].a == 1 && ours[0].mask == system && ours[0].b == bits(system), "topology: group",
                  "%d records, mask %llx", n, n > 0 ? (unsigned long long)ours[0].mask : 0ull);
        } else {
            char what[64];

            snprintf(what, sizeof(what), "topology: %s", kinds[k].name);
            check(sizes_ok && n > 0, what, "%d records", n);
        }
        if (native && !vista()) {
            m = records(native, kinds[k].relation, theirs, 512, &native_ok);
            check(native_ok && same_records(ours, n, theirs, m), "topology: same records as windows",
                  "%s: %d here, %d from windows", kinds[k].name, n, m);
        }
    }
    length = 0;
    SetLastError(0);
    k = GetLogicalProcessorInformationEx((LOGICAL_PROCESSOR_RELATIONSHIP)5, NULL, &length);
    error = GetLastError();
    check(!k && error == ERROR_INVALID_PARAMETER, "topology: unknown kind refused", "error %lu", error);
    length = 8;
    SetLastError(0);
    k = GetLogicalProcessorInformationEx(RelationAll, (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)old, &length);
    error = GetLastError();
    check(!k && error == ERROR_INSUFFICIENT_BUFFER && length > 8, "topology: small buffer", "error %lu, needs %lu bytes", error,
          length);
}

static void test_affinity(void) {
    GROUP_AFFINITY now, previous, wanted;
    DWORD_PTR process = 0, system = 0, lowest;
    HANDLE self = GetCurrentThread();
    int a, b, c, d;
    DWORD e1, e2;

    GetProcessAffinityMask(GetCurrentProcess(), &process, &system);
    lowest = process & (~process + 1);
    memset(&now, 0xAA, sizeof(now));
    a = GetThreadGroupAffinity(self, &now);
    check(a && now.Group == 0 && now.Mask == process && !now.Reserved[0] && !now.Reserved[1] && !now.Reserved[2],
          "thread affinity: read", "mask %llx (process %llx)", (unsigned long long)now.Mask, (unsigned long long)process);
    memset(&wanted, 0, sizeof(wanted));
    wanted.Mask = lowest;
    memset(&previous, 0xAA, sizeof(previous));
    b = SetThreadGroupAffinity(self, &wanted, &previous);
    GetThreadGroupAffinity(self, &now);
    check(b && previous.Mask == process && previous.Group == 0 && now.Mask == lowest, "thread affinity: set",
          "previous %llx, now %llx", (unsigned long long)previous.Mask, (unsigned long long)now.Mask);
    wanted.Mask = process;
    SetThreadGroupAffinity(self, &wanted, NULL);
    wanted.Group = 1;
    SetLastError(0);
    c = SetThreadGroupAffinity(self, &wanted, NULL);
    e1 = GetLastError();
    wanted.Group = 0;
    wanted.Reserved[1] = 1;
    SetLastError(0);
    d = SetThreadGroupAffinity(self, &wanted, NULL);
    e2 = GetLastError();
    GetThreadGroupAffinity(self, &now);
    check(!c && e1 == ERROR_INVALID_PARAMETER && !d && e2 == ERROR_INVALID_PARAMETER && now.Mask == process,
          "thread affinity: refuses bad input", "group 1 error %lu, reserved error %lu", e1, e2);
}

static int count_w(HANDLE found, WIN32_FIND_DATAW *data) {
    int n = 0;

    if (found == INVALID_HANDLE_VALUE) return 0;
    do n++;
    while (FindNextFileW(found, data));
    FindClose(found);
    return n;
}

static int count_a(HANDLE found, WIN32_FIND_DATAA *data) {
    int n = 0;

    if (found == INVALID_HANDLE_VALUE) return 0;
    do n++;
    while (FindNextFileA(found, data));
    FindClose(found);
    return n;
}

static void test_find(void) {
    typedef HANDLE(WINAPI * FindFn)(LPCWSTR, FINDEX_INFO_LEVELS, LPVOID, FINDEX_SEARCH_OPS, LPVOID, DWORD);
    FindFn native = (FindFn)(void *)windows_has("kernel32.dll", "FindFirstFileExW");
    WCHAR dir[MAX_PATH], path[MAX_PATH], pattern[MAX_PATH];
    char pattern_a[MAX_PATH];
    WIN32_FIND_DATAW data;
    WIN32_FIND_DATAA data_a;
    HANDLE found;
    DWORD error = 0;
    int i, plain, basic, ansi, native_basic = -1;

    GetTempPathW(MAX_PATH, dir);
    wcscat(dir, L"s7vista-find");
    CreateDirectoryW(dir, NULL);
    for (i = 0; i < 5; i++) {
        HANDLE f;

        swprintf(path, MAX_PATH, L"%ls\\file %d with a long name.txt", dir, i);
        f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    }
    swprintf(pattern, MAX_PATH, L"%ls\\*.txt", dir);
    plain = count_w(FindFirstFileW(pattern, &data), &data);
    basic = count_w(FindFirstFileExW(pattern, FindExInfoBasic, &data, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH),
                    &data);
    WideCharToMultiByte(CP_ACP, 0, pattern, -1, pattern_a, MAX_PATH, NULL, NULL);
    ansi = count_a(FindFirstFileExA(pattern_a, FindExInfoBasic, &data_a, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH),
                   &data_a);
    if (native) {
        found = native(pattern, FindExInfoBasic, &data, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
        error = found == INVALID_HANDLE_VALUE ? GetLastError() : 0;
        native_basic = found != INVALID_HANDLE_VALUE;
        if (found != INVALID_HANDLE_VALUE) FindClose(found);
    }
    check(plain == 5 && basic == 5 && ansi == 5, "find: basic info and large fetch", "%d %d %d of 5 (windows itself: %s, error %lu)",
          plain, basic, ansi, native_basic < 0 ? "not checked" : native_basic ? "works" : "refuses", error);
    {
        HANDLE again;
        DWORD native_error;

        found = FindFirstFileExW(pattern, FindExInfoBasic, &data, FindExSearchNameMatch, NULL, 0x80);
        error = found == INVALID_HANDLE_VALUE ? GetLastError() : 0;
        if (found != INVALID_HANDLE_VALUE) FindClose(found);
        again = native ? native(pattern, FindExInfoStandard, &data, FindExSearchNameMatch, NULL, 0x80) : INVALID_HANDLE_VALUE;
        native_error = again == INVALID_HANDLE_VALUE ? GetLastError() : 0;
        if (again != INVALID_HANDLE_VALUE) FindClose(again);
        check(native && (found == INVALID_HANDLE_VALUE) == (again == INVALID_HANDLE_VALUE) && error == native_error,
              "find: other flags passed on", "error %lu, windows itself %lu", error, native_error);
    }
    for (i = 0; i < 5; i++) {
        swprintf(path, MAX_PATH, L"%ls\\file %d with a long name.txt", dir, i);
        DeleteFileW(path);
    }
    RemoveDirectoryW(dir);
}

static void test_psapi(void) {
    typedef BOOL(WINAPI * MemoryFn)(HANDLE, PPROCESS_MEMORY_COUNTERS, DWORD);
    typedef BOOL(WINAPI * ModulesFn)(HANDLE, HMODULE *, DWORD, LPDWORD);
    typedef DWORD(WINAPI * FileFn)(HANDLE, HMODULE, LPWSTR, DWORD);
    typedef DWORD(WINAPI * ImageFn)(HANDLE, LPSTR, DWORD);
    HMODULE ours = GetModuleHandleW(L"s7kernel.dll");
    MemoryFn memory = (MemoryFn)(void *)GetProcAddress(ours, "K32GetProcessMemoryInfo");
    ModulesFn modules_of = (ModulesFn)(void *)GetProcAddress(ours, "K32EnumProcessModules");
    FileFn file_of = (FileFn)(void *)GetProcAddress(ours, "K32GetModuleFileNameExW");
    ImageFn image_of = (ImageFn)(void *)GetProcAddress(ours, "K32GetProcessImageFileNameA");
    PROCESS_MEMORY_COUNTERS counters;
    WCHAR name[MAX_PATH] = L"", self[MAX_PATH] = L"";
    char image[MAX_PATH] = "";
    HMODULE modules[256];
    DWORD needed = 0;
    BOOL a = FALSE, b = FALSE;

    if (!memory || !modules_of || !file_of || !image_of) {
        check(0, "K32 functions", "s7kernel.dll lacks one of them");
        return;
    }
    memset(&counters, 0, sizeof(counters));
    a = memory(GetCurrentProcess(), &counters, sizeof(counters));
    b = modules_of(GetCurrentProcess(), modules, sizeof(modules), &needed);
    file_of(GetCurrentProcess(), NULL, name, MAX_PATH);
    image_of(GetCurrentProcess(), image, MAX_PATH);
    GetModuleFileNameW(NULL, self, MAX_PATH);
    check(a && counters.cb == sizeof(counters) && counters.WorkingSetSize > 0 && b && needed >= 3 * sizeof(HMODULE) &&
              !_wcsicmp(name, self) && !strncmp(image, "\\Device\\", 8) && strstr(image, "s7vista.exe"),
          "K32 functions", "working set %llu KB, %lu modules, %s", (unsigned long long)counters.WorkingSetSize / 1024,
          (unsigned long)(needed / sizeof(HMODULE)), image);
}

static void test_user(void) {
    CHANGEFILTERSTRUCT status;
    HWND window = CreateWindowExW(0, L"STATIC", L"s7vista", WS_POPUP, 0, 0, 10, 10, NULL, NULL, NULL, NULL);
    ULONG flags = 7;
    int a, b, c, d, e, f, g, h;
    DWORD e1, e2, e3, e4, e5, e6;

    memset(&status, 0, sizeof(status));
    status.cbSize = sizeof(status);
    status.ExtStatus = 5;
    a = ChangeWindowMessageFilterEx(window, WM_COPYDATA, MSGFLT_ALLOW, &status);
    status.cbSize = 4;
    SetLastError(0);
    b = ChangeWindowMessageFilterEx(window, WM_COPYDATA, MSGFLT_ALLOW, &status);
    e1 = GetLastError();
    SetLastError(0);
    c = ChangeWindowMessageFilterEx(window, WM_COPYDATA, 9, NULL);
    e2 = GetLastError();
    check(a && status.ExtStatus == MSGFLTINFO_NONE && !b && e1 == ERROR_INVALID_PARAMETER && !c && e2 == ERROR_INVALID_PARAMETER,
          "message filter", "allow %d, bad size %d (error %lu), bad action %d (error %lu)", a, b, e1, c, e2);
    {
        typedef BOOL(WINAPI * FilterFn)(HWND, UINT, DWORD, PCHANGEFILTERSTRUCT);
        FilterFn native = (FilterFn)(void *)windows_has("user32.dll", "ChangeWindowMessageFilterEx");
        HWND gone = CreateWindowExW(0, L"STATIC", L"gone", WS_POPUP, 0, 0, 10, 10, NULL, NULL, NULL, NULL);
        DWORD ours_error, windows_error = ERROR_INVALID_WINDOW_HANDLE;
        BOOL ours_result, windows_result = FALSE;

        DestroyWindow(gone);
        SetLastError(0);
        ours_result = ChangeWindowMessageFilterEx(gone, WM_COPYDATA, MSGFLT_ALLOW, NULL);
        ours_error = GetLastError();
        if (native) {
            SetLastError(0);
            windows_result = native(gone, WM_COPYDATA, MSGFLT_ALLOW, NULL);
            windows_error = GetLastError();
        }
        check(!ours_result && ours_error == ERROR_INVALID_WINDOW_HANDLE && !windows_result && windows_error == ours_error,
              "message filter: closed window", "error %lu (windows: %s %lu)", ours_error, native ? "error" : "not checked",
              windows_error);
    }
    SetLastError(0);
    d = RegisterTouchWindow(window, 0);
    e3 = GetLastError();
    e = IsTouchWindow(window, &flags);
    SetLastError(0);
    f = UnregisterTouchWindow(window);
    e4 = GetLastError();
    SetLastError(0);
    g = GetTouchInputInfo((HTOUCHINPUT)window, 1, NULL, sizeof(TOUCHINPUT));
    e5 = GetLastError();
    SetLastError(0);
    h = CloseTouchInputHandle((HTOUCHINPUT)window);
    e6 = GetLastError();
    check(!d && e3 == ERROR_NOT_SUPPORTED && !e && !flags && !f && e4 == ERROR_NOT_SUPPORTED && !g && e5 == ERROR_INVALID_HANDLE && !h &&
              e6 == ERROR_INVALID_HANDLE,
          "touch: no touch screen", "register error %lu, unregister error %lu, input errors %lu %lu", e3, e4, e5, e6);
    DestroyWindow(window);
}

static APTTYPE g_type;
static HRESULT g_result;

static unsigned __stdcall apartment(void *arg) {
    APTTYPEQUALIFIER qualifier = (APTTYPEQUALIFIER)-5;

    if (arg) CoInitializeEx(NULL, (DWORD)(ULONG_PTR)arg == 1 ? COINIT_MULTITHREADED : COINIT_APARTMENTTHREADED);
    g_type = (APTTYPE)-5;
    g_result = CoGetApartmentType(&g_type, &qualifier);
    if (qualifier != APTTYPEQUALIFIER_NONE) g_result = E_UNEXPECTED;
    if (arg) CoUninitialize();
    return 0;
}

static void run_in_thread(ULONG_PTR how) {
    HANDLE thread = (HANDLE)_beginthreadex(NULL, 0, apartment, (void *)how, 0, NULL);

    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
}

static void test_misc(void) {
    NOTIFYICONIDENTIFIER icon;
    RECT rect = {1, 2, 3, 4};
    BYTE one[32] = {0}, zero[64] = {0}, buffer[64] = {0};
    void **activates = (void **)1;
    UINT32 count = 5;
    GUID category;
    NTSTATUS a = -1;
    HRESULT hr, hr2;
    APTTYPE mta, sta;
    HRESULT rm, rs, rn;
    typedef NTSTATUS(WINAPI * GenFn)(BCRYPT_ALG_HANDLE, PUCHAR, ULONG, ULONG);
    GenFn native = (GenFn)(void *)windows_has("bcrypt.dll", "BCryptGenRandom");

    memset(&category, 0, sizeof(category));
    memset(&icon, 0, sizeof(icon));
    icon.cbSize = sizeof(icon);
    hr = Shell_NotifyIconGetRect(&icon, &rect);
    check(hr == E_NOTIMPL && rect.left == 1 && rect.bottom == 4, "tray icon rectangle", "hr %08lx", (unsigned long)hr);
    run_in_thread(1);
    mta = g_type;
    rm = g_result;
    run_in_thread(2);
    sta = g_type;
    rs = g_result;
    run_in_thread(0);
    rn = g_result;
    check(rm == S_OK && mta == APTTYPE_MTA && rs == S_OK && (sta == APTTYPE_STA || sta == APTTYPE_MAINSTA) &&
              rn == CO_E_NOTINITIALIZED,
          "apartment type", "mta %d (%08lx), sta %d (%08lx), none %08lx", mta, (unsigned long)rm, sta, (unsigned long)rs,
          (unsigned long)rn);
    if (native) a = native(NULL, one, sizeof(one), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    check(a == 0 && memcmp(one, zero, sizeof(one)), "random: windows' system rng", "status %08lx", (unsigned long)a);
    check(ProcessPrng(buffer, sizeof(buffer)) && memcmp(buffer, zero, sizeof(buffer)), "random: ProcessPrng", "filled");
    hr = MFTEnumEx(category, 0, NULL, NULL, &activates, &count);
    hr2 = MFTEnumEx(category, 0, NULL, NULL, NULL, &count);
    check(hr == S_OK && !activates && !count && hr2 == E_POINTER, "media transforms", "hr %08lx, %u found, no list %08lx",
          (unsigned long)hr, count, (unsigned long)hr2);
}

static void unload_all(const WCHAR *name) {
    HMODULE module;

    while ((module = GetModuleHandleW(name)) != NULL)
        if (!FreeLibrary(module)) break;
}

static void unload_dep(void) {
    unload_all(L"EmbeddedBrowserWebView.dll");
    unload_all(L"s7depvalue.dll");
    unload_all(L"s7depdelay.dll");
    unload_all(L"b7vista.dll");
}

static void test_loader(void) {
    typedef HMODULE(WINAPI * AsLoaderFn)(LPCWSTR, DWORD);
    typedef HMODULE(WINAPI * PlainLoaderFn)(LPCWSTR);
    typedef int (*TwiceFn)(void);
    WCHAR here[MAX_PATH], loader_path[MAX_PATH], top[MAX_PATH], *slash;
    HMODULE loader, module;
    AsLoaderFn as_loader;
    PlainLoaderFn plain_loader;
    BOOL known = GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "AddDllDirectory") != NULL;
    DWORD error;
    int twice, beside, ok_ex, ok_plain, ok_flags;

    GetModuleFileNameW(NULL, here, MAX_PATH);
    slash = wcsrchr(here, L'\\');
    if (slash) slash[1] = 0;
    swprintf(loader_path, MAX_PATH, L"%lsWebView2Loader.dll", here);
    swprintf(top, MAX_PATH, L"%lsdep\\EmbeddedBrowserWebView.dll", here);
    loader = LoadLibraryW(loader_path);
    as_loader = loader ? (AsLoaderFn)(void *)GetProcAddress(loader, "s7_load_as_loader") : NULL;
    plain_loader = loader ? (PlainLoaderFn)(void *)GetProcAddress(loader, "s7_load_plain_as_loader") : NULL;
    if (!as_loader || !plain_loader) {
        check(0, "webview2 loader", "no WebView2Loader.dll test copy (error %lu)", GetLastError());
        return;
    }

    unload_dep();
    SetLastError(0);
    module = LoadLibraryExW(top, NULL, 0);
    error = GetLastError();
    if (module) FreeLibrary(module);
    unload_dep();
    check(!module && error == ERROR_MOD_NOT_FOUND, "webview2 loader: windows alone", "error %lu", error);

    SetLastError(0);
    module = as_loader(top, 0);
    error = GetLastError();
    twice = module && GetProcAddress(module, "s7_dep_twice") ? ((TwiceFn)(void *)GetProcAddress(module, "s7_dep_twice"))() : 0;
    beside = GetModuleHandleW(L"s7depdelay.dll") != NULL;
    unload_dep();
    ok_ex = module && twice == 14 && beside;
    check(ok_ex, "webview2 loader: LoadLibraryExW", "%s (error %lu), value %d, neighbour %s, %s", module ? "loaded" : "not loaded",
          error, twice, beside ? "loaded" : "not loaded", known ? "windows knows the search flags" : "windows lacks the search flags");

    SetLastError(0);
    module = plain_loader(top);
    error = GetLastError();
    twice = module && GetProcAddress(module, "s7_dep_twice") ? ((TwiceFn)(void *)GetProcAddress(module, "s7_dep_twice"))() : 0;
    beside = GetModuleHandleW(L"s7depdelay.dll") != NULL;
    unload_dep();
    ok_plain = module && twice == 14 && beside;
    check(ok_plain, "webview2 loader: LoadLibraryW", "%s (error %lu), value %d, neighbour %s", module ? "loaded" : "not loaded", error,
          twice, beside ? "loaded" : "not loaded");

    module = as_loader(top, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    twice = module && GetProcAddress(module, "s7_dep_twice") ? ((TwiceFn)(void *)GetProcAddress(module, "s7_dep_twice"))() : 0;
    unload_dep();
    ok_flags = module && twice == 14;
    check(ok_flags, "webview2 loader: dll folder flags", "%s, value %d", module ? "loaded" : "not loaded", twice);

    SetLastError(0);
    module = as_loader(top, LOAD_LIBRARY_SEARCH_SYSTEM32);
    error = GetLastError();
    unload_dep();
    check(!module && (known ? error == ERROR_MOD_NOT_FOUND : error == ERROR_INVALID_PARAMETER),
          "webview2 loader: system32 only stays strict", "error %lu", error);
    FreeLibrary(loader);
}

static void test_fail_fast(void) {
    char self[MAX_PATH], command[MAX_PATH + 32];
    STARTUPINFOA startup;
    PROCESS_INFORMATION process;
    DWORD code = 0, waited;

    GetModuleFileNameA(NULL, self, MAX_PATH);
    snprintf(command, sizeof(command), "\"%s\" --fail-fast", self);
    memset(&startup, 0, sizeof(startup));
    startup.cb = sizeof(startup);
    if (!CreateProcessA(self, command, NULL, NULL, FALSE, 0, NULL, NULL, &startup, &process)) {
        check(0, "fail fast", "could not start a child (error %lu)", GetLastError());
        return;
    }
    waited = WaitForSingleObject(process.hProcess, 15000);
    if (waited != WAIT_OBJECT_0) TerminateProcess(process.hProcess, 1);
    GetExitCodeProcess(process.hProcess, &code);
    check(waited == WAIT_OBJECT_0 && code == 0xC0000602, "fail fast", "child ended with 0x%lX", code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
}

int main(int argc, char **argv) {
    static const struct { const char *name; void (*run)(void); } tests[] = {
        {"ours", test_ours}, {"locks", test_locks}, {"processors", test_processors}, {"topology", test_topology},
        {"affinity", test_affinity}, {"find", test_find}, {"psapi", test_psapi}, {"user", test_user}, {"misc", test_misc},
        {"loader", test_loader}, {"failfast", test_fail_fast},
    };
    int i, j;

    if (argc == 2 && !strcmp(argv[1], "--fail-fast")) {
        RoFailFastWithErrorContext(E_FAIL);
        return 3;
    }
    printf("%s\n", vista() ? "windows vista" : "not windows vista: the vista layer against this windows");
    for (i = 0; i < (int)(sizeof(tests) / sizeof(tests[0])); i++) {
        int wanted = argc < 2;
        for (j = 1; j < argc; j++) wanted |= !strcmp(argv[j], tests[i].name);
        if (wanted) tests[i].run();
    }
    printf("passed %d failed %d\n", passed, failed);
    return failed ? 1 : 0;
}
