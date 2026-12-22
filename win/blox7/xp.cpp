#include <windows.h>
#include <shlobj.h>

#include <string>
#include <vector>

#include "blox7.h"

namespace {

constexpr int kProcessImageFileName = 27;

struct CountedText {
  USHORT length, room;
  WCHAR* text;
};

LSTATUS WINAPI delete_tree(HKEY root, LPCWSTR path) {
  HKEY key = nullptr;
  LSTATUS status = RegOpenKeyExW(root, path, 0, KEY_READ | KEY_WRITE, &key);
  if (status != ERROR_SUCCESS) return status;
  wchar_t name[256];
  for (DWORD size = 256; status == ERROR_SUCCESS; size = 256) {
    status = RegEnumKeyExW(key, 0, name, &size, nullptr, nullptr, nullptr, nullptr);
    if (status == ERROR_SUCCESS) status = delete_tree(key, name);
  }
  RegCloseKey(key);
  if (status == ERROR_NO_MORE_ITEMS) status = path && *path ? RegDeleteKeyW(root, path) : ERROR_SUCCESS;
  return status;
}

LSTATUS WINAPI copy_tree(HKEY from, LPCWSTR path, HKEY to) {
  HKEY source = nullptr;
  LSTATUS status = RegOpenKeyExW(from, path, 0, KEY_READ, &source);
  if (status != ERROR_SUCCESS) return status;
  DWORD longest = 0;
  RegQueryInfoKeyW(source, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, &longest, nullptr, nullptr);
  std::vector<BYTE> data(longest + 2);
  std::vector<wchar_t> name(16384);
  for (DWORD i = 0; status == ERROR_SUCCESS; ++i) {
    DWORD type = 0, length = static_cast<DWORD>(name.size()), size = static_cast<DWORD>(data.size());
    status = RegEnumValueW(source, i, name.data(), &length, nullptr, &type, data.data(), &size);
    if (status == ERROR_SUCCESS) status = RegSetValueExW(to, name.data(), 0, type, data.data(), size);
  }
  if (status == ERROR_NO_MORE_ITEMS) status = ERROR_SUCCESS;
  for (DWORD i = 0; status == ERROR_SUCCESS; ++i) {
    DWORD length = 256;
    HKEY target = nullptr;
    status = RegEnumKeyExW(source, i, name.data(), &length, nullptr, nullptr, nullptr, nullptr);
    if (status == ERROR_SUCCESS) status = RegCreateKeyExW(to, name.data(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &target, nullptr);
    if (status == ERROR_SUCCESS) status = copy_tree(source, name.data(), target);
    if (target) RegCloseKey(target);
  }
  RegCloseKey(source);
  return status == ERROR_NO_MORE_ITEMS ? ERROR_SUCCESS : status;
}

LSTATUS WINAPI set_key_value(HKEY root, LPCWSTR path, LPCWSTR name, DWORD type, LPCVOID data, DWORD size) {
  HKEY key = nullptr;
  LSTATUS status = RegCreateKeyExW(root, path, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr);
  if (status != ERROR_SUCCESS) return status;
  status = RegSetValueExW(key, name, 0, type, static_cast<const BYTE*>(data), size);
  RegCloseKey(key);
  return status;
}

HRESULT WINAPI known_folder(REFKNOWNFOLDERID id, DWORD, HANDLE, PWSTR* path) {
  static const struct {
    KNOWNFOLDERID id;
    int folder;
  } folders[] = {{{0xB4BFCC3A, 0xDB2C, 0x424C, {0xB0, 0x29, 0x7F, 0xE9, 0x9A, 0x87, 0xC6, 0x41}}, CSIDL_DESKTOPDIRECTORY},
                 {{0x33E28130, 0x4E1E, 0x4676, {0x83, 0x5A, 0x98, 0x39, 0x5C, 0x3B, 0xC3, 0xBB}}, CSIDL_MYPICTURES},
                 {{0x18989B1D, 0x99B5, 0x455B, {0x84, 0x1C, 0xAB, 0x7C, 0x74, 0xE4, 0xDD, 0xFC}}, CSIDL_MYVIDEO}};
  using Allocate = LPVOID(WINAPI*)(SIZE_T);
  const auto allocate =
      reinterpret_cast<Allocate>(reinterpret_cast<void*>(GetProcAddress(blox7::system_library(L"ole32.dll"), "CoTaskMemAlloc")));
  *path = nullptr;
  for (const auto& folder : folders) {
    wchar_t found[MAX_PATH];
    if (!IsEqualGUID(folder.id, id)) continue;
    const HRESULT hr = SHGetFolderPathW(nullptr, folder.folder | CSIDL_FLAG_DONT_VERIFY, nullptr, SHGFP_TYPE_CURRENT, found);
    if (hr != S_OK) return FAILED(hr) ? hr : E_FAIL;
    const size_t size = (wcslen(found) + 1) * sizeof(wchar_t);
    *path = allocate ? static_cast<PWSTR>(allocate(size)) : nullptr;
    if (!*path) return E_OUTOFMEMORY;
    memcpy(*path, found, size);
    return S_OK;
  }
  return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
}

HRESULT WINAPI no_shell_item(PCWSTR, IBindCtx*, REFIID, void** out) {
  *out = nullptr;
  return HRESULT_FROM_WIN32(ERROR_CALL_NOT_IMPLEMENTED);
}

std::wstring on_a_drive(const std::wstring& path) {
  for (wchar_t letter[] = L"A:"; letter[0] <= L'Z'; ++letter[0]) {
    wchar_t device[MAX_PATH];
    if (!QueryDosDeviceW(letter, device, MAX_PATH)) continue;
    const size_t length = wcslen(device);
    if (_wcsnicmp(path.c_str(), device, length) == 0 && path[length] == L'\\') return letter + path.substr(length);
  }
  return path;
}

BOOL WINAPI process_image(HANDLE process, DWORD, LPWSTR out, PDWORD room) {
  using Query = LONG(NTAPI*)(HANDLE, int, void*, ULONG, ULONG*);
  static const auto query =
      reinterpret_cast<Query>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess")));
  alignas(CountedText) BYTE data[sizeof(CountedText) + 2 * 32768];
  const auto* name = reinterpret_cast<const CountedText*>(data);
  if (query(process, kProcessImageFileName, data, sizeof data, nullptr) < 0 || !name->length) {
    SetLastError(ERROR_ACCESS_DENIED);
    return FALSE;
  }
  std::wstring path = on_a_drive(std::wstring(name->text, name->length / sizeof(wchar_t)));
  std::vector<wchar_t> whole(32768);
  const DWORD length = GetLongPathNameW(path.c_str(), whole.data(), static_cast<DWORD>(whole.size()));
  if (length && length < whole.size()) path.assign(whole.data(), length);
  if (path.size() >= *room) {
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return FALSE;
  }
  wmemcpy(out, path.c_str(), path.size() + 1);
  *room = static_cast<DWORD>(path.size());
  return TRUE;
}

BOOL WINAPI no_attribute_list(LPPROC_THREAD_ATTRIBUTE_LIST, DWORD, DWORD, PSIZE_T size) {
  *size = 0;
  SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
  return FALSE;
}

BOOL WINAPI no_attribute(LPPROC_THREAD_ATTRIBUTE_LIST, DWORD, DWORD_PTR, PVOID, SIZE_T, PVOID, PSIZE_T) {
  SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
  return FALSE;
}

void WINAPI drop_attribute_list(LPPROC_THREAD_ATTRIBUTE_LIST) {}

template <class Call>
Call windows_or(const wchar_t* dll, const char* name, Call own) {
  const auto found = reinterpret_cast<Call>(reinterpret_cast<void*>(GetProcAddress(blox7::system_library(dll), name)));
  return found ? found : own;
}

}  // namespace

extern "C" {
constinit decltype(&QueryFullProcessImageNameW) __imp_QueryFullProcessImageNameW = [](HANDLE process, DWORD flags, LPWSTR out, PDWORD room) {
  return windows_or(L"kernel32.dll", "QueryFullProcessImageNameW", &process_image)(process, flags, out, room);
};

constinit decltype(&InitializeProcThreadAttributeList) __imp_InitializeProcThreadAttributeList =
    [](LPPROC_THREAD_ATTRIBUTE_LIST list, DWORD count, DWORD flags, PSIZE_T size) {
      return windows_or(L"kernel32.dll", "InitializeProcThreadAttributeList", &no_attribute_list)(list, count, flags, size);
    };

constinit decltype(&UpdateProcThreadAttribute) __imp_UpdateProcThreadAttribute =
    [](LPPROC_THREAD_ATTRIBUTE_LIST list, DWORD flags, DWORD_PTR which, PVOID value, SIZE_T size, PVOID before, PSIZE_T left) {
      return windows_or(L"kernel32.dll", "UpdateProcThreadAttribute", &no_attribute)(list, flags, which, value, size, before, left);
    };

constinit decltype(&DeleteProcThreadAttributeList) __imp_DeleteProcThreadAttributeList = [](LPPROC_THREAD_ATTRIBUTE_LIST list) {
  windows_or(L"kernel32.dll", "DeleteProcThreadAttributeList", &drop_attribute_list)(list);
};

constinit decltype(&RegDeleteTreeW) __imp_RegDeleteTreeW = [](HKEY root, LPCWSTR path) {
  return windows_or(L"advapi32.dll", "RegDeleteTreeW", &delete_tree)(root, path);
};

constinit decltype(&RegCopyTreeW) __imp_RegCopyTreeW = [](HKEY from, LPCWSTR path, HKEY to) {
  return windows_or(L"advapi32.dll", "RegCopyTreeW", &copy_tree)(from, path, to);
};

constinit decltype(&RegSetKeyValueW) __imp_RegSetKeyValueW = [](HKEY root, LPCWSTR path, LPCWSTR name, DWORD type, LPCVOID data, DWORD size) {
  return windows_or(L"advapi32.dll", "RegSetKeyValueW", &set_key_value)(root, path, name, type, data, size);
};

constinit decltype(&SHCreateItemFromParsingName) __imp_SHCreateItemFromParsingName = [](PCWSTR path, IBindCtx* context, REFIID id, void** out) {
  return windows_or(L"shell32.dll", "SHCreateItemFromParsingName", &no_shell_item)(path, context, id, out);
};

HRESULT STDAPICALLTYPE SHGetKnownFolderPath(REFKNOWNFOLDERID id, DWORD flags, HANDLE token, PWSTR* path) {
  return windows_or(L"shell32.dll", "SHGetKnownFolderPath", &known_folder)(id, flags, token, path);
}
}

namespace blox7 {

void keep_vista_frames() {
  auto* base = reinterpret_cast<BYTE*>(GetModuleHandleW(nullptr));
  auto* header = &reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew)->OptionalHeader;
  DWORD before = 0;
  if (os_info().xp() || !VirtualProtect(header, sizeof *header, PAGE_READWRITE, &before)) return;
  header->MajorSubsystemVersion = 6;
  header->MinorSubsystemVersion = 0;
  VirtualProtect(header, sizeof *header, before, &before);
}

bool start_with_only(HANDLE inherited, const wchar_t* exe, wchar_t* command, const wchar_t* folder, PROCESS_INFORMATION* process) {
  constexpr ULONG_PTR last = 1 << 24;
  DWORD left = 0;
  GetProcessHandleCount(GetCurrentProcess(), &left);
  for (ULONG_PTR value = 4; left && value < last; value += 4) {
    const HANDLE handle = reinterpret_cast<HANDLE>(value);
    DWORD flags = 0;
    if (!GetHandleInformation(handle, &flags)) continue;
    --left;
    if (handle != inherited && (flags & HANDLE_FLAG_INHERIT)) SetHandleInformation(handle, HANDLE_FLAG_INHERIT, 0);
  }
  STARTUPINFOW startup{};
  startup.cb = sizeof startup;
  startup.dwFlags = STARTF_FORCEOFFFEEDBACK;
  return CreateProcessW(exe, command, nullptr, nullptr, TRUE, 0, nullptr, folder, &startup, process) != FALSE;
}

}  // namespace blox7
