#ifndef BLOX7_WIN_BOOT_XP_H_
#define BLOX7_WIN_BOOT_XP_H_

#include <windows.h>

void WINAPI xp_AcquireSRWLockExclusive(PSRWLOCK lock);
void WINAPI xp_ReleaseSRWLockExclusive(PSRWLOCK lock);
void WINAPI xp_AcquireSRWLockShared(PSRWLOCK lock);
void WINAPI xp_ReleaseSRWLockShared(PSRWLOCK lock);
BOOLEAN WINAPI xp_TryAcquireSRWLockExclusive(PSRWLOCK lock);
BOOLEAN WINAPI xp_TryAcquireSRWLockShared(PSRWLOCK lock);
BOOL WINAPI xp_SleepConditionVariableSRW(PCONDITION_VARIABLE condition, PSRWLOCK lock, DWORD ms, ULONG flags);
BOOL WINAPI xp_SleepConditionVariableCS(PCONDITION_VARIABLE condition, PCRITICAL_SECTION section, DWORD ms);
void WINAPI xp_WakeConditionVariable(PCONDITION_VARIABLE condition);
void WINAPI xp_WakeAllConditionVariable(PCONDITION_VARIABLE condition);
BOOL WINAPI xp_InitOnceBeginInitialize(PINIT_ONCE once, DWORD flags, PBOOL pending, LPVOID *context);
BOOL WINAPI xp_InitOnceComplete(PINIT_ONCE once, DWORD flags, LPVOID context);
BOOL WINAPI xp_InitOnceExecuteOnce(PINIT_ONCE once, PINIT_ONCE_FN start, PVOID parameter, LPVOID *context);
ULONGLONG WINAPI xp_GetTickCount64(void);
void *xp_call(const char *name);
BOOL xp_loads(void);
HMODULE WINAPI xp_load(const WCHAR *path);
void WINAPI xp_watch_crashes(void (WINAPI *report)(EXCEPTION_POINTERS *));

typedef void (*xp_cpuid_fn)(unsigned leaf, unsigned part, unsigned out[4]);
struct xp_place { unsigned apic; int core_shift, package_shift; };
void xp_place_cpu(xp_cpuid_fn cpuid, struct xp_place *place);
BOOL WINAPI xp_GetLogicalProcessorInformation(PSYSTEM_LOGICAL_PROCESSOR_INFORMATION out, PDWORD length);
void *xp_instead(const char *name);

#endif
