#define COBJMACROS
#include "b7xp.h"

#include <initguid.h>
#include <knownfolders.h>
#include <objbase.h>
#include <shlobj.h>
#include <shellapi.h>
#include <wchar.h>

#define HELP_CENTER L"\\pchealth\\helpctr\\binaries\\helpctr.exe"
#define NETWORK_DIAGNOSTICS L"-url hcp://system/netdiag/dglogs.htm"

typedef struct {
    const GUID *id;
    int folder;
    const WCHAR *below;
} Place;

static const Place g_places[] = {
    {&FOLDERID_LocalAppData, CSIDL_LOCAL_APPDATA, L""},
    {&FOLDERID_LocalAppDataLow, CSIDL_LOCAL_APPDATA, L""},
    {&FOLDERID_RoamingAppData, CSIDL_APPDATA, L""},
    {&FOLDERID_ProgramData, CSIDL_COMMON_APPDATA, L""},
    {&FOLDERID_Fonts, CSIDL_FONTS, L""},
    {&FOLDERID_Windows, CSIDL_WINDOWS, L""},
    {&FOLDERID_System, CSIDL_SYSTEM, L""},
    {&FOLDERID_ProgramFiles, CSIDL_PROGRAM_FILES, L""},
    {&FOLDERID_ProgramFilesX64, CSIDL_PROGRAM_FILES, L""},
    {&FOLDERID_ProgramFilesX86, CSIDL_PROGRAM_FILESX86, L""},
    {&FOLDERID_Desktop, CSIDL_DESKTOPDIRECTORY, L""},
    {&FOLDERID_PublicDesktop, CSIDL_COMMON_DESKTOPDIRECTORY, L""},
    {&FOLDERID_Documents, CSIDL_PERSONAL, L""},
    {&FOLDERID_Downloads, CSIDL_PERSONAL, L"\\Downloads"},
    {&FOLDERID_Pictures, CSIDL_MYPICTURES, L""},
    {&FOLDERID_Music, CSIDL_MYMUSIC, L""},
    {&FOLDERID_Videos, CSIDL_MYVIDEO, L""},
    {&FOLDERID_Profile, CSIDL_PROFILE, L""},
    {&FOLDERID_Programs, CSIDL_PROGRAMS, L""},
};

HRESULT WINAPI b7_SHGetKnownFolderPath(REFKNOWNFOLDERID id, DWORD flags, HANDLE token, PWSTR *out) {
    const int create = flags & KF_FLAG_CREATE ? CSIDL_FLAG_CREATE : 0;
    WCHAR path[MAX_PATH];
    size_t i;
    *out = NULL;
    for (i = 0; i < sizeof g_places / sizeof *g_places; i++) {
        const Place *place = &g_places[i];
        HRESULT hr;
        if (!IsEqualGUID(place->id, id)) continue;
        hr = SYSTEM("shell32.dll", SHGetFolderPathW)(NULL, place->folder | create, token, SHGFP_TYPE_CURRENT, path);
        if (hr != S_OK) return FAILED(hr) ? hr : HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
        if (wcslen(path) + wcslen(place->below) >= MAX_PATH) return HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE);
        wcscat(path, place->below);
        if (create && *place->below) CreateDirectoryW(path, NULL);
        *out = SYSTEM("ole32.dll", CoTaskMemAlloc)((wcslen(path) + 1) * sizeof(WCHAR));
        if (!*out) return E_OUTOFMEMORY;
        wcscpy(*out, path);
        return S_OK;
    }
    return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
}

HRESULT WINAPI b7_SHCreateItemFromIDList(PCIDLIST_ABSOLUTE list, REFIID id, void **out) {
    IShellItem *item = NULL;
    HRESULT hr;
    *out = NULL;
    hr = SYSTEM("shell32.dll", SHCreateShellItem)(NULL, NULL, (PCUITEMID_CHILD)list, &item);
    if (FAILED(hr)) return hr;
    hr = IShellItem_QueryInterface(item, id, out);
    IShellItem_Release(item);
    return hr;
}

HRESULT WINAPI b7_SHCreateItemFromParsingName(PCWSTR name, IBindCtx *context, REFIID id, void **out) {
    PIDLIST_ABSOLUTE list = NULL;
    HRESULT hr;
    *out = NULL;
    hr = SYSTEM("shell32.dll", SHParseDisplayName)(name, context, &list, 0, NULL);
    if (FAILED(hr)) return hr;
    hr = b7_SHCreateItemFromIDList(list, id, out);
    SYSTEM("ole32.dll", CoTaskMemFree)(list);
    return hr;
}

HRESULT WINAPI b7_CoGetApartmentType(APTTYPE *type, APTTYPEQUALIFIER *qualifier) {
    IComThreadingInfo *information = NULL;
    HRESULT hr;
    if (!type || !qualifier) return E_INVALIDARG;
    *type = APTTYPE_CURRENT;
    *qualifier = APTTYPEQUALIFIER_NONE;
    hr = SYSTEM("ole32.dll", CoGetObjectContext)(&IID_IComThreadingInfo, (void **)&information);
    if (FAILED(hr)) return hr;
    hr = IComThreadingInfo_GetCurrentApartmentType(information, type);
    IComThreadingInfo_Release(information);
    return hr;
}

DWORD WINAPI b7_GetFileVersionInfoSizeExW(DWORD flags, LPCWSTR file, LPDWORD handle) {
    (void)flags;
    return SYSTEM("version.dll", GetFileVersionInfoSizeW)(file, handle);
}

BOOL WINAPI b7_GetFileVersionInfoExW(DWORD flags, LPCWSTR file, DWORD handle, DWORD size, LPVOID data) {
    (void)flags;
    return SYSTEM("version.dll", GetFileVersionInfoW)(file, handle, size, data);
}

HRESULT WINAPI b7_NdfCreateWebIncident(LPCWSTR url, PVOID *incident) {
    (void)url;
    *incident = GetCurrentProcess();
    return S_OK;
}

HRESULT WINAPI b7_NdfExecuteDiagnosis(PVOID incident, HWND owner) {
    WCHAR program[MAX_PATH];
    const UINT length = GetSystemWindowsDirectoryW(program, MAX_PATH);
    INT_PTR started;
    (void)incident;
    if (!length || length + wcslen(HELP_CENTER) >= MAX_PATH) return E_FAIL;
    wcscat(program, HELP_CENTER);
    started = (INT_PTR)SYSTEM("shell32.dll", ShellExecuteW)(owner, L"open", program, NETWORK_DIAGNOSTICS, NULL, SW_SHOWNORMAL);
    return started > 32 ? S_OK : E_FAIL;
}

HRESULT WINAPI b7_NdfCloseIncident(PVOID incident) {
    (void)incident;
    return S_OK;
}
