#include "wv2adapt.h"

#include <cstdio>
#include <cstring>
#include <cwchar>

#include "wv2setup.h"

namespace {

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

}  // namespace

namespace wv2 {

void Digest::add(const char* text) { add(text, std::strlen(text) + 1); }

void Digest::add(const wchar_t* text) { add(text, (std::wcslen(text) + 1) * sizeof(wchar_t)); }

std::string Digest::text() const {
  unsigned char digest[br_sha256_SIZE];
  br_sha256_out(&hash_, digest);
  char text[2 * br_sha256_SIZE + 1];
  for (int i = 0; i < br_sha256_SIZE; ++i) std::snprintf(text + 2 * i, 3, "%02x", digest[i]);
  return text;
}

std::wstring in(const std::wstring& folder, const wchar_t* sub) {
  return *sub ? folder + L"\\" + sub : folder;
}

const BYTE* resource(const wchar_t* name, DWORD* size) {
  std::wstring id = name;
  for (wchar_t& c : id)
    if (c >= L'a' && c <= L'z') c = static_cast<wchar_t>(c - 32);
  HRSRC found = FindResourceW(nullptr, id.c_str(), MAKEINTRESOURCEW(10));
  HGLOBAL loaded = found != nullptr ? LoadResource(nullptr, found) : nullptr;
  *size = found != nullptr ? SizeofResource(nullptr, found) : 0;
  return loaded != nullptr ? static_cast<const BYTE*>(LockResource(loaded)) : nullptr;
}

int blocked(DWORD* win32) {
  *win32 = GetLastError();
  return *win32 == ERROR_DISK_FULL || *win32 == ERROR_HANDLE_DISK_FULL ? WV2_ERROR_DISK_SPACE : WV2_ERROR_BLOCKED_FILE;
}

int read_at(const std::wstring& path, unsigned offset, std::vector<char>* found, DWORD* win32) {
  HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    const DWORD error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return WV2_ERROR_MISMATCH;
    return blocked(win32);
  }
  OVERLAPPED at{};
  at.Offset = offset;
  DWORD done = 0;
  const DWORD size = static_cast<DWORD>(found->size());
  const bool read = ReadFile(file, found->data(), size, &done, &at) && done == size;
  CloseHandle(file);
  return read ? WV2_OK : WV2_ERROR_MISMATCH;
}

int write_at(const std::wstring& path, unsigned offset, const std::vector<char>& data, DWORD* win32) {
  HANDLE file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return blocked(win32);
  OVERLAPPED at{};
  at.Offset = offset;
  DWORD done = 0;
  const DWORD size = static_cast<DWORD>(data.size());
  const bool wrote = WriteFile(file, data.data(), size, &done, &at) && done == size && FlushFileBuffers(file);
  const int result = wrote ? WV2_OK : blocked(win32);
  CloseHandle(file);
  return result;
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

int put_file(const std::wstring& path, const BYTE* data, DWORD size, DWORD* win32) {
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

void remove_aside(const std::wstring& path) {
  const std::wstring dir = path.substr(0, path.rfind(L'\\') + 1);
  WIN32_FIND_DATAW found;
  HANDLE search = FindFirstFileW((path + L".old-*").c_str(), &found);
  if (search == INVALID_HANDLE_VALUE) return;
  do {
    DeleteFileW((dir + found.cFileName).c_str());
  } while (FindNextFileW(search, &found));
  FindClose(search);
}

std::string read_marker(const std::wstring& path) {
  HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                            nullptr);
  if (file == INVALID_HANDLE_VALUE) return {};
  char text[4 * br_sha256_SIZE] = {};
  DWORD got = 0;
  ReadFile(file, text, sizeof text, &got, nullptr);
  CloseHandle(file);
  return std::string(text, got);
}

int refresh(const wchar_t* marker, const std::string& digest, int (*adapt)(const wchar_t* folder, DWORD* win32)) {
  wchar_t folder[MAX_PATH];
  if (digest.empty() || !wv2_folder(folder, MAX_PATH)) return 0;
  const std::wstring path = std::wstring(folder) + L"\\" + marker;
  if (GetFileAttributesW((std::wstring(folder) + L"\\" + WV2_MARKER).c_str()) == INVALID_FILE_ATTRIBUTES ||
      !wv2_folder_usable(folder) || read_marker(path) == digest)
    return 0;
  HANDLE mutex = CreateMutexW(nullptr, FALSE, WV2_MUTEX);
  if (mutex == nullptr) return 0;
  const DWORD wait = WaitForSingleObject(mutex, 0);
  if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) {
    CloseHandle(mutex);
    return 0;
  }
  DWORD win32 = 0;
  const int result = read_marker(path) == digest ? WV2_OK : adapt(folder, &win32);
  ReleaseMutex(mutex);
  CloseHandle(mutex);
  return result == WV2_OK;
}

}  // namespace wv2

extern "C" int wv2_adapt(const wchar_t* folder, DWORD* win32) {
  return wv2_xp() ? wv2_xp_adapt(folder, win32) : wv2_vista() ? wv2_vista_adapt(folder, win32) : WV2_OK;
}

extern "C" int wv2_refresh(void) { return wv2_xp() ? wv2_xp_refresh() : wv2_vista_refresh(); }
