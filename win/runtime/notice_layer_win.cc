#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

extern "C" void* __w32_pe_open(const char* utf8_path);
extern "C" void* __w32_pe_symbol(void* module, const char* name);

namespace blox7::win32 {
namespace {

#define MS __attribute__((ms_abi))

using Handle = void*;

struct Point {
  int32_t x, y;
};
struct Size {
  int32_t cx, cy;
};
struct Rect {
  int32_t left, top, right, bottom;
};
struct BlendFunction {
  uint8_t operation, flags, constant_alpha, alpha_format;
};
struct BitmapInfo {
  uint32_t size;
  int32_t width, height;
  uint16_t planes, bit_count;
  uint32_t compression, image_size;
  int32_t x_pixels_per_meter, y_pixels_per_meter;
  uint32_t colors_used, colors_important;
  uint32_t colors[1];
};
struct WindowClass {
  uint32_t size, style;
  void* procedure;
  int32_t class_extra, window_extra;
  Handle instance, icon, cursor, background;
  const char16_t* menu_name;
  const char16_t* class_name;
  Handle small_icon;
};
static_assert(sizeof(BitmapInfo) == 44, "BITMAPINFO with one color");
static_assert(sizeof(WindowClass) == 80, "WNDCLASSEXW");

constexpr uint32_t kStyleExLayered = 0x00080000;
constexpr uint32_t kStyleExTransparent = 0x00000020;
constexpr uint32_t kStyleExToolWindow = 0x00000080;
constexpr uint32_t kStyleExNoActivate = 0x08000000;
constexpr uint32_t kStylePopup = 0x80000000;
constexpr int32_t kShowHide = 0;
constexpr int32_t kShowNoActivate = 4;
constexpr uint32_t kLayerAlpha = 2;
constexpr int32_t kLogPixelsY = 90;
constexpr int32_t kTransparentBackground = 1;
constexpr int32_t kSemiBold = 600;
constexpr uint32_t kAntialiasedQuality = 4;
constexpr uint32_t kTextWhite = 0x00FFFFFF;
constexpr char16_t kClassName[] = u"Blox7NoticeLayer";
constexpr char16_t kScreenshotText[] = u"Screenshot saved";
constexpr std::chrono::milliseconds kShowFor{2000};

struct Api {
  uint16_t(MS* RegisterClassExW)(const WindowClass*);
  Handle(MS* CreateWindowExW)(uint32_t, const char16_t*, const char16_t*, uint32_t, int32_t, int32_t,
                              int32_t, int32_t, Handle, Handle, Handle, void*);
  int32_t(MS* DestroyWindow)(Handle);
  int32_t(MS* ShowWindow)(Handle, int32_t);
  int32_t(MS* UpdateLayeredWindow)(Handle, Handle, Point*, Size*, Handle, Point*, uint32_t,
                                   BlendFunction*, uint32_t);
  int32_t(MS* GetClientRect)(Handle, Rect*);
  int32_t(MS* ClientToScreen)(Handle, Point*);
  int32_t(MS* IsIconic)(Handle);
  int32_t(MS* IsWindowVisible)(Handle);
  uint32_t(MS* GetDpiForWindow)(Handle);
  void* DefWindowProcW;
  Handle(MS* CreateCompatibleDC)(Handle);
  int32_t(MS* DeleteDC)(Handle);
  Handle(MS* CreateDIBSection)(Handle, const BitmapInfo*, uint32_t, void**, Handle, uint32_t);
  Handle(MS* SelectObject)(Handle, Handle);
  int32_t(MS* DeleteObject)(Handle);
  Handle(MS* CreateFontW)(int32_t, int32_t, int32_t, int32_t, int32_t, uint32_t, uint32_t, uint32_t,
                          uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, const char16_t*);
  int32_t(MS* GetTextExtentPoint32W)(Handle, const char16_t*, int32_t, Size*);
  int32_t(MS* TextOutW)(Handle, int32_t, int32_t, const char16_t*, int32_t);
  uint32_t(MS* SetTextColor)(Handle, uint32_t);
  int32_t(MS* SetBkMode)(Handle, int32_t);
  int32_t(MS* GetDeviceCaps)(Handle, int32_t);
  int32_t(MS* GdiFlush)();
  Handle(MS* GetModuleHandleW)(const char16_t*);

