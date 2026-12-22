#ifndef BLOX7_WV2ADAPT_H
#define BLOX7_WV2ADAPT_H

#include <windows.h>

#include <bearssl_hash.h>

#include <string>
#include <vector>

namespace wv2 {

class Digest {
 public:
  Digest() { br_sha256_init(&hash_); }
  void add(const void* data, size_t size) { br_sha256_update(&hash_, data, size); }
  void add(const char* text);
  void add(const wchar_t* text);
  std::string text() const;

 private:
  br_sha256_context hash_;
};

std::wstring in(const std::wstring& folder, const wchar_t* sub);
const BYTE* resource(const wchar_t* name, DWORD* size);
int blocked(DWORD* win32);
int read_at(const std::wstring& path, unsigned offset, std::vector<char>* found, DWORD* win32);
int write_at(const std::wstring& path, unsigned offset, const std::vector<char>& data, DWORD* win32);
int write_file(const std::wstring& path, const void* data, DWORD size, DWORD* win32);
int put_file(const std::wstring& path, const BYTE* data, DWORD size, DWORD* win32);
void remove_aside(const std::wstring& path);
std::string read_marker(const std::wstring& path);
int refresh(const wchar_t* marker, const std::string& digest, int (*adapt)(const wchar_t* folder, DWORD* win32));

}  // namespace wv2

#endif
