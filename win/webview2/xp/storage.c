#include "b7xp.h"

#include <intrin.h>

#define SLOTS 256
#define LATE_MODULES 64
#define TEB_STORAGE 0x58
#define TEB_PEB 0x60
#define PEB_LOADER 0x18
#define PEB_LOADER_LOCK 0x110
#define MODULE_IS_DLL 0x4
#define MODULE_STARTED 0x80000
#define LEAST_ALIGNMENT 16
#define SYSTEM_PROCESSES 5
#define THREAD_BASICS 0
#define STATUS_TOO_SMALL ((LONG)0xC0000004)

typedef struct {
    LIST_ENTRY load_order, memory_order, start_order;
    BYTE *base;
    void *entry_point;
    ULONG size;
    UNICODE_STRING path, name;
    ULONG flags;
    USHORT load_count, storage_index;
} Module;

typedef struct {
    ULONG length;
    BOOLEAN ready;
    void *session;
    LIST_ENTRY load_order;
} LoaderData;

typedef struct {
    BYTE *base;
    const IMAGE_TLS_DIRECTORY64 *storage;
    BOOL started;
} LateModule;

typedef struct Thread {
    void *slots[SLOTS];
    struct Thread *next, *previous;
} Thread;

typedef struct {
    LONG exit_status;
    BYTE *teb;
    HANDLE process, thread;
    ULONG_PTR affinity;
    LONG priority, base_priority;
} ThreadBasics;

typedef struct {
    LARGE_INTEGER kernel, user, created;
    ULONG waiting;
    void *start;
    HANDLE process, thread;
    LONG priority, base_priority;
    ULONG switches, state, reason;
} SystemThread;

typedef struct {
    ULONG next, threads;
    BYTE counters[0x48];
    HANDLE id;
    BYTE usage[0xA8];
    SystemThread thread[1];
} SystemProcess;

_Static_assert(offsetof(Module, storage_index) == 0x6E, "loader entry of NT 5.2 x64");
_Static_assert(offsetof(SystemProcess, id) == 0x50 && offsetof(SystemProcess, thread) == 0x100, "process list of NT 5.2 x64");
_Static_assert(sizeof(SystemThread) == 0x50, "thread list of NT 5.2 x64");

typedef LONG (NTAPI *QuerySystem)(int, void *, ULONG, ULONG *);
typedef LONG (NTAPI *QueryThread)(HANDLE, int, void *, ULONG, ULONG *);

static LateModule g_late[LATE_MODULES];
static ULONG g_late_count, g_first_slot;
static Thread g_threads = {.next = &g_threads, .previous = &g_threads};

static BYTE *peb(void) { return (BYTE *)__readgsqword(TEB_PEB); }

static BOOL loader_lock_is_ours(void) {
    const RTL_CRITICAL_SECTION *lock = *(RTL_CRITICAL_SECTION **)(peb() + PEB_LOADER_LOCK);
    return lock->OwningThread == (HANDLE)(ULONG_PTR)GetCurrentThreadId();
}

static const IMAGE_NT_HEADERS64 *headers_of(const BYTE *base) {
    return (const IMAGE_NT_HEADERS64 *)(base + ((const IMAGE_DOS_HEADER *)base)->e_lfanew);
}

static const IMAGE_TLS_DIRECTORY64 *storage_of(BYTE *base) {
    const IMAGE_OPTIONAL_HEADER64 *header = &headers_of(base)->OptionalHeader;
    const DWORD at = header->DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS].VirtualAddress;
    return header->Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC && at ? (const IMAGE_TLS_DIRECTORY64 *)(base + at) : NULL;
}

static SIZE_T alignment_of(const IMAGE_TLS_DIRECTORY64 *storage) {
    const ULONG code = (storage->Characteristics >> 20) & 15;
    const SIZE_T asked = code ? (SIZE_T)1 << (code - 1) : 0;
    return asked > LEAST_ALIGNMENT ? asked : LEAST_ALIGNMENT;
}

static void *make_values(const IMAGE_TLS_DIRECTORY64 *storage) {
    const SIZE_T size = storage->EndAddressOfRawData - storage->StartAddressOfRawData;
    const SIZE_T alignment = alignment_of(storage);
    BYTE *block = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(void *) + alignment + size + storage->SizeOfZeroFill);
    void **values;
    if (!block) return NULL;
    values = (void **)(((ULONG_PTR)block + sizeof(void *) + alignment - 1) & ~(ULONG_PTR)(alignment - 1));
    values[-1] = block;
    memcpy(values, (const void *)storage->StartAddressOfRawData, size);
    return values;
}

static void drop_values(void **values) {
    if (values) HeapFree(GetProcessHeap(), 0, values[-1]);
}

static Thread *add_thread(void **windows_slots) {
    const SIZE_T size = windows_slots ? HeapSize(GetProcessHeap(), 0, windows_slots) : 0;
    Thread *thread;
    ULONG i;
    if (size > sizeof thread->slots) return NULL;
    thread = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *thread);
    if (!thread) return NULL;
    memcpy(thread->slots, windows_slots, size);
    if (size / sizeof(void *) > g_first_slot) g_first_slot = (ULONG)(size / sizeof(void *));
    for (i = 0; i < g_late_count; i++) thread->slots[g_first_slot + i] = make_values(g_late[i].storage);
    thread->next = &g_threads;
    thread->previous = g_threads.previous;
    thread->previous->next = thread;
    g_threads.previous = thread;
    return thread;
}

