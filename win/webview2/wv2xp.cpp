#include "wv2setup.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "wv2adapt.h"
#include "wv2xp.h"

namespace {

constexpr DWORD kHeaders = 4096;
constexpr DWORD kPage = 4096;
constexpr DWORD kBlock = 256 << 10;

class Module {
 public:
  Module(const std::wstring& path, DWORD* win32) : win32_(win32) {
    file_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file_ == INVALID_HANDLE_VALUE) {
      const DWORD error = GetLastError();
      result_ = error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? WV2_ERROR_MISMATCH : wv2::blocked(win32);
    }
  }
  ~Module() {
    if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_);
  }
  Module(const Module&) = delete;
  Module& operator=(const Module&) = delete;

  int result() const { return result_; }
  bool change(unsigned offset, unsigned from, unsigned to);
  bool move(ULONGLONG to);
  bool check(const char* sha256);

 private:
  bool wrong() {
    result_ = WV2_ERROR_MISMATCH;
    return false;
  }
  bool read(DWORD offset, void* data, DWORD size);
  bool write(DWORD offset, const void* data, DWORD size);
  bool open_headers();
  DWORD place(DWORD address, DWORD size) const;
  bool move_page(const IMAGE_BASE_RELOCATION& block, const WORD* entries, ULONGLONG to);

  HANDLE file_ = INVALID_HANDLE_VALUE;
  DWORD* win32_;
  int result_ = WV2_OK;
  DWORD base_at_ = 0;
  IMAGE_OPTIONAL_HEADER64 header_{};
  std::vector<IMAGE_SECTION_HEADER> sections_;
};

bool Module::read(DWORD offset, void* data, DWORD size) {
  OVERLAPPED at{};
  at.Offset = offset;
  DWORD done = 0;
  return (ReadFile(file_, data, size, &done, &at) && done == size) || wrong();
}

bool Module::write(DWORD offset, const void* data, DWORD size) {
  OVERLAPPED at{};
  at.Offset = offset;
  DWORD done = 0;
  if (WriteFile(file_, data, size, &done, &at) && done == size) return true;
  result_ = wv2::blocked(win32_);
  return false;
}

bool Module::change(unsigned offset, unsigned from, unsigned to) {
  unsigned found = 0;
  if (!read(offset, &found, sizeof found)) return false;
  if (found == to) return true;
  return found == from ? write(offset, &to, sizeof to) : wrong();
}

bool Module::open_headers() {
  std::vector<BYTE> head(kHeaders);
  if (!read(0, head.data(), kHeaders)) return false;
  IMAGE_DOS_HEADER dos;
  IMAGE_NT_HEADERS64 nt;
  std::memcpy(&dos, head.data(), sizeof dos);
  if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0 || dos.e_lfanew > static_cast<LONG>(kHeaders - sizeof nt))
    return wrong();
  std::memcpy(&nt, head.data() + dos.e_lfanew, sizeof nt);
  const size_t first = dos.e_lfanew + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) + nt.FileHeader.SizeOfOptionalHeader;
  const size_t size = nt.FileHeader.NumberOfSections * sizeof(IMAGE_SECTION_HEADER);
  if (nt.Signature != IMAGE_NT_SIGNATURE || nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
      first + size > kHeaders)
    return wrong();
  sections_.resize(nt.FileHeader.NumberOfSections);
  std::memcpy(sections_.data(), head.data() + first, size);
  header_ = nt.OptionalHeader;
  base_at_ = dos.e_lfanew + offsetof(IMAGE_NT_HEADERS64, OptionalHeader.ImageBase);
  return true;
}

DWORD Module::place(DWORD address, DWORD size) const {
  for (const IMAGE_SECTION_HEADER& section : sections_) {
    const DWORD inside = address - section.VirtualAddress;
    if (address >= section.VirtualAddress && inside < section.SizeOfRawData && size <= section.SizeOfRawData - inside)
      return section.PointerToRawData + inside;
  }
  return 0;
}

