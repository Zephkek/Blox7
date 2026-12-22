#include "wv2setup.h"

#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

#include "wv2adapt.h"
#include "wv2vista.h"

namespace {

const char* forwarder(HMODULE module, const char* function) {
  const BYTE* base = reinterpret_cast<const BYTE*>(module);
  const LONG headers = reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew;
  const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + headers);
  const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
  if (dir.VirtualAddress == 0) return nullptr;
  const auto* exports = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(base + dir.VirtualAddress);
  const auto* names = reinterpret_cast<const DWORD*>(base + exports->AddressOfNames);
  const auto* ordinals = reinterpret_cast<const WORD*>(base + exports->AddressOfNameOrdinals);
  const auto* functions = reinterpret_cast<const DWORD*>(base + exports->AddressOfFunctions);
  for (DWORD i = 0; i < exports->NumberOfNames; ++i) {
    if (std::strcmp(reinterpret_cast<const char*>(base + names[i]), function) != 0) continue;
    const DWORD rva = functions[ordinals[i]];
    if (rva < dir.VirtualAddress || rva - dir.VirtualAddress >= dir.Size) return nullptr;
    return reinterpret_cast<const char*>(base + rva);
  }
  return nullptr;
}

std::wstring hook_dll() {
  std::string dll = wv2_vista_thread_hook.dll, function = wv2_vista_thread_hook.function;
  for (int hop = 0; hop < 4; ++hop) {
    HMODULE module = GetModuleHandleA(dll.c_str());
    const char* target = module != nullptr ? forwarder(module, function.c_str()) : nullptr;
    const char* dot = target != nullptr ? std::strrchr(target, '.') : nullptr;
    if (dot == nullptr || dot == target || dot[1] == '#' || dot[1] == 0) break;
    dll.assign(target, dot);
    dll += ".dll";
    function = dot + 1;
  }
  if (dll.size() > std::strlen(wv2_vista_thread_hook.dll)) dll = wv2_vista_thread_hook.dll;
  std::wstring name;
  for (const char c : dll) name += static_cast<wchar_t>(c >= 'A' && c <= 'Z' ? c + 32 : c);
  return name;
}

std::string stamp(const std::wstring& hook) {
  wv2::Digest digest;
  digest.add(hook.c_str());
  for (const wv2_vista_shim& shim : wv2_vista_shims) {
    DWORD size = 0;
    const BYTE* data = wv2::resource(shim.name, &size);
    if (data == nullptr || size == 0) return {};
    digest.add(shim.folder);
    digest.add(shim.name);
    digest.add(&size, sizeof size);
    digest.add(data, size);
  }
  for (const wv2_vista_patch& patch : wv2_vista_patches) {
    digest.add(patch.module);
    digest.add(&patch.offset, sizeof patch.offset);
    digest.add(patch.from);
    digest.add(patch.to);
  }
  return digest.text();
}

int rename_import(const std::wstring& folder, const wv2_vista_patch& patch, DWORD* win32) {
  const DWORD size = static_cast<DWORD>(std::strlen(patch.from) + 1);
  std::vector<char> was(patch.from, patch.from + size), now(size, '\0'), found(size);
  std::memcpy(now.data(), patch.to, std::strlen(patch.to));
  const std::wstring path = wv2::in(folder, patch.module);
  if (const int read = wv2::read_at(path, patch.offset, &found, win32); read != WV2_OK) return read;
  if (found == now) return WV2_OK;
  if (found != was) return WV2_ERROR_MISMATCH;
  return wv2::write_at(path, patch.offset, now, win32);
}

bool dll_name(const std::vector<char>& bytes) {
  const size_t count = bytes.size() / 2;
  std::wstring name;
  size_t i = 0;
  for (; i < count; ++i) {
    const wchar_t c = static_cast<wchar_t>(static_cast<unsigned char>(bytes[2 * i]) |
                                           static_cast<unsigned char>(bytes[2 * i + 1]) << 8);
    if (c == 0) break;
    const bool plain = (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'.' ||
                       c == L'_' || c == L'-';
    if (!plain) return false;
    name += c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c + 32) : c;
  }
  for (size_t j = i; j < count; ++j)
    if (bytes[2 * j] != 0 || bytes[2 * j + 1] != 0) return false;
  return i < count && name.size() > 4 && name.compare(name.size() - 4, 4, L".dll") == 0;
}

int name_hook(const std::wstring& folder, const std::wstring& hook, DWORD* win32) {
  const size_t chars = std::strlen(wv2_vista_thread_hook.dll) + 1;
  std::vector<char> found(chars * 2), now(chars * 2, '\0');
  for (size_t i = 0; i < hook.size(); ++i) {
    now[2 * i] = static_cast<char>(hook[i] & 0xFF);
    now[2 * i + 1] = static_cast<char>(hook[i] >> 8);
  }
  const std::wstring path = wv2::in(folder, wv2_vista_thread_hook.module);
  if (const int read = wv2::read_at(path, wv2_vista_thread_hook.offset, &found, win32); read != WV2_OK) return read;
  if (found == now) return WV2_OK;
  if (!dll_name(found)) return WV2_ERROR_MISMATCH;
  return wv2::write_at(path, wv2_vista_thread_hook.offset, now, win32);
}

int put_shim(const std::wstring& folder, const wv2_vista_shim& shim, DWORD* win32) {
  DWORD size = 0;
  const BYTE* data = wv2::resource(shim.name, &size);
  if (data == nullptr || size == 0) return WV2_ERROR_INTERNAL;
  return wv2::put_file(wv2::in(folder, shim.folder) + L"\\" + shim.name, data, size, win32);
}

int adapt(const std::wstring& folder, const std::string& digest, const std::wstring& hook, DWORD* win32) {
  for (const wv2_vista_shim& shim : wv2_vista_shims)
    wv2::remove_aside(wv2::in(folder, shim.folder) + L"\\" + shim.name);
  for (const wv2_vista_patch& patch : wv2_vista_patches)
    if (const int result = rename_import(folder, patch, win32); result != WV2_OK) return result;
  if (const int result = name_hook(folder, hook, win32); result != WV2_OK) return result;
  for (const wv2_vista_shim& shim : wv2_vista_shims)
    if (const int result = put_shim(folder, shim, win32); result != WV2_OK) return result;
  return wv2::write_file(folder + L"\\" + WV2_VISTA_MARKER, digest.data(), static_cast<DWORD>(digest.size()), win32);
}

}  // namespace

extern "C" int wv2_vista_adapt(const wchar_t* folder, DWORD* win32) {
  *win32 = 0;
  const std::wstring hook = hook_dll();
  const std::string digest = stamp(hook);
  return digest.empty() ? WV2_ERROR_INTERNAL : adapt(folder, digest, hook, win32);
}

extern "C" int wv2_vista_refresh(void) {
  return wv2_vista() && wv2::refresh(WV2_VISTA_MARKER, stamp(hook_dll()), wv2_vista_adapt);
}
