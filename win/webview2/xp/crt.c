#include "b7xp.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CPP_EXCEPTION 0xE06D7363
#define RETURNS_WHOLE_LENGTH 2
#define FIRST_ROOM 32
#define ENDED_BY_BAD_ARGUMENT 0xC0000417
#define ENDED_BY_ITSELF 0xC0000409

typedef void (__cdecl *AtExit)(void);
typedef int (__cdecl *Initializer)(void);

typedef struct {
    AtExit *first, *last, *end;
} ExitTable;

int __cdecl _XcptFilter(unsigned long code, PEXCEPTION_POINTERS information);

void __cdecl b7__invalid_parameter_noinfo(void) { TerminateProcess(GetCurrentProcess(), ENDED_BY_BAD_ARGUMENT); }

void __cdecl b7__invalid_parameter_noinfo_noreturn(void) { TerminateProcess(GetCurrentProcess(), ENDED_BY_BAD_ARGUMENT); }

void __cdecl b7_terminate(void) { TerminateProcess(GetCurrentProcess(), ENDED_BY_ITSELF); }

int __cdecl b7__initterm_e(Initializer *from, Initializer *to) {
    int result = 0;
    for (; from < to && !result; from++)
        if (*from) result = (*from)();
    return result;
}

int __cdecl b7__seh_filter_dll(unsigned long code, PEXCEPTION_POINTERS information) {
    return code == CPP_EXCEPTION ? _XcptFilter(code, information) : EXCEPTION_CONTINUE_SEARCH;
}

int __cdecl b7__configure_narrow_argv(int mode) {
    (void)mode;
    return 0;
}

int __cdecl b7__initialize_narrow_environment(void) { return 0; }

int __cdecl b7__initialize_onexit_table(ExitTable *table) {
    if (!table) return -1;
    if (table->first == table->end) table->first = table->last = table->end = NULL;
    return 0;
}

int __cdecl b7__register_onexit_function(ExitTable *table, AtExit call) {
    if (!table) return -1;
    if (table->last == table->end) {
        const size_t count = (size_t)(table->last - table->first), room = count ? count * 2 : FIRST_ROOM;
        AtExit *more = realloc(table->first, room * sizeof *more);
        if (!more) return -1;
        table->first = more;
        table->last = more + count;
        table->end = more + room;
    }
    *table->last++ = call;
    return 0;
}

int __cdecl b7__execute_onexit_table(ExitTable *table) {
    if (!table) return -1;
    while (table->last != table->first) {
        const AtExit call = *--table->last;
        if (call) call();
    }
    free(table->first);
    table->first = table->last = table->end = NULL;
    return 0;
}

int __cdecl b7___stdio_common_vswprintf(unsigned __int64 options, wchar_t *out, size_t room, const wchar_t *format, void *locale,
                                        va_list values) {
    va_list again;
    int whole, count;
    (void)locale;
    va_copy(again, values);
    whole = _vscwprintf(format, again);
    va_end(again);
    if (!out || !room) return whole;
    count = _vsnwprintf(out, room, format, values);
    if (count >= 0 && (size_t)count < room) return count;
    out[room - 1] = 0;
    return options & RETURNS_WHOLE_LENGTH ? whole : -1;
}

int __cdecl b7___stdio_common_vswprintf_s(unsigned __int64 options, wchar_t *out, size_t room, const wchar_t *format, void *locale,
                                          va_list values) {
    int count;
    (void)options;
    (void)locale;
    if (!out || !room) return -1;
    count = _vsnwprintf(out, room, format, values);
    if (count >= 0 && (size_t)count < room) return count;
    out[0] = 0;
    return -1;
}

int __cdecl b7___stdio_common_vsnprintf_s(unsigned __int64 options, char *out, size_t room, size_t most, const char *format,
                                          void *locale, va_list values) {
    size_t limit;
    int count;
    (void)options;
    (void)locale;
    if (!out || !room) return -1;
    limit = most < room ? most : room - 1;
    count = _vsnprintf(out, limit, format, values);
    if (count < 0 || (size_t)count > limit) count = -1;
    out[count < 0 ? (int)limit : count] = 0;
    return count;
}

errno_t __cdecl b7_strcpy_s(char *to, size_t room, const char *from) {
    const size_t size = strlen(from) + 1;
    if (!to || !room) return EINVAL;
    if (size > room) {
        to[0] = 0;
        return ERANGE;
    }
    memcpy(to, from, size);
    return 0;
}
