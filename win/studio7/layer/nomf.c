#include "layer.h"

static HRESULT none(void **out) {
    if (out) *out = NULL;
    return E_NOTIMPL;
}

HRESULT WINAPI s7_MFStartup(ULONG version, DWORD flags) {
    (void)version;
    (void)flags;
    return E_NOTIMPL;
}

HRESULT WINAPI s7_MFShutdown(void) {
    return S_OK;
}

HRESULT WINAPI s7_MFTEnumEx(GUID category, UINT32 flags, const void *input, const void *output, void ***activates,
                            UINT32 *count) {
    (void)category;
    (void)flags;
    (void)input;
    (void)output;
    if (!activates || !count) return E_POINTER;
    *activates = NULL;
    *count = 0;
    return S_OK;
}

HRESULT WINAPI s7_MFCreateAttributes(void **attributes, UINT32 size) {
    (void)size;
    return none(attributes);
}

HRESULT WINAPI s7_MFCreateMediaType(void **type) {
    return none(type);
}

HRESULT WINAPI s7_MFCreateSample(void **sample) {
    return none(sample);
}

HRESULT WINAPI s7_MFCreateMemoryBuffer(DWORD length, void **buffer) {
    (void)length;
    return none(buffer);
}

HRESULT WINAPI s7_MFCreateAlignedMemoryBuffer(DWORD length, DWORD alignment, void **buffer) {
    (void)length;
    (void)alignment;
    return none(buffer);
}

HRESULT WINAPI s7_MFCreateDXGIDeviceManager(UINT *token, void **manager) {
    if (token) *token = 0;
    return none(manager);
}

HRESULT WINAPI s7_MFCreateDXGISurfaceBuffer(REFIID iid, void *surface, UINT index, BOOL bottom_up, void **buffer) {
    (void)iid;
    (void)surface;
    (void)index;
    (void)bottom_up;
    return none(buffer);
}

HRESULT WINAPI s7_MFCreateVideoSampleFromSurface(void *surface, void **sample) {
    (void)surface;
    return none(sample);
}
