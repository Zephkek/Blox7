#include "blox7.h"

#include <cpuid.h>
#include <fdi.h>
#include <psapi.h>
#include <shlobj.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>

#include "../webview2/wv2setup.h"
#include "forced_flags.h"
#include "payload_id.h"

namespace blox7 {
namespace {

constexpr wchar_t kComplete[] = L".blox7-complete";
constexpr wchar_t kFileList[] = L".blox7-files";
constexpr wchar_t kRemoved[] = L"an antivirus removed part of Blox7, allow Blox7 in it and try again";
constexpr wchar_t kBlocked[] = L"an antivirus is blocking Blox7, allow Blox7 in it and try again";
constexpr wchar_t kInUse[] = L"a Blox7 file is still in use, close Roblox or restart Windows and try again";

std::wstring env(const wchar_t* name) {
  std::wstring value(32767, L'\0');
  const DWORD n = GetEnvironmentVariableW(name, value.data(), static_cast<DWORD>(value.size()));
  if (n == 0 || n >= value.size()) return {};
  value.resize(n);
  return value;
}

bool exists(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }

std::wstring parent_of(const std::wstring& path) {
  const size_t slash = path.find_last_of(L"\\/");
  return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

void make_dirs(const std::wstring& path) {
  for (size_t i = 3; i < path.size(); ++i)
    if (path[i] == L'\\') CreateDirectoryW(path.substr(0, i).c_str(), nullptr);
  CreateDirectoryW(path.c_str(), nullptr);
}

void remove_tree(const std::wstring& dir) {
  WIN32_FIND_DATAW found;
  HANDLE search = FindFirstFileW((dir + L"\\*").c_str(), &found);
  if (search != INVALID_HANDLE_VALUE) {
    do {
      const std::wstring name = found.cFileName;
      if (name == L"." || name == L"..") continue;
      const std::wstring path = dir + L"\\" + name;
      if (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
        remove_tree(path);
      } else {
        SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(path.c_str());
      }
    } while (FindNextFileW(search, &found));
    FindClose(search);
  }
  RemoveDirectoryW(dir.c_str());
}

std::wstring trim(std::wstring text) {
  auto blank = [](wchar_t c) { return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n' || c == 0xFEFF; };
  while (!text.empty() && blank(text.back())) text.pop_back();
  size_t start = 0;
  while (start < text.size() && blank(text[start])) ++start;
  return text.substr(start);
}

std::wstring without_elapsed(const std::wstring& line) {
  const auto digit = [&](size_t at) { return at < line.size() && line[at] >= L'0' && line[at] <= L'9'; };
  size_t at = 1;
  while (digit(at)) ++at;
  const bool stamped = !line.empty() && line[0] == L'+' && at > 1 && at + 5 < line.size() && line[at] == L'.' &&
                       digit(at + 1) && digit(at + 2) && digit(at + 3) && line[at + 4] == L's' && line[at + 5] == L' ';
  return stamped ? line.substr(at + 6) : line;
}

std::string read_file(const std::wstring& path, size_t limit) {
  HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, 0, nullptr);
  if (file == INVALID_HANDLE_VALUE) return {};
  std::string text;
  LARGE_INTEGER size{};
  if (GetFileSizeEx(file, &size) && size.QuadPart > 0) {
    const uint64_t total = static_cast<uint64_t>(size.QuadPart);
    const uint64_t start = total > limit ? total - limit : 0;
    LARGE_INTEGER at;
    at.QuadPart = static_cast<LONGLONG>(start);
    SetFilePointerEx(file, at, nullptr, FILE_BEGIN);
    text.resize(static_cast<size_t>(total - start));
    DWORD got = 0;
    if (!ReadFile(file, text.data(), static_cast<DWORD>(text.size()), &got, nullptr)) got = 0;
    text.resize(got);
  }
  CloseHandle(file);
  return text;
}

std::vector<std::wstring> lines_of(const std::wstring& text) {
  std::vector<std::wstring> lines;
  size_t pos = 0;
  while (pos < text.size()) {
    size_t end = text.find(L'\n', pos);
    if (end == std::wstring::npos) end = text.size();
    std::wstring line = text.substr(pos, end - pos);
    if (!line.empty() && line.back() == L'\r') line.pop_back();
    lines.push_back(std::move(line));
    pos = end + 1;
  }
  return lines;
}

std::wstring json_string(const std::string& json, const char* key) {
  const std::string needle = std::string("\"") + key + "\"";
  size_t at = json.find(needle);
  if (at == std::string::npos) return {};
  at = json.find(':', at + needle.size());
  if (at == std::string::npos) return {};
  at = json.find_first_not_of(" \t\r\n", at + 1);
  if (at == std::string::npos || json[at] != '"') return {};
  std::string value;
  for (size_t i = at + 1; i < json.size() && json[i] != '"'; ++i) {
    if (json[i] == '\\' && i + 1 < json.size()) {
      const char escaped = json[++i];
      value += escaped == 'n' ? '\n' : escaped == 't' ? '\t' : escaped;
    } else {
      value += json[i];
    }
  }
  return widen(value);
}

uint64_t json_count(const std::string& json, const char* key) {
  const std::string needle = std::string("\"") + key + "\"";
  const size_t at = json.find(needle);
  const size_t colon = at == std::string::npos ? at : json.find(':', at + needle.size());
  return colon == std::string::npos ? 0 : std::strtoull(json.c_str() + colon + 1, nullptr, 10);
}

std::wstring blox7_dir(const Paths& paths, const wchar_t* tail) { return paths.data + L"\\root\\" + tail; }

bool same_size(const std::wstring& a, const std::wstring& b) {
  WIN32_FILE_ATTRIBUTE_DATA x, y;
  return GetFileAttributesExW(a.c_str(), GetFileExInfoStandard, &x) &&
         GetFileAttributesExW(b.c_str(), GetFileExInfoStandard, &y) && x.nFileSizeLow == y.nFileSizeLow &&
         x.nFileSizeHigh == y.nFileSizeHigh;
}

void copy_tree(const std::wstring& from, const std::wstring& to, const std::wstring& keep) {
  WIN32_FIND_DATAW found;
  HANDLE search = FindFirstFileW((from + L"\\*").c_str(), &found);
  if (search == INVALID_HANDLE_VALUE) return;
  make_dirs(to);
  do {
    const std::wstring name = found.cFileName;
    if (name == L"." || name == L"..") continue;
    const std::wstring source = from + L"\\" + name, target = to + L"\\" + name;
    if (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
      copy_tree(source, target, keep);
    else if (!same_size(source, target))
      CopyFileW(source.c_str(), target.c_str(), target == keep);
  } while (FindNextFileW(search, &found));
  FindClose(search);
}

struct Stream {
  const uint8_t* data = nullptr;
  size_t size = 0;
  size_t pos = 0;
  HANDLE file = INVALID_HANDLE_VALUE;
  std::wstring name;
  std::vector<uint8_t> pending;
};

struct Extraction {
  const uint8_t* cab = nullptr;
  size_t cab_size = 0;
  std::wstring dir;
  uint64_t total = 0;
  uint64_t written = 0;
  uint64_t reported = 0;
  const Progress* progress = nullptr;
  std::wstring failed;
  DWORD error = 0;
};

// fdi callbacks get no context, so a global. one at a time, as god intended
Extraction* g_extraction = nullptr;

FNALLOC(fdi_alloc) { return std::malloc(cb); }
FNFREE(fdi_free) { std::free(pv); }

FNOPEN(fdi_open) {
  (void)pszFile;
  (void)oflag;
  (void)pmode;
  auto* stream = new Stream;
  stream->data = g_extraction->cab;
  stream->size = g_extraction->cab_size;
  return reinterpret_cast<INT_PTR>(stream);
}

FNREAD(fdi_read) {
  auto* stream = reinterpret_cast<Stream*>(hf);
  if (!stream->data) return static_cast<UINT>(-1);
  const size_t n = std::min<size_t>(cb, stream->size - stream->pos);
  std::memcpy(pv, stream->data + stream->pos, n);
  stream->pos += n;
  return static_cast<UINT>(n);
}

using NtFlush = LONG(NTAPI*)(HANDLE, ULONG, void*, ULONG, void*);

NtFlush nt_flush() {
  static const auto flush =
      reinterpret_cast<NtFlush>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtFlushBuffersFileEx"));
  return flush;
}

bool write_pending(Stream* stream) {
  Extraction& x = *g_extraction;
  const DWORD size = static_cast<DWORD>(stream->pending.size());
  DWORD done = 0;
  const bool wrote = !size || WriteFile(stream->file, stream->pending.data(), size, &done, nullptr);
  if (!wrote || done != size) {
    x.failed = stream->name;
    x.error = wrote ? ERROR_HANDLE_DISK_FULL : GetLastError();
  }
  stream->pending.clear();
  return wrote && done == size;
}

FNWRITE(fdi_write) {
  constexpr size_t kPendingMax = 1 << 20;
  auto* stream = reinterpret_cast<Stream*>(hf);
  Extraction& x = *g_extraction;
  if (stream->file == INVALID_HANDLE_VALUE) return static_cast<UINT>(-1);
  const auto* bytes = static_cast<const uint8_t*>(pv);
  stream->pending.insert(stream->pending.end(), bytes, bytes + cb);
  if (stream->pending.size() >= kPendingMax && !write_pending(stream)) return static_cast<UINT>(-1);
  x.written += cb;
  if (x.progress && *x.progress && x.total && x.written - x.reported >= (1u << 20)) {
    x.reported = x.written;
    (*x.progress)(std::min(1.0, static_cast<double>(x.written) / static_cast<double>(x.total)));
  }
  return cb;
}

FNCLOSE(fdi_close) {
  auto* stream = reinterpret_cast<Stream*>(hf);
  const bool written = stream->file == INVALID_HANDLE_VALUE || write_pending(stream);
  if (stream->file != INVALID_HANDLE_VALUE) {
    constexpr ULONG kNoSync = 2;
    void* status[2];
    if (nt_flush()) nt_flush()(stream->file, kNoSync, nullptr, 0, status);
    CloseHandle(stream->file);
  }
  delete stream;
  return written ? 0 : -1;
}

FNSEEK(fdi_seek) {
  auto* stream = reinterpret_cast<Stream*>(hf);
  if (stream->data) {
    const long base = seektype == SEEK_SET   ? 0
                      : seektype == SEEK_CUR ? static_cast<long>(stream->pos)
                                             : static_cast<long>(stream->size);
    const long to = base + dist;
    if (to < 0 || static_cast<size_t>(to) > stream->size) return -1;
    stream->pos = static_cast<size_t>(to);
    return to;
  }
  if (!write_pending(stream)) return -1;
  LARGE_INTEGER move, now;
  move.QuadPart = dist;
  const DWORD how = seektype == SEEK_SET ? FILE_BEGIN : seektype == SEEK_CUR ? FILE_CURRENT : FILE_END;
  if (!SetFilePointerEx(stream->file, move, &now, how)) return -1;
  return static_cast<long>(now.QuadPart);
}

FNFDINOTIFY(fdi_notify) {
  Extraction& x = *g_extraction;
  if (fdint == fdintCOPY_FILE) {
    const std::wstring name = widen(pfdin->psz1), path = x.dir + L"\\" + name;
    make_dirs(parent_of(path));
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL | (nt_flush() ? 0 : FILE_FLAG_WRITE_THROUGH), nullptr);
    if (file == INVALID_HANDLE_VALUE) {
      x.failed = name;
      x.error = GetLastError();
      return -1;
    }
    auto* stream = new Stream;
    stream->file = file;
    stream->name = name;
    return reinterpret_cast<INT_PTR>(stream);
  }
  if (fdint == fdintCLOSE_FILE_INFO) return fdi_close(pfdin->hf) == 0 ? TRUE : -1;
  return 0;
}

using FdiCreate = HFDI(DIAMONDAPI*)(PFNALLOC, PFNFREE, PFNOPEN, PFNREAD, PFNWRITE, PFNCLOSE, PFNSEEK, int, PERF);
using FdiCopy = BOOL(DIAMONDAPI*)(HFDI, char*, char*, int, PFNFDINOTIFY, PFNFDIDECRYPT, void*);
using FdiDestroy = BOOL(DIAMONDAPI*)(HFDI);

uint64_t file_size(const std::wstring& path) {
  WIN32_FILE_ATTRIBUTE_DATA info;
  if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info)) return UINT64_MAX;
  return (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
}

std::vector<std::pair<uint64_t, std::wstring>> file_list(const std::wstring& dir) {
  std::vector<std::pair<uint64_t, std::wstring>> files;
  for (const std::wstring& line : lines_of(widen(read_file(dir + L"\\" + kFileList, 1 << 20)))) {
    const size_t space = line.find(L' ');
    if (space != std::wstring::npos) files.emplace_back(std::wcstoull(line.c_str(), nullptr, 10), line.substr(space + 1));
  }
  return files;
}

bool has_files(const std::wstring& dir, bool exact) {
  const auto files = file_list(dir);
  for (const auto& [size, name] : files) {
    const uint64_t have = file_size(dir + L"\\" + name);
    if (have == UINT64_MAX || (exact && have != size)) return false;
  }
  return !files.empty();
}

bool lower_version(const std::wstring& exe, WORD major, WORD minor) {
  HANDLE file = CreateFileW(exe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
  if (file == INVALID_HANDLE_VALUE) return false;
  BYTE head[1024] = {};
  DWORD done = 0;
  bool ok = ReadFile(file, head, sizeof head, &done, nullptr) != FALSE;
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(head);
  const size_t at = static_cast<size_t>(std::max<LONG>(dos->e_lfanew, 0));
  auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(head + at);
  if (ok && dos->e_magic == IMAGE_DOS_SIGNATURE && at + sizeof *nt <= done && nt->Signature == IMAGE_NT_SIGNATURE &&
      MAKELONG(nt->OptionalHeader.MinorSubsystemVersion, nt->OptionalHeader.MajorSubsystemVersion) > MAKELONG(minor, major)) {
    nt->OptionalHeader.MajorOperatingSystemVersion = nt->OptionalHeader.MajorSubsystemVersion = major;
    nt->OptionalHeader.MinorOperatingSystemVersion = nt->OptionalHeader.MinorSubsystemVersion = minor;
    ok = SetFilePointer(file, 0, nullptr, FILE_BEGIN) == 0 && WriteFile(file, head, done, &done, nullptr);
  }
  CloseHandle(file);
  return ok;
}

bool refused(DWORD error) {
  return error == ERROR_ACCESS_DENIED || error == ERROR_VIRUS_INFECTED || error == ERROR_VIRUS_DELETED;
}

DWORD move_in(const std::wstring& from, const std::wstring& to) {
  for (int tries = 1;; ++tries) {
    if (MoveFileExW(from.c_str(), to.c_str(), 0)) return ERROR_SUCCESS;
    const DWORD error = GetLastError();
    const bool passing = error == ERROR_ACCESS_DENIED || error == ERROR_SHARING_VIOLATION || error == ERROR_ALREADY_EXISTS;
    if (tries == 30 || !passing || exists(to)) return error;
    Sleep(100);
  }
}

std::wstring repair_runtime(const std::wstring& fresh, const std::wstring& dir) {
  for (const auto& [ignored, name] : file_list(fresh)) {
    const std::wstring path = dir + L"\\" + name;
    if (file_size(path) != UINT64_MAX) continue;
    make_dirs(parent_of(path));
    const DWORD error = move_in(fresh + L"\\" + name, path);
    if (error == ERROR_SUCCESS || file_size(path) != UINT64_MAX) continue;
    if (refused(error)) return kBlocked;
    if (error == ERROR_SHARING_VIOLATION || error == ERROR_ALREADY_EXISTS) return kInUse;
    return L"cannot put back " + name + L" (error " + std::to_wstring(error) + L")";
  }
  MoveFileExW((fresh + L"\\" + kFileList).c_str(), (dir + L"\\" + kFileList).c_str(), MOVEFILE_REPLACE_EXISTING);
  if (!has_files(dir, false)) return kRemoved;
  HANDLE marker = CreateFileW((dir + L"\\" + kComplete).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL,
                              nullptr);
  if (marker == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_EXISTS ? std::wstring() : L"cannot finish the runtime folder";
  FlushFileBuffers(marker);
  CloseHandle(marker);
  return {};
}

std::wstring cannot_write(const Paths& paths, const std::wstring& name, DWORD error) {
  if (refused(error)) return kBlocked;
  if (error != ERROR_DISK_FULL && error != ERROR_HANDLE_DISK_FULL && error != ERROR_DISK_QUOTA_EXCEEDED)
    return L"cannot write " + name + L" (error " + std::to_wstring(error) + L")";
  wchar_t root[MAX_PATH] = {};
  std::wstring drive = GetVolumePathNameW(paths.home.c_str(), root, MAX_PATH) ? root : L"the disk";
  if (drive.size() > 2 && drive.back() == L'\\') drive.pop_back();
  ULARGE_INTEGER available{};
  GetDiskFreeSpaceExW(paths.home.c_str(), &available, nullptr, nullptr);
  DWORD sectors = 0, bytes = 0, unused = 0, clusters = 0;
  const uint64_t cluster = GetDiskFreeSpaceW(root, &sectors, &bytes, &unused, &clusters) ? uint64_t{sectors} * bytes : 0;
  const uint64_t mb = 1 << 20, need = BLOX7_PAYLOAD_BYTES + BLOX7_PAYLOAD_FILES * cluster;
  return L"not enough space on " + drive + L", unpacking needs " + std::to_wstring((need + mb - 1) / mb) + L" MB and " +
         std::to_wstring(available.QuadPart / mb) + L" MB is free";
}

std::wstring let_programs_start(const Paths& paths, const std::wstring& dir) {
  const OsInfo os = os_info();
  for (const auto& [ignored, name] : file_list(dir))
    if (name.size() > 4 && _wcsicmp(name.c_str() + name.size() - 4, L".exe") == 0 &&
        !lower_version(dir + L"\\" + name, static_cast<WORD>(os.major), static_cast<WORD>(os.minor)))
      return cannot_write(paths, name, GetLastError());
  return {};
}

// we used to have another name. moving day, once, so nobody gets signed out
const wchar_t kOldName[] = L"mock" L"tail";

void rename_old_files(const std::wstring& dir) {
  WIN32_FIND_DATAW found;
  HANDLE search = FindFirstFileW((dir + L"\\*" + kOldName + L"*").c_str(), &found);
  if (search == INVALID_HANDLE_VALUE) return;
  do {
    std::wstring name = found.cFileName;
    const size_t at = name.find(kOldName);
    if (at == std::wstring::npos) continue;
    const std::wstring from = dir + L"\\" + name;
    MoveFileExW(from.c_str(), (dir + L"\\" + name.replace(at, wcslen(kOldName), L"blox7")).c_str(), 0);
  } while (FindNextFileW(search, &found));
  FindClose(search);
}

void fix_approvals(const std::wstring& dir) {
  WIN32_FIND_DATAW found;
  HANDLE search = FindFirstFileW((dir + L"\\*.json").c_str(), &found);
  if (search == INVALID_HANDLE_VALUE) return;
  const std::string before = "/" + narrow(kOldName) + "/payloads/", after = "/blox7/payloads/";
  do {
    const std::wstring path = dir + L"\\" + found.cFileName;
    std::string text = read_file(path, 16 << 20);
    bool moved = false;
    for (size_t at; (at = text.find(before)) != std::string::npos; moved = true) text.replace(at, before.size(), after);
    if (!moved) continue;
    // evidence is read-only and has to stay that way, the runtime refuses writable approvals
    const DWORD attributes = GetFileAttributesW(path.c_str());
    SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
    write_all(path, text);
    SetFileAttributesW(path.c_str(), attributes);
  } while (FindNextFileW(search, &found));
  FindClose(search);
}

void move_old_folders(const Paths& paths) {
  const std::wstring root = paths.data + L"\\root\\";
  auto move_over = [&](const wchar_t* base) {
    const std::wstring old = root + base + kOldName, fresh = root + base + L"blox7";
    return exists(old) && !exists(fresh) && MoveFileExW(old.c_str(), fresh.c_str(), 0);
  };
  move_over(L".config\\");
  move_over(L".cache\\");
  if (move_over(L".local\\share\\")) {
    const std::wstring data = root + L".local\\share\\blox7";
    fix_approvals(data + L"\\approvals");
    for (const wchar_t* dir : {L"", L"\\auth", L"\\android\\data"}) rename_old_files(data + dir);
  }
  if (move_over(L".local\\state\\")) rename_old_files(root + L".local\\state\\blox7\\support");
}

}  // namespace

std::wstring widen(const std::string& text) {
  if (text.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  std::wstring out(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n);
  return out;
}

std::string narrow(const std::wstring& text) {
  if (text.empty()) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
  std::string out(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n, nullptr, nullptr);
  return out;
}

bool write_all(const std::wstring& path, const std::string& text) {
  const std::wstring temp = path + L".blox7-new";
  HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return false;
  DWORD done = 0;
  const bool ok = WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &done, nullptr) && done == text.size() &&
                  FlushFileBuffers(file);
  CloseHandle(file);
  return ok && MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}

const wchar_t* payload_id() { return BLOX7_PAYLOAD_ID; }

HMODULE system_library(const wchar_t* name) {
  wchar_t dir[MAX_PATH];
  const UINT n = GetSystemDirectoryW(dir, MAX_PATH);
  if (n == 0 || n >= MAX_PATH) return nullptr;
  return LoadLibraryExW((std::wstring(dir, n) + L"\\" + name).c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
}

OsInfo os_info() {
  OsInfo info;
  using RtlGetNtVersionNumbers = void(WINAPI*)(DWORD*, DWORD*, DWORD*);
  auto get = reinterpret_cast<RtlGetNtVersionNumbers>(
      GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetNtVersionNumbers"));
  if (get) {
    get(&info.major, &info.minor, &info.build);
    info.build &= 0x0FFFFFFF;
  }
  return info;
}

bool old_processor() {
  unsigned a = 0, b = 0, c = 0, d = 0;
  return __get_cpuid(1, &a, &b, &c, &d) && !(c & bit_SSE3);
}

void name_local_folder() {
  wchar_t folder[MAX_PATH];
  if (os_info().xp() && SHGetFolderPathW(nullptr, CSIDL_PROFILE, nullptr, SHGFP_TYPE_CURRENT, folder) == S_OK)
    SetEnvironmentVariableW(L"LOCALAPPDATA", folder);
}

DWORD query_right() { return os_info().xp() ? PROCESS_QUERY_INFORMATION : PROCESS_QUERY_LIMITED_INFORMATION; }

Paths resolve_paths() {
  Paths paths;
  std::wstring exe(32768, L'\0');
  exe.resize(GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size())));
  if (exe.rfind(L"\\\\?\\", 0) == 0 && exe.size() > 6 && exe[5] == L':') exe.erase(0, 4);
  paths.exe = exe;
  std::wstring base = env(L"LOCALAPPDATA");
  if (base.empty()) base = env(L"USERPROFILE") + L"\\AppData\\Local";
  paths.home = base + L"\\Blox7";
  make_dirs(paths.home);
  const auto settings = read_ini(paths.home + L"\\launcher.ini");
  paths.runtime = paths.home + L"\\runtime\\" + payload_id();
  const auto data = settings.find("data_dir");
  paths.data = data != settings.end() && !data->second.empty() ? widen(data->second) : paths.home + L"\\data";
  while (paths.data.size() > 3 && (paths.data.back() == L'\\' || paths.data.back() == L'/')) paths.data.pop_back();
  const auto webview = settings.find("webview2_runtime");
  if (webview != settings.end()) paths.webview2 = widen(webview->second);
  move_old_folders(paths);
  return paths;
}

bool runtime_ready(const Paths& paths) {
  return exists(paths.runtime + L"\\" + kComplete) && has_files(paths.runtime, false);
}

std::wstring runtime_damage(const Paths& paths) {
  return exists(paths.runtime + L"\\" + kComplete) && !has_files(paths.runtime, false) ? kRemoved : std::wstring();
}

std::wstring install_runtime(const Paths& paths, const Progress& progress) {
  if (runtime_ready(paths)) return {};
  HRSRC resource = FindResourceW(nullptr, L"PAYLOAD", MAKEINTRESOURCEW(10));
  HGLOBAL loaded = resource ? LoadResource(nullptr, resource) : nullptr;
  const void* cab = loaded ? LockResource(loaded) : nullptr;
  const DWORD cab_size = resource ? SizeofResource(nullptr, resource) : 0;
  if (!cab || !cab_size) return L"this Blox7.exe carries no runtime";

  HMODULE cabinet = system_library(L"cabinet.dll");
  const auto create = reinterpret_cast<FdiCreate>(GetProcAddress(cabinet, "FDICreate"));
  const auto copy = reinterpret_cast<FdiCopy>(GetProcAddress(cabinet, "FDICopy"));
  const auto destroy = reinterpret_cast<FdiDestroy>(GetProcAddress(cabinet, "FDIDestroy"));
  if (!create || !copy || !destroy) return L"cabinet.dll has no FDI";

  wchar_t suffix[48];
  std::swprintf(suffix, 48, L".partial-%lu", GetCurrentProcessId());
  const std::wstring partial = paths.runtime + suffix;
  remove_tree(partial);
  make_dirs(partial);

  Extraction x;
  x.cab = static_cast<const uint8_t*>(cab);
  x.cab_size = cab_size;
  x.dir = partial;
  x.total = BLOX7_PAYLOAD_BYTES;
  x.progress = &progress;
  g_extraction = &x;
  ERF erf{};
  HFDI fdi = create(fdi_alloc, fdi_free, fdi_open, fdi_read, fdi_write, fdi_close, fdi_seek, cpuUNKNOWN, &erf);
  char name[] = "payload.cab", folder[] = "";
  const BOOL copied = fdi && copy(fdi, name, folder, 0, fdi_notify, nullptr, nullptr);
  if (fdi) destroy(fdi);
  g_extraction = nullptr;
  if (!copied) {
    remove_tree(partial);
    return x.failed.empty() ? L"the runtime could not be unpacked (cabinet error " + std::to_wstring(erf.erfOper) + L")"
                            : cannot_write(paths, x.failed, x.error);
  }
  std::wstring problem = !has_files(partial, true) ? kRemoved : os_info().xp() ? let_programs_start(paths, partial) : std::wstring();
  if (problem.empty() && exists(paths.runtime)) {
    problem = repair_runtime(partial, paths.runtime);
  } else if (problem.empty()) {
    HANDLE marker = CreateFileW((partial + L"\\" + kComplete).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
    if (marker == INVALID_HANDLE_VALUE) problem = L"cannot finish the runtime folder";
    else FlushFileBuffers(marker);
    if (marker != INVALID_HANDLE_VALUE) CloseHandle(marker);
    const DWORD error = problem.empty() ? move_in(partial, paths.runtime) : ERROR_SUCCESS;
    if (error != ERROR_SUCCESS && !runtime_ready(paths))
      problem = refused(error)                      ? kBlocked
                : error == ERROR_SHARING_VIOLATION ? kInUse
                                                    : L"cannot install the runtime (error " + std::to_wstring(error) + L")";
  }
  remove_tree(partial);
  if (!problem.empty()) return problem;
  if (progress) progress(1.0);
  return {};
}

void prepare_data(const Paths& paths) {
  make_dirs(paths.data);
  copy_tree(paths.runtime + L"\\root", paths.data, paths.data + L"\\etc\\ssl\\certs\\ca-certificates.crt");
}

std::string saved_windows_roots(const Paths& paths) {
  return read_file(paths.data + L"\\etc\\ssl\\certs\\windows.pem", 16 << 20);
}

void save_windows_roots(const Paths& paths, const std::string& pem) {
  if (saved_windows_roots(paths) != pem) write_all(paths.data + L"\\etc\\ssl\\certs\\windows.pem", pem);
}

void hold_runtime(const Paths& paths) {
  CreateFileW((paths.runtime + L"\\" + kComplete).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
}

static bool runtime_busy(const std::wstring& dir) {
  HANDLE marker = CreateFileW((dir + L"\\" + kComplete).c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, 0, nullptr);
  if (marker == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_SHARING_VIOLATION;
  CloseHandle(marker);
  return false;
}

// old builds don't hold their runtime, so hands off while another Blox7.exe runs
static bool another_blox7_running() {
  HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snapshot == INVALID_HANDLE_VALUE) return true;
  PROCESSENTRY32W entry{};
  entry.dwSize = sizeof entry;
  bool found = false;
  for (BOOL more = Process32FirstW(snapshot, &entry); more && !found; more = Process32NextW(snapshot, &entry))
    found = entry.th32ProcessID != GetCurrentProcessId() && _wcsicmp(entry.szExeFile, L"Blox7.exe") == 0 &&
            !wv2_setup_process(entry.th32ProcessID);
  CloseHandle(snapshot);
  return found;
}

void remove_package_links(const Paths& paths) {
  const std::wstring dir = blox7_dir(paths, L".local\\share\\blox7\\rbx_bin\\");
  WIN32_FIND_DATAW found;
  HANDLE search = FindFirstFileW((dir + L"*").c_str(), &found);
  if (search == INVALID_HANDLE_VALUE) return;
  do {
    if (found.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) RemoveDirectoryW((dir + found.cFileName).c_str());
  } while (FindNextFileW(search, &found));
  FindClose(search);
}

static bool still_unpacking(const std::wstring& name) {
  const size_t at = name.find(L".partial-");
  HANDLE owner = at == std::wstring::npos ? nullptr : OpenProcess(SYNCHRONIZE, FALSE, wcstoul(name.c_str() + at + 9, nullptr, 10));
  if (owner) CloseHandle(owner);
  return owner != nullptr;
}

void remove_old_runtimes(const Paths& paths) {
  if (another_blox7_running()) return;
  if (os_info().xp()) remove_package_links(paths);
  const std::wstring dir = parent_of(paths.runtime);
  std::vector<std::wstring> old;
  WIN32_FIND_DATAW found;
  HANDLE search = FindFirstFileW((dir + L"\\*").c_str(), &found);
  if (search == INVALID_HANDLE_VALUE) return;
  do {
    const std::wstring name = found.cFileName;
    if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && name != L"." && name != L".." && name != payload_id() &&
        !still_unpacking(name))
      old.push_back(dir + L"\\" + name);
  } while (FindNextFileW(search, &found));
  FindClose(search);
  for (const std::wstring& runtime : old)
    if (!runtime_busy(runtime)) remove_tree(runtime);
}

void set_runtime_environment(const Paths& paths) {
  SetEnvironmentVariableW(L"BLOX7_ROOT", paths.data.c_str());
  SetEnvironmentVariableW(L"BLOX7_LAUNCHER_EXE", paths.exe.c_str());
  for (const wchar_t* name : {L"HOME", L"XDG_CONFIG_HOME", L"XDG_DATA_HOME", L"XDG_CACHE_HOME", L"XDG_STATE_HOME",
                              L"XDG_RUNTIME_DIR"})
    SetEnvironmentVariableW(name, nullptr);
  if (!paths.webview2.empty()) SetEnvironmentVariableW(L"BLOX7_WEBVIEW2_RUNTIME", paths.webview2.c_str());
  const std::string icon = posix_path(paths.runtime + L"\\share\\blox7\\blox7.png");
  SetEnvironmentVariableW(L"BLOX7_WINDOW_ICON_FILE", icon.empty() ? nullptr : widen(icon).c_str());
}

bool webview2_setup_wanted(const Paths& paths) { return paths.webview2.empty() && wv2_needs_setup(); }

std::string posix_path(const std::wstring& path) {
  std::wstring p = path;
  if (p.rfind(L"\\\\?\\", 0) == 0) p.erase(0, 4);
  if (p.size() < 3 || p[1] != L':' || (p[2] != L'\\' && p[2] != L'/')) return {};
  std::wstring out = L"/mnt/";
  out += static_cast<wchar_t>(towlower(p[0]));
  for (size_t i = 2; i < p.size(); ++i) out += p[i] == L'\\' ? L'/' : p[i];
  return narrow(out);
}

std::wstring roblox_version(const Paths& paths) {
  const std::string current = read_file(blox7_dir(paths, L".local\\share\\blox7\\current.json"), 1 << 20);
  std::wstring version = json_string(current, "version_name");
  if (version.empty()) {
    const std::string update = read_file(blox7_dir(paths, L".local\\share\\blox7\\update.json"), 1 << 20);
    const size_t at = update.find("\"current\"");
    if (at != std::string::npos) version = json_string(update.substr(at), "version_name");
  }
  return version;
}

std::string roblox_build(const Paths& paths) {
  const std::string current = read_file(blox7_dir(paths, L".local\\share\\blox7\\current.json"), 1 << 20);
  return narrow(payload_id()) + " " + narrow(json_string(current, "elf_build_id"));
}

std::wstring graphics_backend(const Paths& paths) {
  std::wstring section, backend;
  for (std::wstring line : lines_of(widen(read_file(blox7_dir(paths, L".config\\blox7\\config.yaml"), 1 << 20)))) {
    const size_t hash = line.find(L'#');
    if (hash != std::wstring::npos) line.erase(hash);
    if (trim(line).empty()) continue;
    if (line[0] != L' ' && line[0] != L'\t') {
      section = trim(line);
      continue;
    }
    if (section == L"graphics:") {
      const std::wstring item = trim(line);
      if (item.rfind(L"backend:", 0) == 0) backend = trim(item.substr(8));
    }
  }
  if (backend.size() >= 2 && (backend.front() == L'"' || backend.front() == L'\'')) backend = backend.substr(1, backend.size() - 2);
  if (backend.empty() || uses_vulkan(backend) || (!kDirect3D9Included && backend == L"direct3d9")) return L"Vulkan";
  if (backend == L"opengl" || backend == L"gles" || backend == L"system") return L"OpenGL ES";
  if (backend == L"direct3d9") return L"Direct3D 9";
  if (backend == L"auto") return L"Auto renderer";
  return backend;
}

static bool file_exists(const wchar_t* path) { return path && *path && GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES; }

// what the vulkan loader itself reads: Khronos\Vulkan\Drivers, then each display adapter's VulkanDriverName
static bool listed_driver(HKEY key) {
  wchar_t name[1024];
  for (DWORD i = 0;; ++i) {
    DWORD length = 1024, type = 0, value = 1, size = sizeof value;
    const LONG result = RegEnumValueW(key, i, name, &length, nullptr, &type, reinterpret_cast<BYTE*>(&value), &size);
    if (result == ERROR_NO_MORE_ITEMS) return false;
    if (result == ERROR_SUCCESS && type == REG_DWORD && value == 0 && file_exists(name)) return true;
  }
}

static bool adapter_driver(HKEY adapters) {
  wchar_t sub[64];
  for (DWORD i = 0;; ++i) {
    DWORD length = 64;
    const LONG result = RegEnumKeyExW(adapters, i, sub, &length, nullptr, nullptr, nullptr, nullptr);
    if (result == ERROR_NO_MORE_ITEMS) return false;
    wchar_t path[1024] = {};
    DWORD size = sizeof path - sizeof(wchar_t);
    if (result == ERROR_SUCCESS &&
        RegGetValueW(adapters, sub, L"VulkanDriverName", RRF_RT_REG_SZ | RRF_RT_REG_MULTI_SZ, nullptr, path, &size) ==
            ERROR_SUCCESS &&
        file_exists(path))
      return true;
  }
}

bool vulkan_installed() {
  static const bool found = [] {
    wchar_t dir[MAX_PATH];
    const UINT n = GetSystemDirectoryW(dir, MAX_PATH);
    if (os_info().xp() || n == 0 || n >= MAX_PATH || !file_exists((std::wstring(dir, n) + L"\\vulkan-1.dll").c_str())) return false;
    if (GetEnvironmentVariableW(L"VK_ICD_FILENAMES", nullptr, 0) || GetEnvironmentVariableW(L"VK_DRIVER_FILES", nullptr, 0))
      return true;
    HKEY key;
    for (HKEY root : {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER}) {
      if (RegOpenKeyExW(root, L"SOFTWARE\\Khronos\\Vulkan\\Drivers", 0, KEY_READ, &key) != ERROR_SUCCESS) continue;
      const bool listed = listed_driver(key);
      RegCloseKey(key);
      if (listed) return true;
    }
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}",
                      0, KEY_READ, &key) != ERROR_SUCCESS)
      return false;
    const bool adapter = adapter_driver(key);
    RegCloseKey(key);
    return adapter;
  }();
  return found;
}

UpdateState update_state(const Paths& paths) {
  UpdateState state;
  const std::wstring path = blox7_dir(paths, L".local\\share\\blox7\\update.json");
  WIN32_FILE_ATTRIBUTE_DATA info;
  if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info)) return state;
  state.written = info.ftLastWriteTime;
  const std::string json = read_file(path, 1 << 20);
  state.phase = json_string(json, "phase");
  state.message = json_string(json, "message");
  state.renderer_rejected = json_string(json, "renderer_rejected");
  state.done = json_count(json, "download_done");
  state.total = json_count(json, "download_total");
  return state;
}

