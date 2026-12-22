#include "b7xp.h"

#define VISTA_PADDED_BORDER offsetof(NONCLIENTMETRICSW, iPaddedBorderWidth)
#define NO_COMPOSITION ((HRESULT)0x80263001)

BOOL WINAPI b7_SystemParametersInfoW(UINT action, UINT size, PVOID data, UINT flags) {
    NONCLIENTMETRICSW *metrics = data;
    BOOL done;
    if ((action != SPI_GETNONCLIENTMETRICS && action != SPI_SETNONCLIENTMETRICS) || !metrics || metrics->cbSize != sizeof *metrics)
        return SYSTEM("user32.dll", SystemParametersInfoW)(action, size, data, flags);
    metrics->cbSize = VISTA_PADDED_BORDER;
    done = SYSTEM("user32.dll", SystemParametersInfoW)(action, metrics->cbSize, metrics, flags);
    metrics->cbSize = sizeof *metrics;
    if (action == SPI_GETNONCLIENTMETRICS) metrics->iPaddedBorderWidth = 0;
    return done;
}

BOOL WINAPI b7_SetProcessDPIAware(void) { return TRUE; }

BOOL WINAPI b7_IsProcessDPIAware(void) { return TRUE; }

BOOL WINAPI b7_ChangeWindowMessageFilterEx(HWND window, UINT message, DWORD action, PCHANGEFILTERSTRUCT status) {
    (void)window;
    (void)message;
    (void)action;
    if (status) status->ExtStatus = MSGFLTINFO_NONE;
    return TRUE;
}

BOOL WINAPI b7_RegisterTouchWindow(HWND window, ULONG flags) {
    (void)window;
    (void)flags;
    return refuse(ERROR_NOT_SUPPORTED);
}

BOOL WINAPI b7_CloseTouchInputHandle(HTOUCHINPUT input) {
    (void)input;
    return refuse(ERROR_INVALID_HANDLE);
}

BOOL WINAPI b7_GetWindowDisplayAffinity(HWND window, DWORD *affinity) {
    if (!SYSTEM("user32.dll", IsWindow)(window)) return refuse(ERROR_INVALID_WINDOW_HANDLE);
    *affinity = WDA_NONE;
    return TRUE;
}

BOOL WINAPI b7_SetWindowDisplayAffinity(HWND window, DWORD affinity) {
    if (!SYSTEM("user32.dll", IsWindow)(window)) return refuse(ERROR_INVALID_WINDOW_HANDLE);
    return affinity == WDA_NONE || refuse(ERROR_NOT_SUPPORTED);
}

HPOWERNOTIFY WINAPI b7_RegisterPowerSettingNotification(HANDLE recipient, LPCGUID setting, DWORD flags) {
    (void)recipient;
    (void)setting;
    (void)flags;
    SetLastError(ERROR_NOT_SUPPORTED);
    return NULL;
}

BOOL WINAPI b7_UnregisterPowerSettingNotification(HPOWERNOTIFY handle) {
    (void)handle;
    return refuse(ERROR_INVALID_HANDLE);
}

LONG WINAPI b7_GetDisplayConfigBufferSizes(UINT32 flags, UINT32 *paths, UINT32 *modes) {
    (void)flags;
    *paths = *modes = 0;
    return ERROR_NOT_SUPPORTED;
}

LONG WINAPI b7_QueryDisplayConfig(UINT32 flags, UINT32 *paths, DISPLAYCONFIG_PATH_INFO *path, UINT32 *modes,
                                  DISPLAYCONFIG_MODE_INFO *mode, DISPLAYCONFIG_TOPOLOGY_ID *topology) {
    (void)path;
    (void)mode;
    (void)topology;
    return b7_GetDisplayConfigBufferSizes(flags, paths, modes);
}

LONG WINAPI b7_DisplayConfigGetDeviceInfo(DISPLAYCONFIG_DEVICE_INFO_HEADER *header) {
    (void)header;
    return ERROR_NOT_SUPPORTED;
}

HRESULT WINAPI b7_DwmIsCompositionEnabled(BOOL *enabled) {
    *enabled = FALSE;
    return S_OK;
}

BOOL WINAPI b7_DwmDefWindowProc(HWND window, UINT message, WPARAM wide, LPARAM long_, LRESULT *result) {
    (void)window;
    (void)message;
    (void)wide;
    (void)long_;
    *result = 0;
    return FALSE;
}

HRESULT WINAPI b7_no_composition(void) { return NO_COMPOSITION; }
