#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#include "xp.h"

#include <winternl.h>

#define ERROR_SEVERITY 0xC

typedef void (WINAPI *report_fn)(EXCEPTION_POINTERS *);
enum frames { ALL_WINDOWS, ENDS_IN_OURS, GOES_ON };

static report_fn g_report;

static BOOL in_image(DWORD64 at) {
    MEMORY_BASIC_INFORMATION m;
    return VirtualQuery((const void *)at, &m, sizeof m) && m.Type == MEM_IMAGE;
}

static BOOL on_stack(DWORD64 at) {
    const NT_TIB *tib = (const NT_TIB *)NtCurrentTeb();
    return at >= (DWORD64)tib->StackLimit && at < (DWORD64)tib->StackBase && !(at & 7);
}

static enum frames walk(EXCEPTION_POINTERS *e, BOOL ask) {
    CONTEXT at = *e->ContextRecord;
    BOOL first = TRUE;
    for (; on_stack(at.Rsp); first = FALSE) {
        const DWORD64 from = at.Rip;
        DWORD64 image, frame;
        void *data;
        RUNTIME_FUNCTION *function = RtlLookupFunctionEntry(from, &image, NULL);
        PEXCEPTION_ROUTINE handler;
        if (!function) {
            if (!first && !in_image(from)) return ENDS_IN_OURS;
            at.Rip = *(const DWORD64 *)at.Rsp;
            at.Rsp += sizeof(DWORD64);
            continue;
        }
        handler = RtlVirtualUnwind(UNW_FLAG_EHANDLER, image, from, function, &at, &data, &frame, NULL);
        if (!on_stack(frame)) break;
        if (handler && ask) {
            DISPATCHER_CONTEXT dispatch = {0};
            dispatch.ControlPc = from;
            dispatch.ImageBase = image;
            dispatch.FunctionEntry = function;
            dispatch.EstablisherFrame = frame;
            dispatch.ContextRecord = &at;
            dispatch.LanguageHandler = handler;
            dispatch.HandlerData = data;
            e->ExceptionRecord->ExceptionFlags &= EXCEPTION_NONCONTINUABLE;
            if (handler(e->ExceptionRecord, (void *)frame, e->ContextRecord, &dispatch) == ExceptionContinueExecution) return GOES_ON;
        }
    }
    return ALL_WINDOWS;
}

static LONG CALLBACK before_the_frames(EXCEPTION_POINTERS *e) {
    const DWORD code = e->ExceptionRecord->ExceptionCode;
    if (code >> 28 != ERROR_SEVERITY) return EXCEPTION_CONTINUE_SEARCH;
    if (code != EXCEPTION_STACK_OVERFLOW) {
        if (walk(e, FALSE) != ENDS_IN_OURS) return EXCEPTION_CONTINUE_SEARCH;
        if (walk(e, TRUE) == GOES_ON) return EXCEPTION_CONTINUE_EXECUTION;
    }
    g_report(e);
    return EXCEPTION_CONTINUE_SEARCH;
}

static LONG CALLBACK after_the_frames(EXCEPTION_POINTERS *e) {
    g_report(e);
    return EXCEPTION_EXECUTE_HANDLER;
}

void WINAPI xp_watch_crashes(void (WINAPI *report)(EXCEPTION_POINTERS *)) {
    g_report = report;
    SetErrorMode(SetErrorMode(SEM_FAILCRITICALERRORS) | SEM_NOGPFAULTERRORBOX);
    AddVectoredExceptionHandler(0, before_the_frames);
    SetUnhandledExceptionFilter(after_the_frames);
}