std::wstring logs_dir(const Paths& paths) { return blox7_dir(paths, L".local\\state\\blox7\\logs"); }

static std::wstring game_cache(const Paths& paths, const wchar_t* tail) {
  return blox7_dir(paths, L".local\\share\\blox7\\android\\data\\") + tail;
}

static uint64_t each_cached_file(const std::wstring& dir, bool remove) {
  uint64_t total = 0;
  WIN32_FIND_DATAW found;
  HANDLE search = FindFirstFileW((dir + L"\\*").c_str(), &found);
  if (search == INVALID_HANDLE_VALUE) return 0;
  do {
    const std::wstring name = found.cFileName;
    if (name == L"." || name == L"..") continue;
    const std::wstring path = dir + L"\\" + name;
    if (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
      if (found.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
      total += each_cached_file(path, remove);
      if (remove) RemoveDirectoryW(path.c_str());
    } else if (!remove || !DeleteFileW(path.c_str())) {
      total += (static_cast<uint64_t>(found.nFileSizeHigh) << 32) | found.nFileSizeLow;
    }
  } while (FindNextFileW(search, &found));
  FindClose(search);
  return total;
}

uint64_t game_cache_size(const Paths& paths) {
  uint64_t total = each_cached_file(game_cache(paths, L"rbx-storage"), false);
  for (const wchar_t* tail : {L"", L"-wal"}) {
    WIN32_FILE_ATTRIBUTE_DATA info;
    const std::wstring file = game_cache(paths, L"files\\appData\\rbx-storage.db") + tail;
    if (GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &info))
      total += (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
  }
  return total;
}

bool clear_game_cache(const Paths& paths) {
  const std::wstring database = game_cache(paths, L"files\\appData\\rbx-storage.db");
  HANDLE held = CreateFileW(database.c_str(), DELETE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_DELETE_ON_CLOSE, nullptr);
  const DWORD error = held == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
  if (error != ERROR_SUCCESS && error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) return false;
  for (const wchar_t* tail : {L"-wal", L"-shm", L"-journal"}) DeleteFileW((database + tail).c_str());
  each_cached_file(game_cache(paths, L"rbx-storage"), true);
  if (held != INVALID_HANDLE_VALUE) CloseHandle(held);
  return true;
}

std::wstring newest_session_log(const Paths& paths, FILETIME* written) {
  const std::wstring dir = logs_dir(paths) + L"\\sessions";
  WIN32_FIND_DATAW found;
  HANDLE search = FindFirstFileW((dir + L"\\*.log").c_str(), &found);
  if (search == INVALID_HANDLE_VALUE) return {};
  std::wstring newest;
  FILETIME newest_time{};
  do {
    if (CompareFileTime(&found.ftLastWriteTime, &newest_time) > 0) {
      newest_time = found.ftLastWriteTime;
      newest = found.cFileName;
    }
  } while (FindNextFileW(search, &found));
  FindClose(search);
  if (written) *written = newest_time;
  return newest.empty() ? newest : dir + L"\\" + newest;
}

void refresh_log_sizes(const Paths& paths) {
  const DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
  const std::wstring dir = logs_dir(paths);
  HANDLE latest = CreateFileW((dir + L"\\latest.log").c_str(), FILE_READ_ATTRIBUTES, share, nullptr, OPEN_EXISTING, 0, nullptr);
  if (latest == INVALID_HANDLE_VALUE) return;
  BY_HANDLE_FILE_INFORMATION info{};
  const bool known = GetFileInformationByHandle(latest, &info);
  CloseHandle(latest);
  if (!known) return;
  WIN32_FIND_DATAW found;
  HANDLE search = FindFirstFileW((dir + L"\\sessions\\*.log").c_str(), &found);
  if (search == INVALID_HANDLE_VALUE) return;
  do {
    if (CompareFileTime(&found.ftCreationTime, &info.ftCreationTime) != 0) continue;
    HANDLE session = CreateFileW((dir + L"\\sessions\\" + found.cFileName).c_str(), FILE_READ_ATTRIBUTES, share, nullptr,
                                 OPEN_EXISTING, 0, nullptr);
    if (session != INVALID_HANDLE_VALUE) CloseHandle(session);
    break;
  } while (FindNextFileW(search, &found));
  FindClose(search);
}

bool append_line(const std::wstring& path, const std::wstring& line) {
  HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                            OPEN_EXISTING, 0, nullptr);
  if (file == INVALID_HANDLE_VALUE) return false;
  const std::string text = narrow(line) + "\n";
  DWORD done = 0;
  const bool ok = WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &done, nullptr) && done == text.size();
  CloseHandle(file);
  return ok;
}

