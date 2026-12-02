#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>
#include <thread>
#include <vector>

#include <bearssl_hash.h>

#include "../studio7/studio7.h"
#include "blox7.h"

namespace blox7 {

namespace {

constexpr char kPackage[] = "catalog.s.download.windowsupdate.com/msdownload/update/software/updt/2009/10/"
                            "windows6.0-kb971512-x64_0b329b985437c6c572529e5fd0042b9d54aeaa0c.msu";
constexpr ULONGLONG kPackageBytes = 9848595;
constexpr unsigned char kPackageDigest[br_sha256_SIZE] = {
    0x05, 0x12, 0x7e, 0x5c, 0xef, 0x08, 0x2b, 0xad, 0x20, 0xcf, 0xdb, 0x9e, 0x87, 0xeb, 0xe8, 0x9b,
    0x62, 0x85, 0xdb, 0xc0, 0xec, 0x43, 0xe7, 0xa6, 0xfb, 0x36, 0xa4, 0xb2, 0x94, 0xce, 0x07, 0x22};
constexpr DWORD kAlreadyInstalled = 0x00240006;
constexpr wchar_t kOffer[] =
    L"Blox7's window needs Direct2D, which Windows Vista gets from Microsoft's Platform Update (KB971512).\n\n"
    L"Download and install it now? Windows asks for permission, and for a restart at the end.";
constexpr wchar_t kRestart[] = L"Restart Windows to finish the Platform Update, then start Blox7 again.";

enum : int { kFetching, kFetched, kFailed };

struct Fetch {
  std::wstring file;
  HANDLE out = INVALID_HANDLE_VALUE;
  br_sha256_context hash;
  std::atomic<ULONGLONG> have{0};
  std::atomic<int> state{kFetching};
  char error[300] = "";
};

std::atomic<bool> g_stop{false};

BOOL keep(void* context, const BYTE* data, DWORD size) {
  Fetch& fetch = *static_cast<Fetch*>(context);
  DWORD wrote = 0;
  if (fetch.have + size > kPackageBytes || !WriteFile(fetch.out, data, size, &wrote, nullptr) || wrote != size) return FALSE;
  br_sha256_update(&fetch.hash, data, size);
  fetch.have += size;
  return TRUE;
}

bool fetch_from(Fetch& fetch, const char* scheme) {
  HttpResult result{};
  fetch.have = 0;
  br_sha256_init(&fetch.hash);
  fetch.out = CreateFileW(fetch.file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (fetch.out == INVALID_HANDLE_VALUE) {
    std::snprintf(fetch.error, sizeof fetch.error, "the file couldn't be written (code %lu)", GetLastError());
    return false;
  }
  const bool got = http_get((std::string(scheme) + kPackage).c_str(), keep, &fetch, 0, &result) != FALSE;
  CloseHandle(fetch.out);
  unsigned char digest[br_sha256_SIZE];
  br_sha256_out(&fetch.hash, digest);
  if (got && fetch.have == kPackageBytes && memcmp(digest, kPackageDigest, sizeof digest) == 0) return true;
  if (got) std::snprintf(fetch.error, sizeof fetch.error, "the download isn't Microsoft's file");
  else std::snprintf(fetch.error, sizeof fetch.error, "%s", result.error[0] ? result.error : "no answer");
  DeleteFileW(fetch.file.c_str());
  return false;
}

void fetch_package(Fetch* fetch) {
  const bool ok = fetch_from(*fetch, "https://") || (!g_stop && fetch_from(*fetch, "http://"));
  fetch->state = ok ? kFetched : kFailed;
}

HRESULT CALLBACK on_progress(HWND hwnd, UINT message, WPARAM wp, LPARAM, LONG_PTR context) {
  Fetch& fetch = *reinterpret_cast<Fetch*>(context);
  if (message == TDN_TIMER) {
    SendMessageW(hwnd, TDM_SET_PROGRESS_BAR_POS, static_cast<WPARAM>(fetch.have * 100 / kPackageBytes), 0);
    if (fetch.state != kFetching) PostMessageW(hwnd, TDM_CLICK_BUTTON, IDCANCEL, 0);
  } else if (message == TDN_BUTTON_CLICKED && wp == IDCANCEL && fetch.state == kFetching) {
    g_stop = true;
  }
  return S_OK;
}

void show_progress(Fetch& fetch) {
  using TaskDialogFn = HRESULT(WINAPI*)(const TASKDIALOGCONFIG*, int*, int*, BOOL*);
  HMODULE controls = LoadLibraryW(L"comctl32.dll");
  const auto dialog = controls ? reinterpret_cast<TaskDialogFn>(GetProcAddress(controls, "TaskDialogIndirect")) : nullptr;
  if (!dialog) return;
  TASKDIALOGCONFIG config{};
  config.cbSize = sizeof config;
  config.dwFlags = TDF_SHOW_PROGRESS_BAR | TDF_CALLBACK_TIMER | TDF_ALLOW_DIALOG_CANCELLATION;
  config.dwCommonButtons = TDCBF_CANCEL_BUTTON;
  config.pszWindowTitle = L"Blox7";
  config.pszMainInstruction = L"Downloading the Platform Update from Microsoft";
  config.pfCallback = on_progress;
  config.lpCallbackData = reinterpret_cast<LONG_PTR>(&fetch);
  dialog(&config, nullptr, nullptr, nullptr);
}

HANDLE hold_if_genuine(const std::wstring& file) {
  HANDLE held = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (held == INVALID_HANDLE_VALUE) return held;
  br_sha256_context hash;
  br_sha256_init(&hash);
  std::vector<BYTE> block(256 << 10);
  ULONGLONG total = 0;
  DWORD got = 0;
  while (ReadFile(held, block.data(), static_cast<DWORD>(block.size()), &got, nullptr) && got) {
    br_sha256_update(&hash, block.data(), got);
    total += got;
  }
  unsigned char digest[br_sha256_SIZE];
  br_sha256_out(&hash, digest);
  if (total == kPackageBytes && memcmp(digest, kPackageDigest, sizeof digest) == 0) return held;
  CloseHandle(held);
  return INVALID_HANDLE_VALUE;
}

DWORD install(const std::wstring& package) {
  wchar_t system[MAX_PATH];
  const UINT n = GetSystemDirectoryW(system, MAX_PATH);
  if (n == 0 || n >= MAX_PATH) return ERROR_PATH_NOT_FOUND;
  const HANDLE held = hold_if_genuine(package);
  if (held == INVALID_HANDLE_VALUE) return ERROR_INVALID_DATA;
  const std::wstring installer = std::wstring(system, n) + L"\\wusa.exe";
  const std::wstring arguments = L"\"" + package + L"\"";
  SHELLEXECUTEINFOW run{};
  run.cbSize = sizeof run;
  run.fMask = SEE_MASK_NOCLOSEPROCESS;
  run.lpFile = installer.c_str();
  run.lpParameters = arguments.c_str();
  run.nShow = SW_SHOWNORMAL;
  DWORD code = ERROR_SUCCESS;
  if (!ShellExecuteExW(&run) || !run.hProcess) {
    code = GetLastError();
  } else {
    WaitForSingleObject(run.hProcess, INFINITE);
    if (!GetExitCodeProcess(run.hProcess, &code)) code = GetLastError();
    CloseHandle(run.hProcess);
  }
  CloseHandle(held);
  return code;
}

}  // namespace

bool fetch_stopped() { return g_stop; }

bool offer_platform_update(bool (*ready)()) {
  if (MessageBoxW(nullptr, kOffer, L"Blox7", MB_YESNO | MB_ICONINFORMATION) != IDYES) return false;
  wchar_t temp[MAX_PATH];
  const DWORD n = GetTempPathW(MAX_PATH, temp);
  if (n == 0 || n >= MAX_PATH) return false;
  Fetch fetched;
  fetched.file = std::wstring(temp, n) + L"Windows6.0-KB971512-x64.msu";
  std::thread worker(fetch_package, &fetched);
  show_progress(fetched);
  worker.join();
  if (g_stop) {
    DeleteFileW(fetched.file.c_str());
    return false;
  }
  if (fetched.state != kFetched) {
    const std::wstring text = L"The Platform Update couldn't be downloaded: " + widen(fetched.error) + L".";
    MessageBoxW(nullptr, text.c_str(), L"Blox7", MB_ICONERROR);
    return false;
  }
  const DWORD code = install(fetched.file);
  DeleteFileW(fetched.file.c_str());
  if (code == ERROR_CANCELLED || code == static_cast<DWORD>(HRESULT_FROM_WIN32(ERROR_CANCELLED))) return false;
  if (code == ERROR_SUCCESS && ready()) return true;
  if (code == ERROR_SUCCESS || code == ERROR_SUCCESS_REBOOT_REQUIRED || code == kAlreadyInstalled) {
    MessageBoxW(nullptr, kRestart, L"Blox7", MB_ICONINFORMATION);
    return false;
  }
  wchar_t text[160];
  std::swprintf(text, 160, L"The Platform Update couldn't be installed (error 0x%08lX).", static_cast<unsigned long>(code));
  MessageBoxW(nullptr, text, L"Blox7", MB_ICONERROR);
  return false;
}

}  // namespace blox7
