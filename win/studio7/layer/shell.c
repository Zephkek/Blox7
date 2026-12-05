#include "layer.h"
#include <shellapi.h>

HRESULT WINAPI s7_Shell_NotifyIconGetRect(const NOTIFYICONIDENTIFIER *icon, RECT *rect) {
    (void)icon;
    (void)rect;
    return E_NOTIMPL;
}