static std::vector<std::wstring> event_data(const std::wstring& xml) {
  std::vector<std::wstring> values;
  const size_t data = xml.find(L"<EventData>");
  for (size_t at = data == std::wstring::npos ? data : xml.find(L"<Data", data); at != std::wstring::npos;
       at = xml.find(L"<Data", at)) {
    const size_t close = xml.find(L'>', at);
    if (close == std::wstring::npos) break;
    if (xml[close - 1] == L'/') {
      values.emplace_back();
      at = close;
      continue;
    }
    const size_t end = xml.find(L"</Data>", close);
    if (end == std::wstring::npos) break;
    std::wstring value = xml.substr(close + 1, end - close - 1);
    for (const auto& [escaped, plain] : {std::pair<const wchar_t*, wchar_t>{L"&lt;", L'<'}, {L"&gt;", L'>'}, {L"&quot;", L'"'},
                                         {L"&apos;", L'\''}, {L"&amp;", L'&'}})
      for (size_t p = value.find(escaped); p != std::wstring::npos; p = value.find(escaped, p + 1))
        value.replace(p, wcslen(escaped), 1, plain);
    values.push_back(value);
    at = end;
  }
  return values;
}

static CrashRecord classic_crash_record(const FILETIME& created) {
  CrashRecord record;
  const uint64_t ticks = (uint64_t{created.dwHighDateTime} << 32) | created.dwLowDateTime;
  const DWORD since = static_cast<DWORD>((ticks - 116444736000000000ull) / 10000000);
  HANDLE log = OpenEventLogW(nullptr, L"Application");
  std::vector<BYTE> data(64 << 10);
  DWORD got = 0, needed = 0;
  bool newer = log != nullptr;
  while (newer && ReadEventLogW(log, EVENTLOG_SEQUENTIAL_READ | EVENTLOG_BACKWARDS_READ, 0, data.data(), static_cast<DWORD>(data.size()), &got, &needed))
    for (DWORD at = 0; newer && at < got;) {
      const auto* event = reinterpret_cast<const EVENTLOGRECORD*>(data.data() + at);
      const auto* text = reinterpret_cast<const wchar_t*>(data.data() + at + event->StringOffset);
      at += event->Length;
      newer = event->TimeGenerated >= since;
      if (!newer || (event->EventID & 0xFFFF) != 1000 || event->NumStrings < 5 ||
          wcscmp(reinterpret_cast<const wchar_t*>(event + 1), L"Application Error") != 0)
        continue;
      std::vector<std::wstring> d;
      for (WORD i = 0; i < event->NumStrings; ++i, text += d.back().size() + 1) d.emplace_back(text);
      if (_wcsicmp(d[0].c_str(), L"blox7.exe") != 0) continue;
      const bool known = !d[2].empty() && _wcsicmp(d[2].c_str(), L"unknown") != 0;
      const std::wstring place = L"0x" + d[4].substr(std::min(d[4].find_first_not_of(L'0'), d[4].size() - 1));
      record.module = known ? d[2] : L"";
      record.line = known ? L"[crash] Windows: a crash in " + d[2] + L" " + d[3] + L" at offset " + place
                          : L"[crash] Windows: a crash at " + place + L", outside any Windows module";
      newer = false;
    }
  if (log) CloseEventLog(log);
  return record;
}

