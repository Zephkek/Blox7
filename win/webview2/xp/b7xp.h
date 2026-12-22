#ifndef BLOX7_WEBVIEW2_XP_H_
#define BLOX7_WEBVIEW2_XP_H_

#undef _WIN32_WINNT
#undef WINVER
#define _WIN32_WINNT 0x0A00
#define WINVER 0x0A00
#include <windows.h>
#include <winternl.h>
#include <stddef.h>

extern IMAGE_DOS_HEADER __ImageBase;

#define SELF ((HMODULE)&__ImageBase)
#define SYSTEM(dll, name) ((__typeof__(&name))(void *)system_proc(L"" dll, #name))
#define NATIVE(type, name) ((type)(void *)system_proc(L"ntdll.dll", name))

FARPROC system_proc(const WCHAR *dll, const char *name);
BOOL refuse(DWORD error);
BOOL refuse_status(LONG status);
void storage_start(void);
void storage_enter_thread(void);
void storage_leave_thread(void);
void storage_for_new_modules(const void *caller);

#endif
