#include "layer.h"
#include <objbase.h>

static const GUID g_threading_info = {0x000001ce, 0x0000, 0x0000, {0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

HRESULT WINAPI s7_CoGetApartmentType(APTTYPE *type, APTTYPEQUALIFIER *qualifier) {
    IComThreadingInfo *info = NULL;
    HRESULT hr;

    if (!type || !qualifier) return E_INVALIDARG;
    *type = APTTYPE_CURRENT;
    *qualifier = APTTYPEQUALIFIER_NONE;
    hr = CoGetObjectContext(&g_threading_info, (void **)&info);
    if (FAILED(hr)) return hr;
    hr = info->lpVtbl->GetCurrentApartmentType(info, type);
    info->lpVtbl->Release(info);
    return hr;
}