CrashRecord windows_crash_record(DWORD pid, const FILETIME& created) {
  using Query = HANDLE(WINAPI*)(HANDLE, const wchar_t*, const wchar_t*, DWORD);
  using Next = BOOL(WINAPI*)(HANDLE, DWORD, HANDLE*, DWORD, DWORD, DWORD*);
  using Render = BOOL(WINAPI*)(HANDLE, HANDLE, DWORD, DWORD, void*, DWORD*, DWORD*);
  using Close = BOOL(WINAPI*)(HANDLE);
  CrashRecord record;
  HMODULE wevt = system_library(L"wevtapi.dll");
  if (!wevt) return classic_crash_record(created);
  const auto query = reinterpret_cast<Query>(reinterpret_cast<void*>(GetProcAddress(wevt, "EvtQuery")));
  const auto next = reinterpret_cast<Next>(reinterpret_cast<void*>(GetProcAddress(wevt, "EvtNext")));
  const auto render = reinterpret_cast<Render>(reinterpret_cast<void*>(GetProcAddress(wevt, "EvtRender")));
  const auto close = reinterpret_cast<Close>(reinterpret_cast<void*>(GetProcAddress(wevt, "EvtClose")));
  HANDLE results = query && next && render && close
                       ? query(nullptr, L"Application", L"*[System[Provider[@Name='Application Error'] and EventID=1000]]",
                               0x1 | 0x200)
                       : nullptr;
  const unsigned long long start = (static_cast<unsigned long long>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
  std::vector<wchar_t> xml(16384);
  for (int seen = 0; results && seen < 64 && record.line.empty();) {
    HANDLE events[16];
    DWORD got = 0;
    if (!next(results, 16, events, INFINITE, 0, &got) || got == 0) break;
    for (DWORD i = 0; i < got; i++, seen++) {
      DWORD used = 0, count = 0;
      bool rendered = render(nullptr, events[i], 1, static_cast<DWORD>(xml.size() * sizeof(wchar_t)), xml.data(), &used, &count);
      if (!rendered && GetLastError() == ERROR_INSUFFICIENT_BUFFER) {
        xml.resize(used / sizeof(wchar_t) + 1);
        rendered = render(nullptr, events[i], 1, static_cast<DWORD>(xml.size() * sizeof(wchar_t)), xml.data(), &used, &count);
      }
      close(events[i]);
      if (!rendered || !record.line.empty()) continue;
      const std::vector<std::wstring> d = event_data(xml.data());
      if (d.size() < 10) continue;
      const unsigned long long began = wcstoull(d[9].c_str(), nullptr, 16);
      if (pid ? began != start || wcstoul(d[8].c_str(), nullptr, 16) != pid
              : began < start || _wcsicmp(d[0].c_str(), L"blox7.exe") != 0)
        continue;
      const bool known = !d[3].empty() && _wcsicmp(d[3].c_str(), L"unknown") != 0;
      record.module = known ? d[3] : L"";
      record.code = wcstoul(d[6].c_str(), nullptr, 16);
      record.line = L"[crash] Windows: exception 0x" + d[6] +
                    (known ? L" in " + d[3] + L" " + d[4] + L" at offset 0x" + d[7]
                           : L" at 0x" + d[7] + L", outside any Windows module");
    }
  }
  if (results) close(results);
  FreeLibrary(wevt);
  return record;
}

MemoryUse windows_memory() {
  using Read = BOOL(WINAPI*)(PERFORMANCE_INFORMATION*, DWORD);
  static const HMODULE psapi = system_library(L"psapi.dll");
  static const auto read = reinterpret_cast<Read>(reinterpret_cast<void*>(GetProcAddress(psapi, "GetPerformanceInfo")));
  PERFORMANCE_INFORMATION now{};
  if (!read || !read(&now, sizeof now)) return {};
  const auto megabytes = [&](SIZE_T pages) { return (uint64_t{pages} * now.PageSize) >> 20; };
  return {megabytes(now.CommitTotal), megabytes(now.CommitPeak), megabytes(now.CommitLimit),
          megabytes(now.PhysicalTotal)};
}

std::wstring memory_limit_line(const MemoryUse& now, uint64_t peak_before) {
  constexpr uint64_t kNothingLeft = 128, kRobloxNeeds = 2048;
  if (!now.limit || now.peak + kNothingLeft < now.limit) return {};
  if (now.peak <= peak_before && now.used + kRobloxNeeds < now.limit) return {};
  wchar_t line[200];
  std::swprintf(line, 200,
                L"[memory] Windows ran out of memory: programs had %llu of %llu MB, "
                L"%llu MB of RAM and a page file of %llu MB",
                static_cast<unsigned long long>(now.peak), static_cast<unsigned long long>(now.limit),
                static_cast<unsigned long long>(now.ram),
                static_cast<unsigned long long>(now.limit > now.ram ? now.limit - now.ram : 0));
  return line;
}

std::vector<std::wstring> session_log_lines(const Paths& paths, FILETIME* written) {
  const std::wstring path = newest_session_log(paths, written);
  if (path.empty()) return {};
  std::vector<std::wstring> lines;
  for (const std::wstring& line : lines_of(widen(read_file(path, 256 << 10)))) {
    std::wstring lower = line;
    for (auto& c : lower) c = static_cast<wchar_t>(towlower(c));
    if (trim(line).empty() || lower.find(L"password") != std::wstring::npos || lower.find(L"token") != std::wstring::npos ||
        lower.find(L"cookie") != std::wstring::npos || lower.find(L"roblosecurity") != std::wstring::npos ||
        lower.find(L"ticket") != std::wstring::npos)
      continue;
    lines.push_back(trim(without_elapsed(line)));
  }
  return lines;
}

}  // namespace blox7