bool Module::move_page(const IMAGE_BASE_RELOCATION& block, const WORD* entries, ULONGLONG to) {
  const size_t count = (block.SizeOfBlock - sizeof block) / sizeof(WORD);
  DWORD end = 0;
  for (size_t i = 0; i < count; ++i) {
    const WORD kind = entries[i] >> 12;
    if (kind != IMAGE_REL_BASED_DIR64 && kind != IMAGE_REL_BASED_ABSOLUTE) return wrong();
    if (kind == IMAGE_REL_BASED_DIR64) end = std::max<DWORD>(end, (entries[i] & 0xFFF) + sizeof(ULONGLONG));
  }
  const DWORD at = end != 0 ? place(block.VirtualAddress, end) : 0;
  BYTE page[kPage + sizeof(ULONGLONG)];
  if (end == 0) return true;
  if (at == 0) return wrong();
  if (!read(at, page, end)) return false;
  for (size_t i = 0; i < count; ++i) {
    if (entries[i] >> 12 != IMAGE_REL_BASED_DIR64) continue;
    BYTE* spot = page + (entries[i] & 0xFFF);
    ULONGLONG value;
    std::memcpy(&value, spot, sizeof value);
    if (value - header_.ImageBase <= header_.SizeOfImage) value += to - header_.ImageBase;
    std::memcpy(spot, &value, sizeof value);
  }
  return write(at, page, end);
}

bool Module::move(ULONGLONG to) {
  if (!open_headers()) return false;
  if (header_.ImageBase == to) return true;
  const IMAGE_DATA_DIRECTORY& directory = header_.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
  const DWORD table_at = place(directory.VirtualAddress, directory.Size);
  if (table_at == 0 || directory.Size == 0) return wrong();
  std::vector<BYTE> table(directory.Size);
  if (!read(table_at, table.data(), directory.Size)) return false;
  for (size_t at = 0; at + sizeof(IMAGE_BASE_RELOCATION) <= table.size();) {
    IMAGE_BASE_RELOCATION block;
    std::memcpy(&block, table.data() + at, sizeof block);
    if (block.SizeOfBlock == 0) break;
    if (block.SizeOfBlock < sizeof block || block.SizeOfBlock > table.size() - at) return wrong();
    if (!move_page(block, reinterpret_cast<const WORD*>(table.data() + at + sizeof block), to)) return false;
    at += block.SizeOfBlock;
  }
  return write(base_at_, &to, sizeof to);
}

bool Module::check(const char* sha256) {
  LARGE_INTEGER start{};
  SetFilePointerEx(file_, start, nullptr, FILE_BEGIN);
  wv2::Digest digest;
  std::vector<BYTE> block(kBlock);
  for (;;) {
    DWORD got = 0;
    if (!ReadFile(file_, block.data(), kBlock, &got, nullptr)) return wrong();
    if (got == 0) break;
    digest.add(block.data(), got);
  }
  if (digest.text() != sha256) return wrong();
  if (FlushFileBuffers(file_)) return true;
  result_ = wv2::blocked(win32_);
  return false;
}

std::string files_stamp() {
  wv2::Digest digest;
  for (const wv2_xp_file& file : wv2_xp_files) {
    digest.add(file.name);
    digest.add(file.sha256);
  }
  return digest.text();
}

std::string stamp() {
  DWORD size = 0;
  const BYTE* data = wv2::resource(L"b7xp.dll", &size);
  if (data == nullptr || size == 0) return {};
  wv2::Digest digest;
  digest.add(data, size);
  return files_stamp() + digest.text();
}

int adapt_file(const std::wstring& folder, unsigned index, DWORD* win32) {
  const wv2_xp_file& file = wv2_xp_files[index];
  Module module(wv2::in(folder, file.name), win32);
  bool ok = module.result() == WV2_OK;
  for (const wv2_xp_edit& edit : wv2_xp_edits)
    if (ok && edit.file == index) ok = module.change(edit.offset, edit.from, edit.to);
  if (ok && file.base != 0) ok = module.move(file.base);
  if (ok) module.check(file.sha256);
  return module.result();
}

}  // namespace

extern "C" int wv2_xp_adapt(const wchar_t* folder, DWORD* win32) {
  *win32 = 0;
  const std::wstring base = folder, dll = base + L"\\b7xp.dll", marker = base + L"\\" + WV2_XP_MARKER;
  const std::string digest = stamp(), files = files_stamp();
  DWORD size = 0;
  const BYTE* data = wv2::resource(L"b7xp.dll", &size);
  if (digest.empty()) return WV2_ERROR_INTERNAL;
  wv2::remove_aside(dll);
  if (wv2::read_marker(marker).compare(0, files.size(), files) != 0) {
    DeleteFileW(marker.c_str());
    for (unsigned i = 0; i < sizeof wv2_xp_files / sizeof wv2_xp_files[0]; ++i)
      if (const int result = adapt_file(base, i, win32); result != WV2_OK) return result;
  }
  if (const int result = wv2::put_file(dll, data, size, win32); result != WV2_OK) return result;
  return wv2::write_file(marker, digest.data(), static_cast<DWORD>(digest.size()), win32);
}

extern "C" int wv2_xp_refresh(void) { return wv2_xp() && wv2::refresh(WV2_XP_MARKER, stamp(), wv2_xp_adapt); }
