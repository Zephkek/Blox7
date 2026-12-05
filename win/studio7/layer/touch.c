#include "layer.h"

BOOL WINAPI s7_ChangeWindowMessageFilterEx(HWND window, UINT message, DWORD action, PCHANGEFILTERSTRUCT status) {
    if (!IsWindow(window)) {
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        return FALSE;
    }
    if (action > MSGFLT_DISALLOW || (status && status->cbSize != sizeof(*status))) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (status) status->ExtStatus = MSGFLTINFO_NONE;
    if (action == MSGFLT_ALLOW) return ChangeWindowMessageFilter(message, MSGFLT_ADD);
    return TRUE;
}

BOOL WINAPI s7_RegisterTouchWindow(HWND window, ULONG flags) {
    (void)window;
    (void)flags;
    SetLastError(ERROR_NOT_SUPPORTED);
    return FALSE;
}

BOOL WINAPI s7_UnregisterTouchWindow(HWND window) {
    (void)window;
    SetLastError(ERROR_NOT_SUPPORTED);
    return FALSE;
}

BOOL WINAPI s7_IsTouchWindow(HWND window, PULONG flags) {
    (void)window;
    if (flags) *flags = 0;
    return FALSE;
}

BOOL WINAPI s7_GetTouchInputInfo(HTOUCHINPUT input, UINT count, PTOUCHINPUT inputs, int size) {
    (void)input;
    (void)count;
    (void)inputs;
    (void)size;
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
}

BOOL WINAPI s7_CloseTouchInputHandle(HTOUCHINPUT input) {
    (void)input;
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
}
