#include <windows.h>
#include <objbase.h>
#include <shellapi.h>

#include <string>

#include "app.h"

namespace studio7 {

namespace {

constexpr wchar_t kAddCapability[] =
    L"/Online /Add-Capability /CapabilityName:Media.MediaFeaturePack~~~~0.0.1.0 /NoRestart /Quiet";

std::wstring system_file(const wchar_t* name) {
  wchar_t system[MAX_PATH];
  const UINT n = GetSystemDirectoryW(system, MAX_PATH);
  if (n == 0 || n >= MAX_PATH) return {};
  return std::wstring(system, n) + L"\\" + name;
}

bool present(const wchar_t* name) {
  const std::wstring path = system_file(name);
  return !path.empty() && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool n_edition() {
  wchar_t edition[64];
  DWORD size = sizeof edition;
  if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"EditionID", RRF_RT_REG_SZ,
                   nullptr, edition, &size) != ERROR_SUCCESS)
    return false;
  const size_t length = wcslen(edition);
  return length > 1 && edition[length - 1] == L'N';
}

}  // namespace

bool media_missing() { return !present(L"mfplat.dll") || !present(L"evr.dll"); }

bool media_installable() { return wv2_windows_major() >= 10 && n_edition() && present(L"dism.exe"); }

DWORD media_install(HWND owner) {
  const std::wstring dism = system_file(L"dism.exe");
  if (dism.empty()) return ERROR_FILE_NOT_FOUND;
  note("adding Windows' Media Feature Pack with DISM");
  using InitFn = HRESULT(WINAPI*)(void*, DWORD);
  using UninitFn = void(WINAPI*)();
  HMODULE ole = LoadLibraryW(L"ole32.dll");
  const auto init = ole ? reinterpret_cast<InitFn>(GetProcAddress(ole, "CoInitializeEx")) : nullptr;
  const auto uninit = ole ? reinterpret_cast<UninitFn>(GetProcAddress(ole, "CoUninitialize")) : nullptr;
  const HRESULT com = init ? init(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE) : E_FAIL;
  SHELLEXECUTEINFOW run{};
  run.cbSize = sizeof run;
  run.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
  run.hwnd = owner;
  run.lpVerb = L"runas";
  run.lpFile = dism.c_str();
  run.lpParameters = kAddCapability;
  run.nShow = SW_HIDE;
  DWORD code = ERROR_SUCCESS;
  if (!ShellExecuteExW(&run) || !run.hProcess) {
    code = GetLastError();
  } else {
    WaitForSingleObject(run.hProcess, INFINITE);
    if (!GetExitCodeProcess(run.hProcess, &code)) code = GetLastError();
    CloseHandle(run.hProcess);
  }
  if (SUCCEEDED(com) && uninit) uninit();
  note("DISM finished with code 0x%08lX, the media features are %s", static_cast<unsigned long>(code),
       media_missing() ? "still missing" : "here");
  return code;
}

}  // namespace studio7
