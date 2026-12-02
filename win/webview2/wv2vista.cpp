#include "wv2setup.h"

#include <bearssl_hash.h>

#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

#include "wv2vista.h"

namespace {

bool exists(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }

std::wstring in(const std::wstring& folder, const wchar_t* sub) {
  return *sub ? folder + L"\\" + sub : folder;
}

const BYTE* shim_data(const wchar_t* name, DWORD* size) {
  std::wstring id = name;
  for (wchar_t& c : id)
    if (c >= L'a' && c <= L'z') c = static_cast<wchar_t>(c - 32);
  HRSRC found = FindResourceW(nullptr, id.c_str(), MAKEINTRESOURCEW(10));
  HGLOBAL loaded = found != nullptr ? LoadResource(nullptr, found) : nullptr;
  *size = found != nullptr ? SizeofResource(nullptr, found) : 0;
  return loaded != nullptr ? static_cast<const BYTE*>(LockResource(loaded)) : nullptr;
}

std::string stamp() {
  br_sha256_context hash;
  br_sha256_init(&hash);
  for (const wv2_vista_shim& shim : wv2_vista_shims) {
    DWORD size = 0;
    const BYTE* data = shim_data(shim.name, &size);
    if (data == nullptr || size == 0) return {};
    br_sha256_update(&hash, shim.folder, (std::wcslen(shim.folder) + 1) * sizeof(wchar_t));
    br_sha256_update(&hash, shim.name, (std::wcslen(shim.name) + 1) * sizeof(wchar_t));
    br_sha256_update(&hash, &size, sizeof size);
    br_sha256_update(&hash, data, size);
  }
  for (const wv2_vista_patch& patch : wv2_vista_patches) {
    br_sha256_update(&hash, patch.module, (std::wcslen(patch.module) + 1) * sizeof(wchar_t));
    br_sha256_update(&hash, &patch.offset, sizeof patch.offset);
    br_sha256_update(&hash, patch.from, std::strlen(patch.from) + 1);
    br_sha256_update(&hash, patch.to, std::strlen(patch.to) + 1);
  }
  unsigned char digest[br_sha256_SIZE];
  br_sha256_out(&hash, digest);
  char text[2 * br_sha256_SIZE + 1];
  for (int i = 0; i < br_sha256_SIZE; ++i) std::snprintf(text + 2 * i, 3, "%02x", digest[i]);
  return text;
}

std::string read_marker(const std::wstring& folder) {
  HANDLE file = CreateFileW((folder + L"\\" + WV2_VISTA_MARKER).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return {};
  char text[2 * br_sha256_SIZE + 1] = {};
  DWORD got = 0;
  ReadFile(file, text, 2 * br_sha256_SIZE, &got, nullptr);
  CloseHandle(file);
  return std::string(text, got);
}

int blocked(DWORD* win32) {
  *win32 = GetLastError();
  return *win32 == ERROR_DISK_FULL || *win32 == ERROR_HANDLE_DISK_FULL ? WV2_ERROR_DISK_SPACE : WV2_ERROR_BLOCKED_FILE;
}

int rename_import(const std::wstring& folder, const wv2_vista_patch& patch, DWORD* win32) {
  const DWORD size = static_cast<DWORD>(std::strlen(patch.from) + 1);
  std::vector<char> was(patch.from, patch.from + size), now(size, '\0'), found(size);
  std::memcpy(now.data(), patch.to, std::strlen(patch.to));
  const std::wstring path = in(folder, patch.module);
  HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    const DWORD error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return WV2_ERROR_MISMATCH;
    return blocked(win32);
  }
  OVERLAPPED at{};
  at.Offset = patch.offset;
  DWORD done = 0;
  const bool read = ReadFile(file, found.data(), size, &done, &at) && done == size;
  CloseHandle(file);
  if (read && found == now) return WV2_OK;
  if (!read || found != was) return WV2_ERROR_MISMATCH;
  file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                     FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return blocked(win32);
  const bool wrote = WriteFile(file, now.data(), size, &done, &at) && done == size && FlushFileBuffers(file);
  const int result = wrote ? WV2_OK : blocked(win32);
  CloseHandle(file);
  return result;
}

bool same_content(const std::wstring& path, const BYTE* data, DWORD size) {
  HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return false;
  bool same = false;
  if (GetFileSize(file, nullptr) == size) {
    std::vector<BYTE> have(size);
    DWORD got = 0;
    same = ReadFile(file, have.data(), size, &got, nullptr) && got == size && std::memcmp(have.data(), data, size) == 0;
  }
  CloseHandle(file);
  return same;
}

int write_file(const std::wstring& path, const void* data, DWORD size, DWORD* win32) {
  HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return blocked(win32);
  DWORD done = 0;
  const bool ok = WriteFile(file, data, size, &done, nullptr) && done == size && FlushFileBuffers(file);
  const int result = ok ? WV2_OK : blocked(win32);
  CloseHandle(file);
  if (!ok) DeleteFileW(path.c_str());
  return result;
}

int put_shim(const std::wstring& folder, const wv2_vista_shim& shim, DWORD* win32) {
  DWORD size = 0;
  const BYTE* data = shim_data(shim.name, &size);
  if (data == nullptr || size == 0) return WV2_ERROR_INTERNAL;
  const std::wstring path = in(folder, shim.folder) + L"\\" + shim.name;
  if (same_content(path, data, size)) return WV2_OK;
  const std::wstring fresh = path + L".new";
  if (const int wrote = write_file(fresh, data, size, win32); wrote != WV2_OK) return wrote;
  if (MoveFileExW(fresh.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return WV2_OK;
  wchar_t suffix[32];
  std::swprintf(suffix, 32, L".old-%lu-%llu", GetCurrentProcessId(), GetTickCount64());
  const std::wstring aside = path + suffix;
  if (MoveFileExW(path.c_str(), aside.c_str(), 0) && MoveFileExW(fresh.c_str(), path.c_str(), 0)) {
    DeleteFileW(aside.c_str());
    return WV2_OK;
  }
  const int result = blocked(win32);
  DeleteFileW(fresh.c_str());
  return result;
}

void remove_aside(const std::wstring& folder) {
  for (const wv2_vista_shim& shim : wv2_vista_shims) {
    const std::wstring dir = in(folder, shim.folder);
    WIN32_FIND_DATAW found;
    HANDLE search = FindFirstFileW((dir + L"\\" + shim.name + L".old-*").c_str(), &found);
    if (search == INVALID_HANDLE_VALUE) continue;
    do {
      DeleteFileW((dir + L"\\" + found.cFileName).c_str());
    } while (FindNextFileW(search, &found));
    FindClose(search);
  }
}

int adapt(const std::wstring& folder, const std::string& digest, DWORD* win32) {
  remove_aside(folder);
  for (const wv2_vista_patch& patch : wv2_vista_patches)
    if (const int result = rename_import(folder, patch, win32); result != WV2_OK) return result;
  for (const wv2_vista_shim& shim : wv2_vista_shims)
    if (const int result = put_shim(folder, shim, win32); result != WV2_OK) return result;
  return write_file(folder + L"\\" + WV2_VISTA_MARKER, digest.data(), static_cast<DWORD>(digest.size()), win32);
}

}  // namespace

extern "C" int wv2_vista_adapt(const wchar_t* folder, DWORD* win32) {
  *win32 = 0;
  const std::string digest = stamp();
  return digest.empty() ? WV2_ERROR_INTERNAL : adapt(folder, digest, win32);
}

extern "C" int wv2_vista_refresh(void) {
  wchar_t path[MAX_PATH];
  if (!wv2_vista() || !wv2_folder(path, MAX_PATH)) return 0;
  const std::wstring folder = path;
  if (!exists(folder + L"\\" + WV2_MARKER) || !wv2_folder_usable(folder.c_str())) return 0;
  const std::string digest = stamp();
  if (digest.empty() || read_marker(folder) == digest) return 0;
  HANDLE mutex = CreateMutexW(nullptr, FALSE, WV2_MUTEX);
  if (mutex == nullptr) return 0;
  const DWORD wait = WaitForSingleObject(mutex, 0);
  if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) {
    CloseHandle(mutex);
    return 0;
  }
  DWORD win32 = 0;
  const int result = read_marker(folder) == digest ? WV2_OK : adapt(folder, digest, &win32);
  ReleaseMutex(mutex);
  CloseHandle(mutex);
  return result == WV2_OK;
}