  template <typename T>
  static bool Find(void* module, const char* name, T* slot) {
    *slot = reinterpret_cast<T>(__w32_pe_symbol(module, name));
    return *slot != nullptr;
  }

  bool Load() {
    void* user32 = __w32_pe_open("user32.dll");
    void* gdi32 = __w32_pe_open("gdi32.dll");
    void* kernel32 = __w32_pe_open("kernel32.dll");
    if (user32 == nullptr || gdi32 == nullptr || kernel32 == nullptr) {
      return false;
    }
    Find(user32, "GetDpiForWindow", &GetDpiForWindow);
    return Find(user32, "RegisterClassExW", &RegisterClassExW) &&
           Find(user32, "CreateWindowExW", &CreateWindowExW) &&
           Find(user32, "DestroyWindow", &DestroyWindow) &&
           Find(user32, "ShowWindow", &ShowWindow) &&
           Find(user32, "UpdateLayeredWindow", &UpdateLayeredWindow) &&
           Find(user32, "GetClientRect", &GetClientRect) &&
           Find(user32, "ClientToScreen", &ClientToScreen) &&
           Find(user32, "IsIconic", &IsIconic) &&
           Find(user32, "IsWindowVisible", &IsWindowVisible) &&
           Find(user32, "DefWindowProcW", &DefWindowProcW) &&
           Find(gdi32, "CreateCompatibleDC", &CreateCompatibleDC) &&
           Find(gdi32, "DeleteDC", &DeleteDC) &&
           Find(gdi32, "CreateDIBSection", &CreateDIBSection) &&
           Find(gdi32, "SelectObject", &SelectObject) &&
           Find(gdi32, "DeleteObject", &DeleteObject) &&
           Find(gdi32, "CreateFontW", &CreateFontW) &&
           Find(gdi32, "GetTextExtentPoint32W", &GetTextExtentPoint32W) &&
           Find(gdi32, "TextOutW", &TextOutW) &&
           Find(gdi32, "SetTextColor", &SetTextColor) &&
           Find(gdi32, "SetBkMode", &SetBkMode) &&
           Find(gdi32, "GetDeviceCaps", &GetDeviceCaps) &&
           Find(gdi32, "GdiFlush", &GdiFlush) &&
           Find(kernel32, "GetModuleHandleW", &GetModuleHandleW);
  }
};

struct Layer {
  Api api{};
  bool loaded = false;
  bool failed = false;
  bool registered = false;
  Handle window = nullptr;
  Handle owner = nullptr;
  Handle dc = nullptr;
  Handle bitmap = nullptr;
  Handle previous_bitmap = nullptr;
  Size size{};
  Point position{};
  uint32_t dpi = 0;
  bool shown = false;
};

Layer g_layer;
std::atomic<int64_t> g_show_until{0};

int64_t Now() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

void Fail(const char* what) {
  if (!g_layer.failed) {
    std::fprintf(stderr, "  [notice-layer] %s: saved screenshots are not announced\n", what);
  }
  g_layer.failed = true;
}

void Hide() {
  Layer& layer = g_layer;
  if (layer.window != nullptr && layer.shown) {
    layer.api.ShowWindow(layer.window, kShowHide);
  }
  layer.shown = false;
}

void ReleaseBitmap() {
  Layer& layer = g_layer;
  if (layer.bitmap != nullptr) {
    layer.api.SelectObject(layer.dc, layer.previous_bitmap);
    layer.api.DeleteObject(layer.bitmap);
  }
  layer.bitmap = nullptr;
  layer.previous_bitmap = nullptr;
  layer.size = {};
  layer.dpi = 0;
}

bool EnsureWindow(Handle owner) {
  Layer& layer = g_layer;
  if (layer.window != nullptr && layer.owner == owner) {
    return true;
  }
  if (layer.window != nullptr) {
    layer.api.DestroyWindow(layer.window);
    layer.window = nullptr;
    layer.shown = false;
  }
  Handle instance = layer.api.GetModuleHandleW(nullptr);
  if (!layer.registered) {
    WindowClass window_class{};
    window_class.size = sizeof window_class;
    window_class.procedure = layer.api.DefWindowProcW;
    window_class.instance = instance;
    window_class.class_name = kClassName;
    layer.registered = layer.api.RegisterClassExW(&window_class) != 0;
    if (!layer.registered) {
      Fail("RegisterClassExW failed");
      return false;
    }
  }
  layer.window = layer.api.CreateWindowExW(
      kStyleExLayered | kStyleExTransparent | kStyleExToolWindow | kStyleExNoActivate, kClassName,
      u"", kStylePopup, 0, 0, 1, 1, owner, nullptr, instance, nullptr);
  if (layer.window == nullptr) {
    Fail("CreateWindowExW failed");
    return false;
  }
  layer.owner = owner;
  return true;
}

uint32_t WindowDpi(Handle window) {
  Layer& layer = g_layer;
  uint32_t dpi = layer.api.GetDpiForWindow != nullptr ? layer.api.GetDpiForWindow(window) : 0;
  if (dpi == 0) {
    dpi = static_cast<uint32_t>(std::max(0, layer.api.GetDeviceCaps(layer.dc, kLogPixelsY)));
  }
  return dpi == 0 ? 96 : dpi;
}

float RoundedCoverage(int32_t x, int32_t y, int32_t width, int32_t height, float radius) {
  const float px = static_cast<float>(x) + 0.5F;
  const float py = static_cast<float>(y) + 0.5F;
  const float dx = std::max({radius - px, 0.0F, px - (static_cast<float>(width) - radius)});
  const float dy = std::max({radius - py, 0.0F, py - (static_cast<float>(height) - radius)});
  if (dx <= 0.0F || dy <= 0.0F) {
    return 1.0F;
  }
  return std::clamp(radius - std::sqrt(dx * dx + dy * dy) + 0.5F, 0.0F, 1.0F);
}

bool Paint(uint32_t dpi) {
  Layer& layer = g_layer;
  if (layer.bitmap != nullptr && layer.dpi == dpi) {
    return true;
  }
  ReleaseBitmap();
  const int32_t font_height = static_cast<int32_t>(std::lround(16.0 * dpi / 96.0));
  Handle font = layer.api.CreateFontW(-font_height, 0, 0, 0, kSemiBold, 0, 0, 0, 0, 0, 0,
                                      kAntialiasedQuality, 0, u"Segoe UI");
  if (font == nullptr) {
    Fail("CreateFontW failed");
    return false;
  }
  Handle previous_font = layer.api.SelectObject(layer.dc, font);
  const int32_t length = static_cast<int32_t>(sizeof kScreenshotText / sizeof kScreenshotText[0]) - 1;
  Size text{};
  const bool measured = layer.api.GetTextExtentPoint32W(layer.dc, kScreenshotText, length, &text) != 0;
  const int32_t pad_x = font_height;
  const int32_t pad_y = (font_height * 3 + 3) / 5;
  const Size size{text.cx + pad_x * 2, text.cy + pad_y * 2};
  void* pixels = nullptr;
  if (measured && size.cx > 0 && size.cy > 0) {
    BitmapInfo info{};
    info.size = 40;
    info.width = size.cx;
    info.height = -size.cy;
    info.planes = 1;
    info.bit_count = 32;
    layer.bitmap = layer.api.CreateDIBSection(layer.dc, &info, 0, &pixels, nullptr, 0);
  }
  if (layer.bitmap == nullptr || pixels == nullptr) {
    layer.bitmap = nullptr;
    layer.api.SelectObject(layer.dc, previous_font);
    layer.api.DeleteObject(font);
    Fail(measured ? "CreateDIBSection failed" : "GetTextExtentPoint32W failed");
    return false;
  }
  layer.previous_bitmap = layer.api.SelectObject(layer.dc, layer.bitmap);
  uint8_t* bits = static_cast<uint8_t*>(pixels);
  std::memset(bits, 0, static_cast<std::size_t>(size.cx) * size.cy * 4);
  layer.api.SetBkMode(layer.dc, kTransparentBackground);
  layer.api.SetTextColor(layer.dc, kTextWhite);
  layer.api.TextOutW(layer.dc, pad_x, pad_y, kScreenshotText, length);
  layer.api.GdiFlush();
  layer.api.SelectObject(layer.dc, previous_font);
  layer.api.DeleteObject(font);
  const float radius = static_cast<float>(font_height) * 0.5F;
  constexpr float kBackgroundAlpha = 0.8F;
  constexpr float kBackgroundShade = 0.1F;
  for (int32_t y = 0; y < size.cy; ++y) {
    for (int32_t x = 0; x < size.cx; ++x) {
      uint8_t* pixel = bits + (static_cast<std::size_t>(y) * size.cx + x) * 4;
      const float ink = std::max({pixel[0], pixel[1], pixel[2]}) / 255.0F;
      const float back = RoundedCoverage(x, y, size.cx, size.cy, radius) * kBackgroundAlpha;
      const float alpha = ink + back * (1.0F - ink);
      const float color = ink + kBackgroundShade * back * (1.0F - ink);
      const uint8_t value = static_cast<uint8_t>(std::lround(std::clamp(color, 0.0F, 1.0F) * 255.0F));
      pixel[0] = value;
      pixel[1] = value;
      pixel[2] = value;
      pixel[3] = static_cast<uint8_t>(std::lround(std::clamp(alpha, 0.0F, 1.0F) * 255.0F));
    }
  }
  layer.size = size;
  layer.dpi = dpi;
  return true;
}

}  // namespace

void RequestScreenshotNotice() {
  g_show_until.store(Now() + kShowFor.count(), std::memory_order_release);
}

void UpdateNoticeLayer(void* game_window) {
  Layer& layer = g_layer;
  const int64_t until = g_show_until.load(std::memory_order_acquire);
  if (until == 0 && !layer.shown) {
    return;
  }
  if (until == 0 || Now() >= until || layer.failed || game_window == nullptr) {
    Hide();
    int64_t expected = until;
    g_show_until.compare_exchange_strong(expected, 0, std::memory_order_acq_rel);
    return;
  }
  if (!layer.loaded) {
    if (!layer.api.Load()) {
      Fail("user32 or gdi32 functions are missing");
      return;
    }
    layer.loaded = true;
  }
  if (layer.api.IsIconic(game_window) || !layer.api.IsWindowVisible(game_window)) {
    Hide();
    return;
  }
  if (!EnsureWindow(game_window)) {
    return;
  }
  if (layer.dc == nullptr) {
    layer.dc = layer.api.CreateCompatibleDC(nullptr);
    if (layer.dc == nullptr) {
      Fail("CreateCompatibleDC failed");
      return;
    }
  }
  const uint32_t dpi = WindowDpi(game_window);
  const bool repaint = layer.bitmap == nullptr || layer.dpi != dpi;
  if (!Paint(dpi)) {
    return;
  }
  Rect client{};
  if (!layer.api.GetClientRect(game_window, &client) || client.right <= 0 || client.bottom <= 0) {
    Hide();
    return;
  }
  const int32_t margin = static_cast<int32_t>(std::lround(24.0 * dpi / 96.0));
  Point position{client.right - layer.size.cx - margin, client.bottom - layer.size.cy - margin};
  if (!layer.api.ClientToScreen(game_window, &position)) {
    Hide();
    return;
  }
  if (layer.shown && !repaint && position.x == layer.position.x && position.y == layer.position.y) {
    return;
  }
  Size size = layer.size;
  Point origin{0, 0};
  BlendFunction blend{0, 0, 255, 1};
  if (!layer.api.UpdateLayeredWindow(layer.window, nullptr, &position, &size, layer.dc, &origin, 0,
                                     &blend, kLayerAlpha)) {
    Fail("UpdateLayeredWindow failed");
    Hide();
    return;
  }
  layer.position = position;
  if (!layer.shown) {
    layer.api.ShowWindow(layer.window, kShowNoActivate);
    layer.shown = true;
  }
}

void DestroyNoticeLayer() {
  Layer& layer = g_layer;
  g_show_until.store(0, std::memory_order_release);
  if (!layer.loaded) {
    return;
  }
  Hide();
  ReleaseBitmap();
  if (layer.dc != nullptr) {
    layer.api.DeleteDC(layer.dc);
    layer.dc = nullptr;
  }
  if (layer.window != nullptr) {
    layer.api.DestroyWindow(layer.window);
    layer.window = nullptr;
  }
  layer.owner = nullptr;
}

}  // namespace blox7::win32