void storage_enter_thread(void) {
    void **windows_slots = (void **)__readgsqword(TEB_STORAGE);
    Thread *thread = add_thread(windows_slots);
    if (!thread) return;
    __writegsqword(TEB_STORAGE, (ULONG_PTR)thread->slots);
    if (windows_slots) HeapFree(GetProcessHeap(), 0, windows_slots);
}

void storage_leave_thread(void) {
    Thread *thread;
    ULONG i;
    for (thread = g_threads.next; thread != &g_threads; thread = thread->next)
        if (thread->slots == (void **)__readgsqword(TEB_STORAGE)) break;
    if (thread == &g_threads) return;
    for (i = 0; i < g_late_count; i++) {
        drop_values(thread->slots[g_first_slot + i]);
        thread->slots[g_first_slot + i] = NULL;
    }
    thread->next->previous = thread->previous;
    thread->previous->next = thread->next;
}

static void widen_other_thread(DWORD id) {
    const QueryThread query = NATIVE(QueryThread, "NtQueryInformationThread");
    HANDLE handle = OpenThread(THREAD_QUERY_INFORMATION, FALSE, id);
    ThreadBasics basics;
    if (!handle) return;
    if (query(handle, THREAD_BASICS, &basics, sizeof basics, NULL) >= 0 && basics.teb) {
        void **volatile *slots = (void **volatile *)(basics.teb + TEB_STORAGE);
        Thread *thread = *slots ? add_thread(*slots) : NULL;
        if (thread) *slots = thread->slots;
    }
    CloseHandle(handle);
}

static SystemProcess *list_processes(void) {
    const QuerySystem query = NATIVE(QuerySystem, "NtQuerySystemInformation");
    ULONG size;
    for (size = 1 << 18; size < 1 << 26; size *= 2) {
        void *list = HeapAlloc(GetProcessHeap(), 0, size);
        LONG status;
        if (!list) return NULL;
        status = query(SYSTEM_PROCESSES, list, size, NULL);
        if (status >= 0) return list;
        HeapFree(GetProcessHeap(), 0, list);
        if (status != STATUS_TOO_SMALL) return NULL;
    }
    return NULL;
}

void storage_start(void) {
    SystemProcess *list, *process;
    ULONG i;
    storage_enter_thread();
    list = process = list_processes();
    if (!list) return;
    while (process->id != (HANDLE)(ULONG_PTR)GetCurrentProcessId() && process->next)
        process = (SystemProcess *)((BYTE *)process + process->next);
    if (process->id == (HANDLE)(ULONG_PTR)GetCurrentProcessId())
        for (i = 0; i < process->threads; i++)
            if ((DWORD)(ULONG_PTR)process->thread[i].thread != GetCurrentThreadId())
                widen_other_thread((DWORD)(ULONG_PTR)process->thread[i].thread);
    HeapFree(GetProcessHeap(), 0, list);
}

static void add_module(Module *module, const IMAGE_TLS_DIRECTORY64 *storage) {
    const ULONG slot = g_first_slot + g_late_count;
    Thread *thread;
    if (g_late_count == LATE_MODULES || slot >= SLOTS) return;
    for (thread = g_threads.next; thread != &g_threads; thread = thread->next) thread->slots[slot] = make_values(storage);
    g_late[g_late_count].base = module->base;
    g_late[g_late_count].storage = storage;
    g_late_count++;
    *(ULONG *)storage->AddressOfIndex = slot;
    module->storage_index = module->load_count = 0xFFFF;
}

static void start_module(LateModule *late) {
    const PIMAGE_TLS_CALLBACK *call = (const PIMAGE_TLS_CALLBACK *)late->storage->AddressOfCallBacks;
    late->started = TRUE;
    for (; call && *call; call++) (*call)(late->base, DLL_PROCESS_ATTACH, NULL);
}

void storage_for_new_modules(const void *caller) {
    LIST_ENTRY *first, *at;
    ULONG i;
    if (!loader_lock_is_ours()) return;
    first = &(*(LoaderData **)(peb() + PEB_LOADER))->load_order;
    for (at = first->Blink; at != first; at = at->Blink) {
        Module *module = (Module *)at;
        const IMAGE_TLS_DIRECTORY64 *storage;
        if (module->storage_index || !(module->flags & MODULE_IS_DLL) || (module->flags & MODULE_STARTED)) continue;
        storage = storage_of(module->base);
        if (storage) add_module(module, storage);
    }
    for (i = 0; i < g_late_count; i++) {
        const BYTE *base = g_late[i].base;
        if (!g_late[i].started && (const BYTE *)caller >= base &&
            (const BYTE *)caller < base + headers_of(base)->OptionalHeader.SizeOfImage)
            start_module(&g_late[i]);
    }
}
