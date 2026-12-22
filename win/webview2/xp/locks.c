#include "b7xp.h"

void WINAPI b7_InitializeSRWLock(PSRWLOCK lock) { lock->Ptr = NULL; }

void WINAPI b7_InitializeConditionVariable(PCONDITION_VARIABLE condition) { condition->Ptr = NULL; }

BOOL WINAPI b7_InitializeCriticalSectionEx(LPCRITICAL_SECTION section, DWORD spins, DWORD flags) {
    (void)flags;
    return InitializeCriticalSectionAndSpinCount(section, spins & 0xFFFFFF);
}

HANDLE WINAPI b7_CreateMutexExW(LPSECURITY_ATTRIBUTES security, LPCWSTR name, DWORD flags, DWORD access) {
    (void)access;
    return CreateMutexW(security, (flags & CREATE_MUTEX_INITIAL_OWNER) != 0, name);
}

HANDLE WINAPI b7_CreateEventExW(LPSECURITY_ATTRIBUTES security, LPCWSTR name, DWORD flags, DWORD access) {
    (void)access;
    return CreateEventW(security, (flags & CREATE_EVENT_MANUAL_RESET) != 0, (flags & CREATE_EVENT_INITIAL_SET) != 0, name);
}

HANDLE WINAPI b7_CreateSemaphoreExW(LPSECURITY_ATTRIBUTES security, LONG count, LONG most, LPCWSTR name, DWORD flags,
                                    DWORD access) {
    (void)flags;
    (void)access;
    return CreateSemaphoreW(security, count, most, name);
}
