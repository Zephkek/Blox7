#include "picture.h"

#include <objidl.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "blox7.h"

namespace blox7 {
namespace {

using Image = void*;

constexpr GUID kPngFormat = {0xB96B3CAF, 0x0728, 0x11D3, {0x9D, 0x7B, 0x00, 0x00, 0xF8, 0x1E, 0xF3, 0x2E}};
constexpr CLSID kPngEncoder = {0x557CF406, 0x1A04, 0x11D3, {0x9A, 0x73, 0x00, 0x00, 0xF8, 0x1E, 0xF3, 0x2E}};
constexpr INT kArgb = 0x26200A, kRgb = 0x22009;
constexpr UINT kRead = 1;

struct Startup {
  UINT version = 1;
  void* debug = nullptr;
  BOOL no_thread = FALSE, no_codecs = FALSE;
};

struct Locked {
  UINT width, height;
  INT stride, format;
  void* bits;
  UINT_PTR reserved;
};

struct GdiPlus {
  int(WINAPI* start)(ULONG_PTR*, const Startup*, void*);
  int(WINAPI* from_file)(const wchar_t*, Image*);
  int(WINAPI* from_stream)(IStream*, Image*);
  int(WINAPI* from_memory)(INT, INT, INT, INT, BYTE*, Image*);
  int(WINAPI* format)(Image, GUID*);
  int(WINAPI* width)(Image, UINT*);
  int(WINAPI* height)(Image, UINT*);
  int(WINAPI* lock)(Image, const INT*, UINT, INT, Locked*);
  int(WINAPI* unlock)(Image, Locked*);
  int(WINAPI* save)(Image, const wchar_t*, const CLSID*, const void*);
  int(WINAPI* drop)(Image);
};

const GdiPlus* gdiplus() {
  static GdiPlus calls;
  static const bool ready = [] {
    HMODULE dll = LoadLibraryW(L"gdiplus.dll");
    const auto get = [dll](auto& call, const char* name) {
      call = dll ? reinterpret_cast<std::remove_reference_t<decltype(call)>>(reinterpret_cast<void*>(GetProcAddress(dll, name))) : nullptr;
      return call != nullptr;
    };
    ULONG_PTR token = 0;
    const Startup startup;
    return get(calls.start, "GdiplusStartup") && get(calls.from_file, "GdipCreateBitmapFromFile") &&
           get(calls.from_stream, "GdipCreateBitmapFromStream") && get(calls.from_memory, "GdipCreateBitmapFromScan0") &&
           get(calls.format, "GdipGetImageRawFormat") && get(calls.width, "GdipGetImageWidth") && get(calls.height, "GdipGetImageHeight") &&
           get(calls.lock, "GdipBitmapLockBits") && get(calls.unlock, "GdipBitmapUnlockBits") && get(calls.save, "GdipSaveImageToFile") &&
           get(calls.drop, "GdipDisposeImage") && calls.start(&token, &startup, nullptr) == 0;
  }();
  return ready ? &calls : nullptr;
}

bool read_image(const GdiPlus& gdi, Image image, Picture* picture) {
  UINT width = 0, height = 0;
  GUID format{};
  Locked locked{};
  if (gdi.width(image, &width) || gdi.height(image, &height) || !width || !height || gdi.format(image, &format)) return false;
  const INT all[4] = {0, 0, static_cast<INT>(width), static_cast<INT>(height)};
  if (gdi.lock(image, all, kRead, kArgb, &locked)) return false;
  picture->width = static_cast<int>(width);
  picture->height = static_cast<int>(height);
  picture->png = format == kPngFormat;
  picture->pixels.resize(size_t{width} * height);
  for (UINT y = 0; y < height; ++y)
    std::memcpy(&picture->pixels[size_t{y} * width], static_cast<const BYTE*>(locked.bits) + static_cast<ptrdiff_t>(y) * locked.stride, size_t{width} * 4);
  gdi.unlock(image, &locked);
  return true;
}

#pragma pack(push, 1)
struct IconEntry {
  BYTE width, height, colors, zero;
  WORD planes, bits;
  DWORD size, offset;
};
#pragma pack(pop)

bool read_icon_pixels(const std::vector<BYTE>& data, const IconEntry& entry, Picture* picture) {
  HICON icon = CreateIconFromResourceEx(const_cast<BYTE*>(data.data()) + entry.offset, entry.size, TRUE, 0x00030000, 0, 0, LR_DEFAULTCOLOR);
  ICONINFO info{};
  BITMAP shape{};
  bool ok = false;
  if (icon && GetIconInfo(icon, &info) && info.hbmColor && GetObjectW(info.hbmColor, sizeof shape, &shape)) {
    BITMAPINFO bits{};
    bits.bmiHeader.biSize = sizeof bits.bmiHeader;
    bits.bmiHeader.biWidth = shape.bmWidth;
    bits.bmiHeader.biHeight = -shape.bmHeight;
    bits.bmiHeader.biPlanes = 1;
    bits.bmiHeader.biBitCount = 32;
    const size_t count = static_cast<size_t>(shape.bmWidth) * static_cast<size_t>(shape.bmHeight);
    std::vector<uint32_t> mask(count);
    picture->pixels.resize(count);
    HDC dc = GetDC(nullptr);
    ok = GetDIBits(dc, info.hbmColor, 0, static_cast<UINT>(shape.bmHeight), picture->pixels.data(), &bits, DIB_RGB_COLORS) &&
         GetDIBits(dc, info.hbmMask, 0, static_cast<UINT>(shape.bmHeight), mask.data(), &bits, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    picture->width = shape.bmWidth;
    picture->height = shape.bmHeight;
    if (std::none_of(picture->pixels.begin(), picture->pixels.end(), [](uint32_t p) { return p >> 24; }))
      for (size_t i = 0; i < count; ++i) picture->pixels[i] = mask[i] & 0xFFFFFF ? 0 : picture->pixels[i] | 0xFF000000u;
  }
  if (info.hbmColor) DeleteObject(info.hbmColor);
  if (info.hbmMask) DeleteObject(info.hbmMask);
  if (icon) DestroyIcon(icon);
  return ok;
}

bool read_stream(const GdiPlus& gdi, const BYTE* bytes, size_t size, Picture* picture) {
  HMODULE ole = system_library(L"ole32.dll");
  using CreateStream = HRESULT(WINAPI*)(HGLOBAL, BOOL, IStream**);
  const auto create = ole ? reinterpret_cast<CreateStream>(reinterpret_cast<void*>(GetProcAddress(ole, "CreateStreamOnHGlobal"))) : nullptr;
  IStream* stream = nullptr;
  Image image = nullptr;
  ULONG done = 0;
  const bool ok = create && SUCCEEDED(create(nullptr, TRUE, &stream)) && SUCCEEDED(stream->Write(bytes, static_cast<ULONG>(size), &done)) &&
                  SUCCEEDED(stream->Seek({}, STREAM_SEEK_SET, nullptr)) && gdi.from_stream(stream, &image) == 0 && read_image(gdi, image, picture);
  if (image) gdi.drop(image);
  release(stream);
  return ok;
}

std::vector<BYTE> read_bytes(const std::wstring& file) {
  std::vector<BYTE> data;
  HANDLE handle = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  LARGE_INTEGER size{};
  if (handle == INVALID_HANDLE_VALUE) return data;
  if (GetFileSizeEx(handle, &size) && size.QuadPart > 0 && size.QuadPart < (64 << 20)) {
    data.resize(static_cast<size_t>(size.QuadPart));
    DWORD got = 0;
    if (!ReadFile(handle, data.data(), static_cast<DWORD>(data.size()), &got, nullptr)) got = 0;
    data.resize(got);
  }
  CloseHandle(handle);
  return data;
}

bool read_icon(const GdiPlus& gdi, const std::vector<BYTE>& data, Picture* picture) {
  WORD count = 0;
  std::memcpy(&count, &data[4], sizeof count);
  std::vector<IconEntry> entries;
  for (size_t i = 0, at = 6; i < count && at + sizeof(IconEntry) <= data.size(); ++i, at += sizeof(IconEntry)) {
    IconEntry entry;
    std::memcpy(&entry, &data[at], sizeof entry);
    if (entry.size >= 40 && entry.offset <= data.size() && entry.size <= data.size() - entry.offset) entries.push_back(entry);
  }
  const auto side = [](const IconEntry& entry) { return entry.width ? int{entry.width} : 256; };
  std::stable_sort(entries.begin(), entries.end(), [&](const IconEntry& a, const IconEntry& b) {
    return side(a) != side(b) ? side(a) > side(b) : a.bits > b.bits;
  });
  for (const IconEntry& entry : entries) {
    const BYTE* bytes = &data[entry.offset];
    if (std::memcmp(bytes, "\x89PNG", 4) == 0 ? read_stream(gdi, bytes, entry.size, picture) : read_icon_pixels(data, entry, picture)) {
      picture->png = false;
      return true;
    }
  }
  return false;
}

}  // namespace

bool read_picture(const std::wstring& file, Picture* picture) {
  const GdiPlus* gdi = gdiplus();
  const std::vector<BYTE> data = read_bytes(file);
  if (!gdi || data.size() < 6) return false;
  return std::memcmp(data.data(), "\0\0\1\0", 4) == 0 ? read_icon(*gdi, data, picture) : read_stream(*gdi, data.data(), data.size(), picture);
}

Picture scaled(const Picture& from, int width, int height) {
  Picture to;
  to.width = width;
  to.height = height;
  to.pixels.resize(static_cast<size_t>(width) * static_cast<size_t>(height));
  const double step_x = static_cast<double>(from.width) / width, step_y = static_cast<double>(from.height) / height;
  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x) {
      const double left = x * step_x, right = std::min<double>(from.width, left + step_x), top = y * step_y, bottom = std::min<double>(from.height, top + step_y);
      double sum[4] = {}, whole = 0;
      for (int v = static_cast<int>(top); v < bottom; ++v)
        for (int u = static_cast<int>(left); u < right; ++u) {
          const double part = (std::min(right, u + 1.0) - std::max(left, double(u))) * (std::min(bottom, v + 1.0) - std::max(top, double(v)));
          const uint32_t pixel = from.pixels[static_cast<size_t>(v) * static_cast<size_t>(from.width) + static_cast<size_t>(u)];
          const double alpha = part * (pixel >> 24);
          for (int i = 0; i < 3; ++i) sum[i] += alpha * (pixel >> (i * 8) & 0xFF);
          sum[3] += alpha;
          whole += part;
        }
      uint32_t out = static_cast<uint32_t>(std::lround(whole > 0 ? sum[3] / whole : 0)) << 24;
      for (int i = 0; i < 3 && sum[3] > 0; ++i) out |= static_cast<uint32_t>(std::lround(sum[i] / sum[3])) << (i * 8);
      to.pixels[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)] = out;
    }
  return to;
}

bool write_png(const std::wstring& file, const uint32_t* pixels, int width, int height, bool see_through) {
  const GdiPlus* gdi = gdiplus();
  Image image = nullptr;
  if (!gdi) return false;
  auto* bytes = const_cast<BYTE*>(reinterpret_cast<const BYTE*>(pixels));
  const bool ok = gdi->from_memory(width, height, width * 4, see_through ? kArgb : kRgb, bytes, &image) == 0 &&
                  gdi->save(image, file.c_str(), &kPngEncoder, nullptr) == 0;
  if (image) gdi->drop(image);
  return ok;
}

}  // namespace blox7
