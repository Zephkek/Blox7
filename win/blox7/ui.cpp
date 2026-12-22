#include <d2d1.h>
#include <dwrite.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wincodec.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cwchar>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../webview2/wv2setup.h"
#include "blox7.h"
#include "forced_flags.h"

namespace blox7 {
namespace {

constexpr wchar_t kMainClass[] = L"Blox7.Launcher";
constexpr wchar_t kDialogClass[] = L"Blox7.Settings";
constexpr wchar_t kWarpLabel[] = L"WARP (CPU rendering, slow)";
constexpr UINT kUnpackProgress = WM_APP + 1;
constexpr UINT kUnpackDone = WM_APP + 2;
constexpr UINT kSelfUpdated = WM_APP + 3;
constexpr UINT kCrashRecord = WM_APP + 4;
constexpr UINT kCacheCounted = WM_APP + 5;
constexpr UINT kCacheCleared = WM_APP + 6;
constexpr UINT kDirect3D9Checked = WM_APP + 7;
constexpr UINT_PTR kAnimTimer = 1;
constexpr UINT_PTR kWatchTimer = 2;
constexpr UINT_PTR kCaretTimer = 3;
constexpr UINT_PTR kWebView2Timer = 4;
constexpr UINT_PTR kVisitTimer = 5;
constexpr ULONGLONG kQuietStartMs = 2000;
constexpr UINT kAboutCommand = 0x0010;

constexpr float kMargin = 11, kMainWidth = 460, kCommandHeight = 45;
constexpr float kDialogWidth = 490, kDialogHeight = 380, kTabHeight = 21;
constexpr float kButtonWidth = 75, kButtonHeight = 23, kGap = 7;
constexpr float kAdvancedWidth = 520, kAdvancedHeight = 288;
constexpr float kStatusWidth = kMainWidth - 62 - kMargin;
constexpr int kSlowestRate = 10, kFastestRate = 1000;
constexpr int kVulkanItem = 0, kGlesItem = 1, kAngleItem = 2, kDirect3D9Item = kDirect3D9Included ? 3 : 4, kWarpItem = kDirect3D9Included ? 4 : 3;

constexpr uint32_t kWhite = 0xFFFFFF, kBlack = 0x000000;

struct Palette {
  bool dark;
  uint32_t window, face, separator, instruction, text, secondary, disabled, link, link_hot, highlight, error;
  uint32_t group_edge, tab_edge, list_edge, box_edge, header_text;
};

constexpr Palette kLight{.dark = false, .window = 0xFFFFFF, .face = 0xF0F0F0, .separator = 0xDFDFDF,
                         .instruction = 0x003399, .text = 0x000000, .secondary = 0x5D5D5D, .disabled = 0x838383,
                         .link = 0x0066CC, .link_hot = 0x3399FF, .highlight = 0x3399FF, .error = 0xC42B1C,
                         .group_edge = 0xD5DFE5, .tab_edge = 0x898C95, .list_edge = 0x828790, .box_edge = 0xABADB3,
                         .header_text = 0x4C607A};
constexpr Palette kDark{.dark = true, .window = 0x202020, .face = 0x2B2B2B, .separator = 0x383838,
                        .instruction = 0x75B6F0, .text = 0xF0F0F0, .secondary = 0xA3A3A3, .disabled = 0x6E6E6E,
                        .link = 0x5CAEF5, .link_hot = 0x8FCBFF, .highlight = 0x2E78C7, .error = 0xF4776B,
                        .group_edge = 0x45484C, .tab_edge = 0x5A5D63, .list_edge = 0x5A5D63, .box_edge = 0x55585E,
                        .header_text = 0xA8B4C4};
Palette theme = kLight;

uint32_t tone(uint32_t light, uint32_t dark) { return theme.dark ? dark : light; }

D2D1_COLOR_F rgb(uint32_t hex, float alpha = 1.0f) { return D2D1::ColorF(hex, alpha); }
D2D1_RECT_F rect(float x, float y, float w, float h) { return D2D1::RectF(x, y, x + w, y + h); }
D2D1_RECT_F inset(const D2D1_RECT_F& r, float by) { return D2D1::RectF(r.left + by, r.top + by, r.right - by, r.bottom - by); }
D2D1_POINT_2F pt(float x, float y) { return D2D1::Point2F(x, y); }
bool inside(const D2D1_RECT_F& r, float x, float y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }
float smooth(float t) { return t * t * (3 - 2 * t); }

uint32_t mix(uint32_t a, uint32_t b, float t) {
  uint32_t out = 0;
  for (int shift = 0; shift <= 16; shift += 8) {
    const float x = static_cast<float>((a >> shift) & 0xFF), y = static_cast<float>((b >> shift) & 0xFF);
    out |= static_cast<uint32_t>(std::lround(x + (y - x) * t)) << shift;
  }
  return out;
}

enum class Stage { Unpacking, Ready, Launching, Running, Failed };
enum class Tab { Graphics, Display, Effects, Mods, Captures, Performance, Flags, Device, About };
enum class Look { Normal, Hot, Pressed, Disabled };
enum class Glyph { Phone, Pc };
enum class Cursor { Arrow, Hand, Beam };

enum : int {
  kPlayButton = 1,
  kSettingsButton,
  kDetailsButton,
  kOkButton,
  kCancelButton,
  kApplyButton,
  kAddFlag,
  kRemoveFlag,
  kNameField,
  kValueField,
  kFindField,
  kImportFlags,
  kExportFlags,
  kResetFlags,
  kDataLink,
  kLogsLink,
  kLicensesLink,
  kBrowseShader,
  kRemoveShader,
  kScreenshotsFolder,
  kVideosFolder,
  kScreenshotsLink,
  kVideosLink,
  kDefaultFoldersLink,
  kArrowBrowse,
  kArrowRemove,
  kHandBrowse,
  kHandRemove,
  kFontBrowse,
  kFontRemove,
  kTitleField,
  kIconBrowse,
  kIconRemove,
  kModsLink,
  kWebView2Link,
  kAdvancedButton,
  kAdvancedOk,
  kAdvancedCancel,
  kAdvancedReset,
  kDiscordLink,
  kRateField,
  kClearCache,
  kTabFirst = 100,
  kFlagRowFirst = 200,
  kBackdrop = 899,
  kPopupFirst = 900,
  kOptionFirst = 1000,
  kStateFirst = 1 << 20,
};

enum Control : int {
  kRenderer,
  kQuality,
  kRenderScale,
  kGpu,
  kWindowSize,
  kFullscreen,
  kUiScale,
  kRefresh,
  kFrameRate,
  kVsync,
  kWorkers,
  kThreadedRendering,
  kProfile,
  kEffects,
  kSharpen,
  kVibrance,
  kContrast,
  kBrightness,
  kFxaa,
  kJoinLinks,
  kRobloxShortcut,
  kCaptureSize,
  kCaptureRate,
  kCaptureQuality,
  kCaptureEncoder,
  kSelfUpdate,
  kDateLink,
  kDriverLink,
  kAeroOff,
  kTextures,
  kPageFileLink,
  kTheme,
  kAdvancedFirst = 40,
};

constexpr int option_id(Control control, size_t option) { return kOptionFirst + control * 100 + static_cast<int>(option); }

constexpr struct {
  Tab tab;
  const wchar_t* label;
} kTabs[] = {{Tab::Graphics, L"Graphics"},       {Tab::Display, L"Display"}, {Tab::Effects, L"Effects"},
             {Tab::Mods, L"Mods"},               {Tab::Captures, L"Captures"},
             {Tab::Performance, L"Performance"}, {Tab::Flags, L"Flags"},
             {Tab::Device, L"Device"},           {Tab::About, L"About"}};

struct Spring {
  float value = 0, target = 0;
};

struct Hit {
  D2D1_RECT_F area;
  int id;
  std::function<void()> action;
  Cursor cursor;
  std::function<void(float)> drag;
};

struct Stop {
  float at;
  uint32_t color;
  float alpha = 1;
};

struct Popup {
  bool active = false;
  D2D1_RECT_F anchor{};
  std::vector<std::wstring> labels;
  size_t selected = 0;
  std::function<void(size_t)> pick;
};

struct Fonts {
  IDWriteTextFormat *body = nullptr, *centered = nullptr, *field = nullptr, *instruction = nullptr, *paragraph = nullptr,
                    *mono = nullptr;
};

struct Mask {
  ID2D1Bitmap* bitmap = nullptr;
  D2D1_RECT_F at{};
};

struct Canvas {
  HWND hwnd = nullptr;
  float dpi = 96, width = 0, height = 0;
  ID2D1RenderTarget* rt = nullptr;
  ID2D1HwndRenderTarget* window_rt = nullptr;
  ID2D1SolidColorBrush* brush = nullptr;
  std::map<uint64_t, ID2D1LinearGradientBrush*> gradients;
  std::unordered_map<std::wstring, std::vector<Mask>> masks;
  std::vector<Hit> hits;
  std::map<int, Spring> springs;
  Popup popup;
  int open_combo = -1, hot = 0, pressed = 0;
  float mouse_x = -1, mouse_y = -1;
  bool tracking = false, timer_on = false, active = false;
  ULONGLONG last_tick = 0;
  void (*draw)() = nullptr;
  std::function<void(float)> drag;
};

struct App {
  Paths paths;
  OsInfo os;
  Settings settings, pending;
  std::vector<FastFlag> flags;
  std::vector<GpuChoice> gpus;
  std::vector<DeviceChoice> devices;
  std::vector<int> rates;
  int monitor_hz = 60, screen_w = 1920, screen_h = 1080;
  SIZE client{};

  ID2D1Factory* d2d = nullptr;
  IDWriteFactory* dw = nullptr;
  IDWriteRenderingParams* text_params = nullptr;
  bool glyph_text = false;
  bool text_checked = false;
  ID2D1StrokeStyle* round = nullptr;
  ID2D1PathGeometry* logo[4] = {};
  ID2D1PathGeometry* discord = nullptr;
  Fonts fonts;
  Canvas main, dialog, advanced;
  Settings advanced_before;
  bool advanced_dirty_before = false;
  bool fullscreen_before = false;

  Stage stage = Stage::Ready;
  std::atomic<double> unpacked{0};
  bool repairing = false;
  std::wstring version, backend, detail, waiting_version, fallback_reason;
  bool vulkan_driver = true;
  bool direct3d9_held = false;
  Direct3D9Support direct3d9;
  std::vector<std::wstring> error_lines;
  std::wstring wrong_date, unpack_error, removed;
  bool gpu_too_old = false;
  std::wstring gpu_trouble, driver_link;
  bool low_memory = false;
  bool test_start_died = false;
  uint64_t memory_peak = 0;
  std::wstring link;
  DWORD exit_code = 0;
  bool details = false;
  float clock = 0;

  Tab tab = Tab::Graphics;
  bool dirty = false;
  std::wstring name_text, value_text, find_text, rate_text, rate_kept, flag_message;
  bool flag_error = false, custom_rate = false;
  int focus = 0;
  size_t caret = 0;
  bool caret_on = true;
  int flag_selected = -1;
  int flag_scroll = 0;
  D2D1_RECT_F flag_list_area{};
  std::wstring shader_error;
  std::wstring mod_error[4];
  HANDLE single = nullptr;
  uint64_t cache_bytes = 0;
  bool cache_known = false, clearing = false;

  PROCESS_INFORMATION child{};
  bool window_seen = false;
  bool fallback_run = false;
  const wchar_t* fallback_name = L"";
  bool followed = false;
  bool visiting = false;
  bool minimized_by_us = false;
  FILETIME launched{}, ended{};
  UpdateState update;
  unsigned runs = 0;
  bool crashed = false;
  std::wstring crash_module;
  std::wstring fatal;

  wv2_status webview2{};
  bool webview2_job = false;
  ULONGLONG webview2_wait = 0, webview2_ready = 0, webview2_failure = 0;
};

App g;
Canvas* c = &g.main;
std::unordered_map<std::wstring, std::wstring> g_fitted;

void launch();
void open_settings(Tab tab);
void open_advanced();
HWND create_window(Canvas& canvas, const wchar_t* klass, const wchar_t* title, DWORD style, DWORD ex_style, float width,
                   float height, HWND owner);

IDWriteTextFormat* make_font(float size, DWRITE_FONT_WEIGHT weight, DWRITE_TEXT_ALIGNMENT align, bool middle, bool single_line,
                             const wchar_t* family = L"Segoe UI") {
  IDWriteTextFormat* format = nullptr;
  if (FAILED(g.dw->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size,
                                    L"en-us", &format)))
    return nullptr;
  format->SetTextAlignment(align);
  if (middle) format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
  if (single_line) {
    format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    IDWriteInlineObject* dots = nullptr;
    if (SUCCEEDED(g.dw->CreateEllipsisTrimmingSign(format, &dots))) {
      DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
      format->SetTrimming(&trimming, dots);
      dots->Release();
    }
  }
  return format;
}

void create_fonts() {
  g_fitted.clear();
  constexpr auto lead = DWRITE_TEXT_ALIGNMENT_LEADING;
  constexpr auto normal = DWRITE_FONT_WEIGHT_NORMAL;
  Fonts& f = g.fonts;
  f.body = make_font(12, normal, lead, false, true);
  f.centered = make_font(12, normal, DWRITE_TEXT_ALIGNMENT_CENTER, true, true);
  f.field = make_font(12, normal, lead, true, true);
  f.instruction = make_font(16, normal, lead, false, true);
  f.paragraph = make_font(12, normal, lead, false, false);
  if (f.paragraph) f.paragraph->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, 15, 12);
  f.mono = make_font(12, normal, lead, false, true, L"Consolas");
}

void drop_masks(Canvas& canvas) {
  for (auto& entry : canvas.masks)
    for (Mask& mask : entry.second) release(mask.bitmap);
  canvas.masks.clear();
}

void drop_device(Canvas& canvas) {
  for (auto& entry : canvas.gradients) release(entry.second);
  canvas.gradients.clear();
  drop_masks(canvas);
  release(canvas.brush);
  canvas.rt = nullptr;
  release(canvas.window_rt);
}

bool create_device(Canvas& canvas) {
  if (canvas.rt) return true;
  RECT client;
  GetClientRect(canvas.hwnd, &client);
  const D2D1_SIZE_U size = D2D1::SizeU(static_cast<UINT32>(client.right), static_cast<UINT32>(client.bottom));
  const D2D1_RENDER_TARGET_TYPE type =
      os_info().windows8_preview() ? D2D1_RENDER_TARGET_TYPE_SOFTWARE : D2D1_RENDER_TARGET_TYPE_DEFAULT;
  const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
      type, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), canvas.dpi, canvas.dpi);
  if (FAILED(g.d2d->CreateHwndRenderTarget(props, D2D1::HwndRenderTargetProperties(canvas.hwnd, size), &canvas.window_rt)))
    return false;
  if (FAILED(canvas.window_rt->CreateSolidColorBrush(rgb(theme.text), &canvas.brush))) {
    release(canvas.window_rt);
    return false;
  }
  canvas.rt = canvas.window_rt;
  return true;
}

ID2D1Brush* ink(uint32_t color, float alpha = 1) {
  c->brush->SetColor(rgb(color, alpha));
  return c->brush;
}

// d2d charges per gradient so we cache them
ID2D1LinearGradientBrush* gradient(std::initializer_list<Stop> stops, D2D1_POINT_2F from, D2D1_POINT_2F to) {
  uint64_t key = 1469598103934665603ULL;
  const auto feed = [&key](uint64_t value) { key = (key ^ value) * 1099511628211ULL; };
  D2D1_GRADIENT_STOP raw[8];
  UINT32 count = 0;
  for (const Stop& stop : stops) {
    feed(static_cast<uint64_t>(stop.at * 10000));
    feed(stop.color);
    feed(static_cast<uint64_t>(stop.alpha * 1000));
    if (count < 8) raw[count++] = {stop.at, rgb(stop.color, stop.alpha)};
  }
  const auto found = c->gradients.find(key);
  ID2D1LinearGradientBrush* brush = found == c->gradients.end() ? nullptr : found->second;
  if (!brush) {
    ID2D1GradientStopCollection* collection = nullptr;
    if (SUCCEEDED(c->rt->CreateGradientStopCollection(raw, count, &collection))) {
      c->rt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(from, to), collection, &brush);
      collection->Release();
    }
    if (!brush) return nullptr;
    c->gradients[key] = brush;
  }
  brush->SetStartPoint(from);
  brush->SetEndPoint(to);
  brush->SetOpacity(1);
  return brush;
}

void fill_rect(const D2D1_RECT_F& r, ID2D1Brush* brush) {
  if (brush) c->rt->FillRectangle(&r, brush);
}

void fill_round(const D2D1_RECT_F& r, float radius, ID2D1Brush* brush) {
  if (!brush) return;
  if (radius <= 0) {
    c->rt->FillRectangle(&r, brush);
    return;
  }
  const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(r, radius, radius);
  c->rt->FillRoundedRectangle(&rr, brush);
}

void stroke_round(const D2D1_RECT_F& r, float radius, uint32_t color, float alpha = 1) {
  const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(r, radius, radius);
  c->rt->DrawRoundedRectangle(&rr, ink(color, alpha), 1);
}

void stroke_rect(const D2D1_RECT_F& r, uint32_t color, float alpha = 1) {
  const D2D1_RECT_F edge = inset(r, 0.5f);
  c->rt->DrawRectangle(&edge, ink(color, alpha), 1);
}

void fill_vgrad(const D2D1_RECT_F& r, float radius, std::initializer_list<Stop> stops, float opacity = 1) {
  ID2D1LinearGradientBrush* brush = gradient(stops, pt(r.left, r.top), pt(r.left, r.bottom));
  if (!brush) return;
  brush->SetOpacity(opacity);
  fill_round(r, radius, brush);
}

void hline(float x1, float x2, float y, uint32_t color, float alpha = 1) {
  c->rt->DrawLine(pt(x1, y + 0.5f), pt(x2, y + 0.5f), ink(color, alpha), 1);
}

void vline(float x, float y1, float y2, uint32_t color, float alpha = 1) {
  c->rt->DrawLine(pt(x + 0.5f, y1), pt(x + 0.5f, y2), ink(color, alpha), 1);
}

void dot(D2D1_POINT_2F center, float rx, float ry, ID2D1Brush* brush) {
  if (!brush) return;
  const D2D1_ELLIPSE e = D2D1::Ellipse(center, rx, ry);
  c->rt->FillEllipse(&e, brush);
}

void ring(D2D1_POINT_2F center, float radius, ID2D1Brush* brush) {
  const D2D1_ELLIPSE e = D2D1::Ellipse(center, radius, radius);
  c->rt->DrawEllipse(&e, brush, 1);
}

void path(std::initializer_list<D2D1_POINT_2F> points, ID2D1Brush* brush, float width, bool closed, bool filled = false) {
  ID2D1PathGeometry* geometry = nullptr;
  ID2D1GeometrySink* sink = nullptr;
  if (!brush || FAILED(g.d2d->CreatePathGeometry(&geometry)) || FAILED(geometry->Open(&sink))) {
    release(geometry);
    return;
  }
  const D2D1_POINT_2F* p = points.begin();
  sink->BeginFigure(*p, filled ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
  for (++p; p != points.end(); ++p) sink->AddLine(*p);
  sink->EndFigure(closed ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN);
  sink->Close();
  sink->Release();
  if (filled) c->rt->FillGeometry(geometry, brush);
  else c->rt->DrawGeometry(geometry, brush, width, g.round);
  geometry->Release();
}

void heart(float cx, float cy) {
  ID2D1Brush* red = ink(0xD13438);
  dot(pt(cx - 2.2f, cy - 1.6f), 2.6f, 2.6f, red);
  dot(pt(cx + 2.2f, cy - 1.6f), 2.6f, 2.6f, red);
  path({pt(cx - 4.7f, cy - 0.9f), pt(cx + 4.7f, cy - 0.9f), pt(cx, cy + 4.2f)}, red, 1, true, true);
}

void warning_sign(float x, float y) {
  path({pt(x + 7, y), pt(x + 14, y + 13), pt(x, y + 13)}, gradient({{0, 0xFFE57A}, {1, 0xF4B400}}, pt(0, y), pt(0, y + 13)), 1,
       true, true);
  path({pt(x + 7, y + 0.5f), pt(x + 13.5f, y + 12.5f), pt(x + 0.5f, y + 12.5f)}, ink(0xB78B00), 1, true);
  path({pt(x + 7, y + 4), pt(x + 7, y + 8.5f)}, ink(0x000000), 1.6f, false);
  dot(pt(x + 7, y + 10.6f), 0.9f, 0.9f, ink(0x000000));
}

float text_width(const std::wstring& s, IDWriteTextFormat* format) {
  IDWriteTextLayout* layout = nullptr;
  DWRITE_TEXT_METRICS metrics{};
  if (format && SUCCEEDED(g.dw->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()), format, 4000, 200, &layout))) {
    layout->GetMetrics(&metrics);
    layout->Release();
  }
  return metrics.widthIncludingTrailingWhitespace;
}

// directwrite's trimming ellipsis isn't ascii, three dots it is

const std::wstring& fitted(const std::wstring& s, IDWriteTextFormat* format, float room) {
  std::wstring key = s + L'\x1f' + std::to_wstring(reinterpret_cast<uintptr_t>(format)) + L'\x1f' +
                     std::to_wstring(static_cast<int>(room * 4));
  if (const auto found = g_fitted.find(key); found != g_fitted.end()) return found->second;
  std::wstring shown = s;
  if (text_width(s, format) > room + 0.5f) {
    size_t lo = 0, hi = s.size();
    while (lo < hi) {
      const size_t mid = (lo + hi + 1) / 2;
      if (text_width(s.substr(0, mid) + L"...", format) <= room) lo = mid;
      else hi = mid - 1;
    }
    shown = s.substr(0, lo);
    while (!shown.empty() && shown.back() == L' ') shown.pop_back();
    shown += L"...";
  }
  if (g_fitted.size() > 4096) g_fitted.clear();
  return g_fitted.emplace(std::move(key), std::move(shown)).first->second;
}

float pixels_per_dip() {
  FLOAT x = 96, y = 96;
  c->rt->GetDpi(&x, &y);
  return x / 96;
}

void rasterize(std::vector<Mask>& out, float x, float y, DWRITE_MEASURING_MODE measuring, const DWRITE_GLYPH_RUN* run) {
  D2D1_MATRIX_3X2_F t;
  c->rt->GetTransform(&t);
  const float scale = pixels_per_dip();
  if (t._12 == 0 && t._21 == 0 && t._22 != 0) {
    const float pixel_y = (y * t._22 + t._32) * scale;
    y += (std::floor(pixel_y + 0.5f) - pixel_y) / (t._22 * scale);
  }
  const DWRITE_MATRIX m{t._11, t._12, t._21, t._22, t._31 * scale, t._32 * scale};
  DWRITE_RENDERING_MODE mode = DWRITE_RENDERING_MODE_CLEARTYPE_NATURAL_SYMMETRIC;
  if (g.text_params) run->fontFace->GetRecommendedRenderingMode(run->fontEmSize, scale, measuring, g.text_params, &mode);
  if (mode == DWRITE_RENDERING_MODE_DEFAULT || mode == DWRITE_RENDERING_MODE_OUTLINE)
    mode = DWRITE_RENDERING_MODE_CLEARTYPE_NATURAL_SYMMETRIC;
  const DWRITE_TEXTURE_TYPE type = mode == DWRITE_RENDERING_MODE_ALIASED ? DWRITE_TEXTURE_ALIASED_1x1 : DWRITE_TEXTURE_CLEARTYPE_3x1;
  IDWriteGlyphRunAnalysis* analysis = nullptr;
  if (FAILED(g.dw->CreateGlyphRunAnalysis(run, scale, &m, mode, measuring, x, y, &analysis))) return;
  RECT b{};
  std::vector<BYTE> texture;
  const UINT32 depth = type == DWRITE_TEXTURE_CLEARTYPE_3x1 ? 3 : 1;
  bool ok = SUCCEEDED(analysis->GetAlphaTextureBounds(type, &b)) && b.right > b.left && b.bottom > b.top;
  const UINT32 w = ok ? static_cast<UINT32>(b.right - b.left) : 0, h = ok ? static_cast<UINT32>(b.bottom - b.top) : 0;
  if (ok) {
    texture.resize(size_t{w} * h * depth);
    ok = SUCCEEDED(analysis->CreateAlphaTexture(type, &b, texture.data(), static_cast<UINT32>(texture.size())));
  }
  analysis->Release();
  if (!ok) return;
  const UINT32 pitch = (w + 3) & ~3u;
  std::vector<BYTE> alpha(size_t{pitch} * h);
  for (UINT32 row = 0; row < h; ++row)
    for (UINT32 col = 0; col < w; ++col) {
      const BYTE* p = &texture[(size_t{row} * w + col) * depth];
      alpha[size_t{row} * pitch + col] = depth == 3 ? static_cast<BYTE>((p[0] + p[1] + p[2] + 1) / 3) : p[0];
    }
  Mask mask;
  const D2D1_BITMAP_PROPERTIES props =
      D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96 * scale, 96 * scale);
  if (FAILED(c->rt->CreateBitmap(D2D1::SizeU(w, h), alpha.data(), pitch, props, &mask.bitmap))) return;
  mask.at = D2D1::RectF(static_cast<float>(b.left), static_cast<float>(b.top), static_cast<float>(b.right),
                        static_cast<float>(b.bottom));
  out.push_back(mask);
}

void bar(std::vector<Mask>& out, float x, float y, float width, float thickness) {
  D2D1_MATRIX_3X2_F t;
  c->rt->GetTransform(&t);
  const float scale = pixels_per_dip();
  const auto at = [&](float px, float py) { return pt((px * t._11 + py * t._21 + t._31) * scale, (px * t._12 + py * t._22 + t._32) * scale); };
  const D2D1_POINT_2F a = at(x, y), b = at(x + width, y + thickness);
  Mask mask;
  mask.at = D2D1::RectF(std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y));
  out.push_back(mask);
}

class MaskRenderer final : public IDWriteTextRenderer {
 public:
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
    *out = id == __uuidof(IUnknown) || id == __uuidof(IDWritePixelSnapping) || id == __uuidof(IDWriteTextRenderer) ? this : nullptr;
    return *out ? S_OK : E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
  ULONG STDMETHODCALLTYPE Release() override { return 1; }
  HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void*, BOOL* disabled) override {
    *disabled = FALSE;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetCurrentTransform(void*, DWRITE_MATRIX* m) override {
    D2D1_MATRIX_3X2_F t;
    c->rt->GetTransform(&t);
    *m = {t._11, t._12, t._21, t._22, t._31, t._32};
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void*, FLOAT* scale) override {
    *scale = pixels_per_dip();
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE DrawGlyphRun(void* out, FLOAT x, FLOAT y, DWRITE_MEASURING_MODE measuring, const DWRITE_GLYPH_RUN* run,
                                         const DWRITE_GLYPH_RUN_DESCRIPTION*, IUnknown*) override {
    rasterize(*static_cast<std::vector<Mask>*>(out), x, y, measuring, run);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE DrawUnderline(void* out, FLOAT x, FLOAT y, const DWRITE_UNDERLINE* line, IUnknown*) override {
    bar(*static_cast<std::vector<Mask>*>(out), x, y + line->offset, line->width, line->thickness);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE DrawStrikethrough(void* out, FLOAT x, FLOAT y, const DWRITE_STRIKETHROUGH* line, IUnknown*) override {
    bar(*static_cast<std::vector<Mask>*>(out), x, y + line->offset, line->width, line->thickness);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE DrawInlineObject(void* out, FLOAT x, FLOAT y, IDWriteInlineObject* object, BOOL sideways, BOOL rtl,
                                             IUnknown* effect) override {
    return object->Draw(out, this, x, y, sideways, rtl, effect);
  }
};

MaskRenderer g_masks;

const std::vector<Mask>& masks_for(const std::wstring& s, IDWriteTextFormat* format, float x, float y, float w, float h) {
  D2D1_MATRIX_3X2_F t;
  c->rt->GetTransform(&t);
  std::wstring key = s;
  for (const float v : {x, y, w, h, t._11, t._12, t._21, t._22, t._31, t._32, pixels_per_dip()})
    key += L'\x1f' + std::to_wstring(std::bit_cast<uint32_t>(v));
  key += L'\x1f' + std::to_wstring(reinterpret_cast<uintptr_t>(format));
  if (const auto found = c->masks.find(key); found != c->masks.end()) return found->second;
  std::vector<Mask>& out = c->masks[key];
  IDWriteTextLayout* layout = nullptr;
  if (SUCCEEDED(g.dw->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()), format, w, h, &layout))) {
    layout->Draw(&out, &g_masks, x, y);
    layout->Release();
  }
  return out;
}

void draw_masks(const std::vector<Mask>& masks, ID2D1Brush* brush) {
  D2D1_MATRIX_3X2_F saved;
  c->rt->GetTransform(&saved);
  const float scale = pixels_per_dip();
  const D2D1_ANTIALIAS_MODE aa = c->rt->GetAntialiasMode();
  c->rt->SetTransform(D2D1::Matrix3x2F::Scale(1 / scale, 1 / scale));
  c->rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
  for (const Mask& mask : masks) {
    if (mask.bitmap) c->rt->FillOpacityMask(mask.bitmap, brush, D2D1_OPACITY_MASK_CONTENT_TEXT_NATURAL, &mask.at, nullptr);
    else c->rt->FillRectangle(mask.at, brush);
  }
  c->rt->SetAntialiasMode(aa);
  c->rt->SetTransform(saved);
}

void text(const std::wstring& s, IDWriteTextFormat* format, const D2D1_RECT_F& area, uint32_t color, float alpha = 1) {
  if (!format) return;
  const bool one_line = format->GetWordWrapping() == DWRITE_WORD_WRAPPING_NO_WRAP;
  const std::wstring& shown = one_line ? fitted(s, format, area.right - area.left) : s;
  const float height = area.bottom - area.top;
  const D2D1_RECT_F clip = one_line ? D2D1::RectF(area.left, area.top - height, area.right, area.bottom + height) : area;
  c->rt->PushAxisAlignedClip(&clip, D2D1_ANTIALIAS_MODE_ALIASED);
  if (g.glyph_text)
    draw_masks(masks_for(shown, format, area.left, area.top, area.right - area.left, area.bottom - area.top), ink(color, alpha));
  else
    c->rt->DrawText(shown.c_str(), static_cast<UINT32>(shown.size()), format, &area, ink(color, alpha));
  c->rt->PopAxisAlignedClip();
}

ID2D1PathGeometry* combine(ID2D1Geometry* a, ID2D1Geometry* b, D2D1_COMBINE_MODE mode) {
  ID2D1PathGeometry* out = nullptr;
  ID2D1GeometrySink* sink = nullptr;
  if (!a || !b || FAILED(g.d2d->CreatePathGeometry(&out)) || FAILED(out->Open(&sink))) {
    release(out);
    return nullptr;
  }
  const HRESULT hr = a->CombineWithGeometry(b, mode, nullptr, 0.02f, sink);
  sink->Close();
  sink->Release();
  if (FAILED(hr)) release(out);
  return out;
}

void build_logo() {
  constexpr float half = 50, gap = 3.4f, counter = 14, corner = 7;
  ID2D1RoundedRectangleGeometry* outer = nullptr;
  ID2D1RectangleGeometry* hole = nullptr;
  g.d2d->CreateRoundedRectangleGeometry(D2D1::RoundedRect(D2D1::RectF(-half, -half, half, half), corner, corner), &outer);
  g.d2d->CreateRectangleGeometry(D2D1::RectF(-counter, -counter, counter, counter), &hole);
  const D2D1_RECT_F panes[4] = {D2D1::RectF(-half, -half, -gap / 2, -gap / 2), D2D1::RectF(gap / 2, -half, half, -gap / 2),
                                D2D1::RectF(-half, gap / 2, -gap / 2, half), D2D1::RectF(gap / 2, gap / 2, half, half)};
  for (int i = 0; i < 4; ++i) {
    ID2D1RectangleGeometry* pane = nullptr;
    g.d2d->CreateRectangleGeometry(panes[i], &pane);
    ID2D1PathGeometry* clipped = combine(outer, pane, D2D1_COMBINE_MODE_INTERSECT);
    g.logo[i] = combine(clipped, hole, D2D1_COMBINE_MODE_EXCLUDE);
    release(clipped);
    release(pane);
  }
  release(outer);
  release(hole);
}

// d2d1 is loaded by hand so no Rotation() for us. trig time
D2D1_MATRIX_3X2_F tilt() {
  const float a = 15 * 3.14159265f / 180;
  return D2D1::Matrix3x2F(std::cos(a), std::sin(a), -std::sin(a), std::cos(a), 0, 0);
}

void draw_logo(float cx, float cy, float size) {
  static const uint32_t light[4] = {0xF7865C, 0xB4DF5E, 0x5ABFF3, 0xFFDB68};
  static const uint32_t deep[4] = {0xD8391A, 0x5BA526, 0x0E6CC3, 0xEE9D0E};
  static const float tops[4] = {-50, -50, 1.7f, 1.7f};
  static const float bottoms[4] = {-1.7f, -1.7f, 50, 50};
  D2D1_MATRIX_3X2_F saved;
  c->rt->GetTransform(&saved);
  const float k = size / 100;
  const auto place = [&](float dy) {
    c->rt->SetTransform(D2D1::Matrix3x2F::Scale(k, k) * tilt() * D2D1::Matrix3x2F::Translation(cx, cy + dy) * saved);
  };
  place(size * 0.04f);
  for (ID2D1PathGeometry* part : g.logo)
    if (part) c->rt->FillGeometry(part, ink(0x0A1E3C, 0.14f));
  place(0);
  for (int i = 0; i < 4; ++i) {
    if (!g.logo[i]) continue;
    if (ID2D1Brush* body = gradient({{0, light[i]}, {1, deep[i]}}, pt(0, tops[i]), pt(0, bottoms[i])))
      c->rt->FillGeometry(g.logo[i], body);
    if (ID2D1Brush* gloss =
            gradient({{0, kWhite, 0.36f}, {0.5f, kWhite, 0.08f}, {0.5f, kWhite, 0}, {1, kWhite, 0}}, pt(0, -50), pt(0, 50)))
      c->rt->FillGeometry(g.logo[i], gloss);
    c->rt->DrawGeometry(g.logo[i], ink(deep[i], 0.6f), std::max(1.0f, 1.1f / k));
  }
  c->rt->SetTransform(saved);
}

constexpr wchar_t kDiscordInvite[] = L"https://discord.gg/UnCqMfBW6A";
constexpr char kDiscordMark[] =
    "M20.317 4.3698a19.7913 19.7913 0 00-4.8851-1.5152.0741.0741 0 00-.0785.0371c-.211.3753-.4447.8648-.6083 1.2495"
    "-1.8447-.2762-3.68-.2762-5.4868 0-.1636-.3933-.4058-.8742-.6177-1.2495a.077.077 0 00-.0785-.037 19.7363 19.7363 0 00"
    "-4.8852 1.515.0699.0699 0 00-.0321.0277C.5334 9.0458-.319 13.5799.0992 18.0578a.0824.0824 0 00.0312.0561"
    "c2.0528 1.5076 4.0413 2.4228 5.9929 3.0294a.0777.0777 0 00.0842-.0276c.4616-.6304.8731-1.2952 1.226-1.9942"
    "a.076.076 0 00-.0416-.1057c-.6528-.2476-1.2743-.5495-1.8722-.8923a.077.077 0 01-.0076-.1277c.1258-.0943.2517-.1923"
    ".3718-.2914a.0743.0743 0 01.0776-.0105c3.9278 1.7933 8.18 1.7933 12.0614 0a.0739.0739 0 01.0785.0095c.1202.099.246"
    ".1981.3728.2924a.077.077 0 01-.0066.1276 12.2986 12.2986 0 01-1.873.8914.0766.0766 0 00-.0407.1067c.3604.698.7719"
    " 1.3628 1.225 1.9932a.076.076 0 00.0842.0286c1.961-.6067 3.9495-1.5219 6.0023-3.0294a.077.077 0 00.0313-.0552"
    "c.5004-5.177-.8382-9.6739-3.5485-13.6604a.061.061 0 00-.0312-.0286z"
    "M8.02 15.3312c-1.1825 0-2.1569-1.0857-2.1569-2.419 0-1.3332.9555-2.4189 2.157-2.4189 1.2108 0 2.1757 1.0952 2.1568"
    " 2.419 0 1.3332-.9555 2.4189-2.1569 2.4189z"
    "m7.9748 0c-1.1825 0-2.1569-1.0857-2.1569-2.419 0-1.3332.9554-2.4189 2.1569-2.4189 1.2108 0 2.1757 1.0952 2.1568"
    " 2.419 0 1.3332-.946 2.4189-2.1568 2.4189Z";

ID2D1PathGeometry* svg_path(const char* d) {
  ID2D1PathGeometry* geometry = nullptr;
  ID2D1GeometrySink* sink = nullptr;
  if (FAILED(g.d2d->CreatePathGeometry(&geometry)) || FAILED(geometry->Open(&sink))) {
    release(geometry);
    return nullptr;
  }
  const auto skip = [&d] {
    while (*d == ' ' || *d == ',') ++d;
  };
  const auto number = [&] {
    skip();
    char* end = nullptr;
    const float v = std::strtof(d, &end);
    d = end;
    return v;
  };
  const auto flag = [&] {
    skip();
    return *d++ == '1';
  };
  D2D1_POINT_2F at = pt(0, 0), start = at;
  char op = 0;
  for (skip(); *d; skip()) {
    if ((*d | 32) >= 'a' && (*d | 32) <= 'z') op = *d++;
    const auto to = [&, rel = op >= 'a'](float x, float y) { return rel ? pt(at.x + x, at.y + y) : pt(x, y); };
    switch (op | 32) {
      case 'm': {
        const float x = number(), y = number();
        at = start = to(x, y);
        sink->BeginFigure(at, D2D1_FIGURE_BEGIN_FILLED);
        break;
      }
      case 'c': {
        const float x1 = number(), y1 = number(), x2 = number(), y2 = number(), x = number(), y = number();
        const D2D1_BEZIER_SEGMENT curve = {to(x1, y1), to(x2, y2), to(x, y)};
        sink->AddBezier(curve);
        at = curve.point3;
        break;
      }
      case 'a': {
        const float rx = number(), ry = number(), angle = number();
        const bool large = flag(), sweep = flag();
        const float x = number(), y = number();
        at = to(x, y);
        sink->AddArc(D2D1::ArcSegment(at, D2D1::SizeF(rx, ry), angle,
                                      sweep ? D2D1_SWEEP_DIRECTION_CLOCKWISE : D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE,
                                      large ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
        break;
      }
      case 'z':
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        at = start;
        break;
      default: d = "";
    }
  }
  const bool ok = SUCCEEDED(sink->Close());
  sink->Release();
  if (!ok) release(geometry);
  return geometry;
}

void discord_mark(float x, float y, float width) {
  if (!g.discord) return;
  D2D1_MATRIX_3X2_F saved;
  c->rt->GetTransform(&saved);
  const float k = width / 24;
  c->rt->SetTransform(D2D1::Matrix3x2F::Scale(k, k) * D2D1::Matrix3x2F::Translation(x, y) * saved);
  c->rt->FillGeometry(g.discord, ink(0x5865F2));
  c->rt->SetTransform(saved);
}

void draw_glyph(Glyph glyph, float x, float y, float size) {
  D2D1_MATRIX_3X2_F saved;
  c->rt->GetTransform(&saved);
  const float k = size / 16;
  c->rt->SetTransform(D2D1::Matrix3x2F::Scale(k, k) * D2D1::Matrix3x2F::Translation(x, y) * saved);
  switch (glyph) {
    case Glyph::Phone:
      fill_vgrad(D2D1::RectF(3.5f, 0.5f, 12.5f, 15.5f), 2, {{0, 0x4B5A6E}, {1, 0x222C38}});
      fill_vgrad(D2D1::RectF(4.8f, 2.3f, 11.2f, 12.6f), 0.5f, {{0, 0x82CFFB}, {1, 0x2B79C8}});
      dot(pt(8, 14), 0.8f, 0.8f, ink(0x9AA7B6));
      break;
    case Glyph::Pc:
      fill_vgrad(D2D1::RectF(0.5f, 1.5f, 15.5f, 11.5f), 1.5f, {{0, 0x5A6B80}, {1, 0x2C3846}});
      fill_vgrad(D2D1::RectF(2, 3, 14, 10), 0.5f, {{0, 0x82CFFB}, {1, 0x2B79C8}});
      path({pt(2, 3), pt(14, 3), pt(2, 8)}, ink(kWhite, 0.22f), 0, true, true);
      fill_rect(D2D1::RectF(6.6f, 11.5f, 9.4f, 13.4f), ink(0x6F7E92));
      fill_vgrad(D2D1::RectF(4, 13.4f, 12, 15), 0.7f, {{0, 0x9AA6B5}, {1, 0x5D6A7C}});
      break;
  }
  c->rt->SetTransform(saved);
}

float spring(int key, float target) {
  Spring& s = c->springs.try_emplace(key, Spring{target, target}).first->second;
  s.target = target;
  return s.value;
}

float hover(int id) { return smooth(spring(id, c->hot == id ? 1.0f : 0.0f)); }

void clickable(int id, const D2D1_RECT_F& area, std::function<void()> action, Cursor cursor = Cursor::Arrow) {
  c->hits.push_back({area, id, std::move(action), cursor, nullptr});
}

void draggable(int id, const D2D1_RECT_F& area, std::function<void(float)> drag) {
  c->hits.push_back({area, id, nullptr, Cursor::Arrow, std::move(drag)});
}

const Hit* hit_at(float x, float y) {
  for (auto it = c->hits.rbegin(); it != c->hits.rend(); ++it)
    if (inside(it->area, x, y)) return &*it;
  return nullptr;
}

bool busy() { return g.stage == Stage::Unpacking || g.stage == Stage::Launching; }
bool can_play() { return (g.stage == Stage::Ready || g.stage == Stage::Failed) && !g.clearing; }

bool animating() {
  if (c == &g.main && (busy() || (can_play() && c->active))) return true;
  if ((c == &g.dialog || c == &g.advanced) && c->active) return true;
  for (const auto& entry : c->springs)
    if (entry.second.value != entry.second.target) return true;
  return false;
}

void sync_timer() {
  if (!c->hwnd) return;
  const bool wanted = animating();
  if (wanted && !c->timer_on) {
    c->last_tick = GetTickCount64();
    c->timer_on = SetTimer(c->hwnd, kAnimTimer, 16, nullptr) != 0;
  } else if (!wanted && c->timer_on) {
    KillTimer(c->hwnd, kAnimTimer);
    c->timer_on = false;
  }
}

void step_animation() {
  const ULONGLONG now = GetTickCount64();
  const float dt = std::min(0.1f, static_cast<float>(now - c->last_tick) / 1000.0f);
  c->last_tick = now;
  const float keep = std::exp(-dt / 0.06f);
  for (auto& entry : c->springs) {
    Spring& s = entry.second;
    s.value = s.target + (s.value - s.target) * keep;
    if (std::fabs(s.value - s.target) < 0.002f + std::fabs(s.target) * 0.0004f) s.value = s.target;
  }
  InvalidateRect(c->hwnd, nullptr, FALSE);
}

void refresh_info() {
  g.version = roblox_version(g.paths);
  g.vulkan_driver = vulkan_installed();
  g.direct3d9_held = !direct3d9_held_back(g.paths).empty();
  g.backend = graphics_backend(g.paths);
  if (g.backend == L"Vulkan" && !g.vulkan_driver) g.backend = L"OpenGL ES (no Vulkan driver)";
  else if (g.backend == L"Vulkan" && vulkan_held_back(load_settings(g.paths))) g.backend = L"OpenGL ES (modded driver)";
  else if (g.backend == L"OpenGL ES") {
    const Settings saved = load_settings(g.paths);
    if (saved.angle) g.backend = saved.warp ? kWarpLabel : L"ANGLE (OpenGL ES on Direct3D 11)";
  }
  if (g.backend != L"Direct3D 9" && direct3d9_chosen(g.paths)) g.backend = L"Direct3D 9 (no DirectX 10 card)";
  if (g.backend.rfind(L"Direct3D 9", 0) == 0 && g.direct3d9_held) {
    const Settings next = without_direct3d9(load_settings(g.paths));
    g.backend = next.backend == L"direct3d9" ? L"Direct3D 9 (failed last time)"
                : next.warp                  ? L"WARP (Direct3D 9 failed last time)"
                : next.angle                 ? L"ANGLE (Direct3D 9 failed last time)"
                                             : L"OpenGL ES (Direct3D 9 failed last time)";
  }
  g.waiting_version = g.backend.rfind(L"Direct3D 9", 0) == 0 ? update_state(g.paths).renderer_rejected : std::wstring();
}

size_t index_of(const std::vector<std::wstring>& values, const std::wstring& value) {
  return static_cast<size_t>(std::find(values.begin(), values.end(), value) - values.begin());
}

bool runs_vulkan(const Settings& s) { return uses_vulkan(s.backend) && g.vulkan_driver && !vulkan_held_back(s); }

std::wstring canonical_device(const std::wstring& device) {
  if (device == L"pc") return L"pc-windows-11";
  if (device == L"mobile") return L"mobile-pixel-7";
  if (device == L"phone" || device == L"s22" || device == L"samsung" || device == L"samsung-s22-ultra")
    return L"mobile-s22-ultra";
  return device;
}

std::wstring device_name(const std::wstring& id) {
  const std::wstring wanted = canonical_device(id);
  for (const DeviceChoice& device : g.devices)
    if (device.id == wanted) return device.name;
  return id.empty() ? L"Custom device" : id;
}

std::wstring resolution_name(int tenths) {
  if (tenths == -1) return L"Dynamic";
  if (tenths == 10) return L"Native";
  return std::to_wstring(std::lround(std::sqrt(tenths / 10.0) * 100)) + L"%";
}

std::wstring quality_line(const Settings& s) {
  std::wstring line = preset_label(s.quality);
  const int tenths = effective_resolution(s);
  if (tenths >= 2 && tenths <= 8) line += L", " + resolution_name(tenths) + L" resolution";
  if (advanced_in_use(s)) line += L", advanced";
  return line;
}

Look look_of(int id, bool enabled) {
  if (!enabled) return Look::Disabled;
  if (c->pressed == id && c->hot == id) return Look::Pressed;
  return Look::Normal;
}

void aero_face(const D2D1_RECT_F& r, float radius, Look look, float alpha = 1) {
  struct Face {
    uint32_t border, t1, t2, b1, b2;
  };
  static const Face faces[2][4] = {{{0x707070, 0xF2F2F2, 0xEBEBEB, 0xDDDDDD, 0xCFCFCF},
                                    {0x3C7FB1, 0xEAF6FD, 0xD9F0FC, 0xBEE6FD, 0xA7D9F5},
                                    {0x2C628B, 0xE5F4FC, 0xC4E5F6, 0x98D1EF, 0x68B3DB},
                                    {0xADB2B5, 0xF4F4F4, 0xF4F4F4, 0xF4F4F4, 0xF4F4F4}},
                                   {{0x5E5E5E, 0x474747, 0x414141, 0x393939, 0x353535},
                                    {0x5AA0D6, 0x3D5468, 0x384E62, 0x2F4558, 0x2B4054},
                                    {0x4A8CC2, 0x2A3B4A, 0x283A4A, 0x223446, 0x1E3042},
                                    {0x464646, 0x2F2F2F, 0x2F2F2F, 0x2F2F2F, 0x2F2F2F}}};
  const Face& f = faces[theme.dark][static_cast<int>(look)];
  fill_vgrad(r, radius, {{0, f.t1}, {0.5f, f.t2}, {0.5f, f.b1}, {1, f.b2}}, alpha);
  const float bevel = (look == Look::Pressed ? 0.2f : 0.75f) * (theme.dark ? 0.14f : 1);
  stroke_round(inset(r, 1.5f), std::max(0.0f, radius - 1), kWhite, bevel * alpha);
  stroke_round(inset(r, 0.5f), radius, f.border, alpha);
}

void button_face(int id, const D2D1_RECT_F& r, bool enabled, bool is_default = false) {
  const Look look = look_of(id, enabled);
  aero_face(r, 3, look);
  if (look != Look::Normal) return;
  float lit = hover(id);
  if (is_default && c->active) lit = std::max(lit, 0.45f * (0.5f - 0.5f * std::cos(g.clock * 2.6f)));
  if (lit > 0.01f) aero_face(r, 3, Look::Hot, lit);
  if (is_default) stroke_round(inset(r, 1.5f), 2, tone(0x48D8FB, 0x4AA8E8), theme.dark ? 0.6f : 0.8f);
}

void push_button(int id, const D2D1_RECT_F& r, const std::wstring& label, bool enabled, std::function<void()> action,
                 bool is_default = false) {
  button_face(id, r, enabled, is_default && enabled);
  text(label, g.fonts.centered, r, enabled ? theme.text : theme.disabled);
  if (enabled) clickable(id, r, std::move(action));
}

void link(int id, float x, float y, const std::wstring& label, std::function<void()> action) {
  const float hv = hover(id);
  const float w = text_width(label, g.fonts.body);
  text(label, g.fonts.body, rect(x, y, w + 2, 15), mix(theme.link, theme.link_hot, hv));
  if (hv > 0.5f) hline(x, x + w, y + 13.5f, theme.link_hot);
  clickable(id, rect(x, y, w, 15), std::move(action), Cursor::Hand);
}

void discord_link(float x, float y) {
  const float hv = hover(kDiscordLink);
  const std::wstring label = L"Join our Discord";
  const float w = text_width(label, g.fonts.body);
  discord_mark(x, y - 0.5f, 16);
  text(label, g.fonts.body, rect(x + 21, y, w + 2, 15), mix(theme.link, theme.link_hot, hv));
  if (hv > 0.5f) hline(x + 21, x + 21 + w, y + 13.5f, theme.link_hot);
  clickable(kDiscordLink, rect(x, y, 21 + w, 15),
            [] { ShellExecuteW(g.main.hwnd, L"open", kDiscordInvite, nullptr, nullptr, SW_SHOWNORMAL); }, Cursor::Hand);
}

void check_mark(float x, float y, bool checked, float hv) {
  fill_rect(D2D1::RectF(x, y, x + 13, y + 13), ink(theme.window));
  const D2D1_RECT_F inner = D2D1::RectF(x + 2, y + 2, x + 11, y + 11);
  fill_vgrad(inner, 0, {{0, tone(0xCBCFD5, 0x171717)}, {1, tone(0xF6F6F6, 0x2C2C2C)}});
  if (hv > 0.01f) fill_vgrad(inner, 0, {{0, tone(0xB1DFFD, 0x1C3850)}, {1, tone(0xE9F7FE, 0x2B4A66)}}, hv);
  stroke_rect(D2D1::RectF(x, y, x + 13, y + 13), mix(tone(0x8E8F8F, 0x7A7A7A), tone(0x3C7FB1, 0x5AA0D6), hv));
  if (checked)
    path({pt(x + 3, y + 6.8f), pt(x + 5.6f, y + 9.4f), pt(x + 10.2f, y + 3.6f)}, ink(tone(0x33415E, 0xE8EEF6)), 1.8f,
         false);
}

void checkbox(Control control, float x, float y, float w, bool checked, const std::wstring& label, std::function<void()> flip,
              bool enabled = true) {
  const int id = option_id(control, 0);
  check_mark(x, y + 2, checked, enabled ? hover(id) : 0);
  text(label, g.fonts.body, rect(x + 18, y + 1, w - 18, 15), enabled ? theme.text : theme.disabled);
  if (enabled) clickable(id, rect(x, y, std::min(w, text_width(label, g.fonts.body) + 22), 17), std::move(flip));
}

void combo(Control control, const D2D1_RECT_F& r, const std::vector<std::wstring>& labels, size_t selected, bool enabled,
           std::function<void(size_t)> pick) {
  const int id = option_id(control, 0);
  const bool open = c->open_combo == static_cast<int>(control);
  if (open) aero_face(r, 3, Look::Pressed);
  else button_face(id, r, enabled);
  text(selected < labels.size() ? labels[selected] : L"", g.fonts.field, D2D1::RectF(r.left + 6, r.top, r.right - 20, r.bottom),
       enabled ? theme.text : theme.disabled);
  const float ax = r.right - 11, ay = (r.top + r.bottom) / 2 - 1.5f;
  const uint32_t arrow = enabled ? theme.text : tone(0x9A9A9A, 0x5A5A5A);
  path({pt(ax - 3.5f, ay), pt(ax + 3.5f, ay), pt(ax, ay + 4)}, ink(arrow), 0, true, true);
  if (!enabled) return;
  const int me = static_cast<int>(control);
  clickable(id, r, [me] { c->open_combo = c->open_combo == me ? -1 : me; });
  if (open) {
    c->popup.active = true;
    c->popup.anchor = r;
    c->popup.labels = labels;
    c->popup.selected = selected;
    c->popup.pick = std::move(pick);
  }
}

void draw_popup() {
  if (!c->popup.active) return;
  clickable(kBackdrop, D2D1::RectF(0, 0, c->width, c->height), [] { c->open_combo = -1; });
  constexpr float row = 19;
  const Popup& p = c->popup;
  const float h = row * static_cast<float>(p.labels.size()) + 2;
  float top = p.anchor.bottom;
  if (top + h > c->height - 2) top = p.anchor.top - h;
  const D2D1_RECT_F list = D2D1::RectF(p.anchor.left, top, p.anchor.right, top + h);
  const float shadow = theme.dark ? 0.4f : 0.12f;
  fill_rect(D2D1::RectF(list.left + 2, list.top + 2, list.right + 2, list.bottom + 2), ink(kBlack, shadow));
  fill_rect(list, ink(tone(kWhite, 0x2D2D2D)));
  stroke_rect(list, tone(0x646464, 0x5A5A5A));
  size_t marked = p.selected;
  for (size_t i = 0; i < p.labels.size(); ++i)
    if (c->hot == kPopupFirst + static_cast<int>(i)) marked = i;
  for (size_t i = 0; i < p.labels.size(); ++i) {
    const float y = list.top + 1 + row * static_cast<float>(i);
    const D2D1_RECT_F item = D2D1::RectF(list.left + 1, y, list.right - 1, y + row);
    if (i == marked) fill_rect(item, ink(theme.highlight));
    text(p.labels[i], g.fonts.field, D2D1::RectF(item.left + 4, item.top, item.right - 4, item.bottom),
         i == marked ? kWhite : theme.text);
    const std::function<void(size_t)> pick = p.pick;
    clickable(kPopupFirst + static_cast<int>(i), item, [pick, i] {
      c->open_combo = -1;
      pick(i);
    });
  }
}

void group(const D2D1_RECT_F& r, const std::wstring& caption) {
  const float w = text_width(caption, g.fonts.body);
  stroke_round(D2D1::RectF(r.left + 0.5f, r.top + 7.5f, r.right - 0.5f, r.bottom - 0.5f), 3, theme.group_edge);
  fill_rect(rect(r.left + 6, r.top, w + 4, 15), ink(theme.window));
  text(caption, g.fonts.body, rect(r.left + 8, r.top, w + 2, 15), theme.text);
}

void progress_bar(const D2D1_RECT_F& r, float fraction, bool marquee) {
  fill_vgrad(r, 2.5f,
             {{0, tone(0xD3D3D3, 0x161616)}, {0.3f, tone(0xEAEAEA, 0x222222)}, {1, tone(0xF7F7F7, 0x2A2A2A)}});
  stroke_round(inset(r, 0.5f), 2.5f, tone(0xA9A9A9, 0x555555));
  const D2D1_RECT_F in = inset(r, 1.5f);
  const float span = in.right - in.left;
  D2D1_RECT_F fill = in;
  if (marquee) {
    const float block = span * 0.32f, t = std::fmod(g.clock, 2.2f) / 2.2f;
    const float x = in.left - block + (span + block) * t;
    fill.left = std::max(in.left, x);
    fill.right = std::min(in.right, x + block);
  } else {
    fill.right = in.left + span * std::clamp(fraction, 0.0f, 1.0f);
  }
  if (fill.right - fill.left < 1) return;
  c->rt->PushAxisAlignedClip(&fill, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
  fill_vgrad(in, 0, {{0, 0xB7F2B2}, {0.1f, 0x7FE07E}, {0.48f, 0x43CC47}, {0.52f, 0x14AE22}, {1, 0x3ED04A}});
  fill_vgrad(D2D1::RectF(in.left, in.top, in.right, (in.top + in.bottom) / 2), 0, {{0, kWhite, 0.35f}, {1, kWhite, 0.05f}});
  if (marquee) {
    const float soft = (fill.right - fill.left) * 0.35f;
    fill_rect(D2D1::RectF(fill.left, in.top, fill.left + soft, in.bottom),
              gradient({{0, tone(0xE6E6E6, 0x222222), 1}, {1, tone(0xE6E6E6, 0x222222), 0}}, pt(fill.left, 0),
                       pt(fill.left + soft, 0)));
    fill_rect(D2D1::RectF(fill.right - soft, in.top, fill.right, in.bottom),
              gradient({{0, tone(0xE6E6E6, 0x222222), 0}, {1, tone(0xE6E6E6, 0x222222), 1}}, pt(fill.right - soft, 0),
                       pt(fill.right, 0)));
  } else {
    const float band = 90, t = std::fmod(g.clock, 2.6f) / 2.6f;
    const float gx = fill.left - band + (fill.right - fill.left + band * 2) * t;
    fill_rect(D2D1::RectF(gx, in.top, gx + band, in.bottom),
              gradient({{0, kWhite, 0}, {0.5f, kWhite, 0.6f}, {1, kWhite, 0}}, pt(gx, 0), pt(gx + band, 0)));
  }
  c->rt->PopAxisAlignedClip();
}

void text_field(int id, const D2D1_RECT_F& r, const std::wstring& value) {
  const bool focused = g.focus == id;
  const float hv = focused ? 0 : hover(id);
  fill_rect(r, ink(theme.window));
  uint32_t top = mix(tone(0xABADB3, 0x5C5C5C), tone(0x5794BF, 0x5A9AD0), hv);
  uint32_t sides = mix(tone(0xE2E3EA, 0x474747), tone(0xB7D5EA, 0x41698A), hv);
  uint32_t bottom = mix(tone(0xE3E9EF, 0x4A4A4A), tone(0xC7E2F1, 0x47739A), hv);
  if (focused) {
    top = tone(0x3D7BAD, 0x5AA9E6);
    sides = tone(0xA4C9E3, 0x3F7FB0);
    bottom = tone(0xB7D9ED, 0x4787BA);
  }
  hline(r.left, r.right, r.top, top);
  vline(r.left, r.top + 1, r.bottom - 1, sides);
  vline(r.right - 1, r.top + 1, r.bottom - 1, sides);
  hline(r.left, r.right, r.bottom - 1, bottom);
  const D2D1_RECT_F in = D2D1::RectF(r.left + 4, r.top + 1, r.right - 4, r.bottom - 1);
  const float caret_x = focused ? text_width(value.substr(0, std::min(g.caret, value.size())), g.fonts.field) : 0;
  const float shift = std::max(0.0f, caret_x - (in.right - in.left - 2));
  c->rt->PushAxisAlignedClip(&in, D2D1_ANTIALIAS_MODE_ALIASED);
  const D2D1_RECT_F line = D2D1::RectF(in.left - shift, in.top, in.left - shift + 2000, in.bottom);
  if (c->rt && g.fonts.field && g.glyph_text) {
    draw_masks(masks_for(value, g.fonts.field, line.left, line.top, 2000, in.bottom - in.top), ink(theme.text));
  } else if (c->rt && g.fonts.field) {
    IDWriteTextLayout* layout = nullptr;
    if (SUCCEEDED(g.dw->CreateTextLayout(value.c_str(), static_cast<UINT32>(value.size()), g.fonts.field, 2000,
                                         in.bottom - in.top, &layout))) {
      layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
      c->rt->DrawTextLayout(pt(line.left, line.top), layout, ink(theme.text));
      layout->Release();
    }
  }
  if (focused && g.caret_on) vline(in.left - shift + caret_x, in.top + 3, in.bottom - 3, theme.text);
  c->rt->PopAxisAlignedClip();
  clickable(id, r, [id, &value] {
    g.focus = id;
    g.caret = value.size();
    g.caret_on = true;
  }, Cursor::Beam);
}

void explorer_highlight(const D2D1_RECT_F& r, bool selected, float hv) {
  if (selected) {
    fill_vgrad(r, 2, {{0, tone(0xDCEBFC, 0x2B4A68)}, {1, tone(0xC1DBFC, 0x244260)}});
    stroke_round(inset(r, 1.5f), 1.5f, kWhite, theme.dark ? 0.06f : 0.5f);
    stroke_round(inset(r, 0.5f), 2, tone(0x7DA2CE, 0x4C7FB0));
  } else if (hv > 0.01f) {
    fill_vgrad(r, 2, {{0, tone(0xFAFBFD, 0x2A2F35)}, {1, tone(0xEBF3FD, 0x2C3540)}}, hv);
    stroke_round(inset(r, 0.5f), 2, tone(0xB8D6FB, 0x3E5B78), hv);
  }
}

void close_settings();
void apply_settings();

std::wstring headline() {
  switch (g.stage) {
    case Stage::Unpacking: return L"Setting up Blox7";
    case Stage::Launching: return L"Starting Roblox";
    case Stage::Running: return L"Roblox is running";
    case Stage::Failed:
      return !g.unpack_error.empty() ? L"Couldn't set up Blox7" : g.crashed ? L"Roblox crashed" : L"Roblox didn't start";
    default: return g.version.empty() ? L"Ready to download Roblox" : L"Roblox " + g.version + L" is ready to play";
  }
}

std::wstring wrong_clock_date(const std::vector<std::wstring>& lines) {
  bool refused = false;
  for (const std::wstring& line : lines)
    if (line.find(L"certificate is not yet valid") != std::wstring::npos) refused = true;
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(GetModuleHandleW(nullptr));
  const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const BYTE*>(dos) + dos->e_lfanew);
  const DWORD linked = nt->FileHeader.TimeDateStamp;
  FILETIME now;
  GetSystemTimeAsFileTime(&now);
  const ULONG64 ticks = (static_cast<ULONG64>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
  const ULONG64 built = static_cast<ULONG64>(linked) * 10000000 + 116444736000000000ull;
  if (!refused && !(linked && ticks + 864000000000ull < built)) return {};
  SYSTEMTIME local;
  GetLocalTime(&local);
  static const wchar_t* const kMonths[] = {L"January", L"February", L"March",     L"April",   L"May",      L"June",
                                           L"July",    L"August",   L"September", L"October", L"November", L"December"};
  wchar_t date[40];
  std::swprintf(date, 40, L"%u %ls %u", local.wDay, kMonths[(local.wMonth + 11) % 12], local.wYear);
  return date;
}

bool nvidia_ended(DWORD code) { return (code >> 16) == 0x6E76; }

constexpr DWORD kBadArgumentsExit = 64, kAlreadyRunningExit = 75, kMadeRoomExit = 76, kFatalExit = 127;
constexpr DWORD kNoMemoryStatus = 0xC0000017, kCommitLimitStatus = 0xC000012D;
constexpr wchar_t kBadLinkLine[] = L"Blox7 can't open this kind of Roblox link.";
constexpr wchar_t kAlreadyOpenLine[] = L"Blox7 is already open, close it first.";
constexpr wchar_t kNoMemoryLine[] = L"Out of memory. Close other programs or make the page file bigger.";
constexpr wchar_t kNoMemoryFullDiskLine[] = L"Out of memory. Free up space on %lc: or close other programs.";
constexpr wchar_t kNoGraphicsMemoryLine[] = L"Out of graphics memory. Close other programs or pick Low in Settings.";
constexpr wchar_t kSmallerTexturesLine[] = L"Out of graphics memory. Try again, textures will use less of it now.";

bool exception_exit(DWORD code) { return (code & 0xC0000000u) == 0xC0000000u || code == 0x80000003u || code == 0xE06D7363u; }

bool crash_exit(DWORD code) {
  return exception_exit(code) || code == kFatalExit || code == 128 + 4 || code == 128 + 5 || code == 128 + 6 ||
         code == 128 + 7 || code == 128 + 8 || code == 128 + 11 || code == 128 + 31;
}

bool quiet_exit(DWORD code) { return code == 0 || code == kAlreadyRunningExit || code == kMadeRoomExit; }

bool ended_well(DWORD code) {
  return quiet_exit(code) || (g.window_seen && !crash_exit(code) && !nvidia_ended(code) && code != kDirect3D9Exit);
}

const wchar_t* nvidia_ended_line() {
  return g.backend == L"OpenGL ES" ? L"NVIDIA's driver closed Roblox. Vulkan in Settings survives driver restarts."
                                   : L"NVIDIA's driver closed Roblox. Start it again.";
}

ULONGLONG webview2_failure_time() {
  wchar_t home[MAX_PATH];
  WIN32_FILE_ATTRIBUTE_DATA info;
  if (!wv2_home(home, MAX_PATH) ||
      !GetFileAttributesExW((std::wstring(home) + L"\\setup-error.txt").c_str(), GetFileExInfoStandard, &info))
    return 0;
  return (static_cast<ULONGLONG>(info.ftLastWriteTime.dwHighDateTime) << 32) | info.ftLastWriteTime.dwLowDateTime;
}

void end_webview2() {
  const wv2_status last = g.webview2;
  g.webview2 = {};
  g.webview2_job = false;
  g.webview2_wait = 0;
  if (!webview2_setup_wanted(g.paths)) {
    g.webview2.state = WV2_STATE_DONE;
    g.webview2_ready = GetTickCount64() + 5000;
    return;
  }
  int error = last.state == WV2_STATE_FAILED ? last.error : WV2_OK;
  if (error == WV2_OK && webview2_failure_time() != g.webview2_failure) error = wv2_last_error(nullptr);
  g.webview2.state = WV2_STATE_FAILED;
  g.webview2.error = error == WV2_OK ? WV2_ERROR_INTERNAL : error;
}

void begin_webview2() {
  g.webview2 = {};
  g.webview2.state = WV2_STATE_PREPARING;
  g.webview2_job = false;
  g.webview2_failure = webview2_failure_time();
  g.webview2_wait = GetTickCount64() + 60000;
  if (!wv2_setup_spawn(g.paths.exe.c_str(), 0)) end_webview2();
}

bool webview2_row() {
  return g.stage == Stage::Ready && g.webview2.state != WV2_STATE_IDLE &&
         (g.webview2.state != WV2_STATE_FAILED || g.detail.empty());
}

bool webview2_failed() { return webview2_row() && g.webview2.state == WV2_STATE_FAILED; }
bool webview2_retry() { return webview2_failed() && !g.webview2_job; }
bool webview2_bar() { return webview2_row() && g.webview2.state < WV2_STATE_DONE; }

float webview2_fraction() {
  const wv2_status& s = g.webview2;
  if (s.state == WV2_STATE_PREPARING || s.total <= 0) return -1;
  return static_cast<float>(std::clamp<LONGLONG>(s.done, 0, s.total)) / static_cast<float>(s.total);
}

std::wstring webview2_line() {
  const wv2_status& s = g.webview2;
  const LONGLONG done = std::clamp<LONGLONG>(s.done, 0, std::max<LONGLONG>(s.total, 0));
  wchar_t line[64];
  if (s.state == WV2_STATE_DOWNLOADING && s.total > 0) {
    std::swprintf(line, 64, L"Setting up WebView2: %d of %d MB", static_cast<int>(done / 1000000),
                  static_cast<int>(s.total / 1000000));
    return line;
  }
  if (s.state == WV2_STATE_UNPACKING && s.total > 0) {
    std::swprintf(line, 64, L"Setting up WebView2: %d%%", static_cast<int>(done * 100 / s.total));
    return line;
  }
  if (s.state == WV2_STATE_DONE) return L"WebView2 is ready.";
  if (s.state != WV2_STATE_FAILED) return L"Setting up WebView2...";
  return std::wstring(L"Couldn't set up WebView2: ") + wv2_error_text(s.error) + L".";
}

float download_fraction() {
  const UpdateState& u = g.update;
  if (g.stage != Stage::Launching || (u.phase != L"downloading" && u.phase != L"shaders") || u.total == 0) return -1;
  return static_cast<float>(std::min(u.done, u.total)) / static_cast<float>(u.total);
}

std::wstring download_line(const UpdateState& u) {
  wchar_t line[64];
  if (u.total > 0) {
    std::swprintf(line, 64, L"Downloading Roblox, %d of %d MB", static_cast<int>(std::min(u.done, u.total) / 1000000),
                  static_cast<int>(u.total / 1000000));
    return line;
  }
  if (u.done >= 1000000) {
    std::swprintf(line, 64, L"Downloading Roblox, %d MB so far", static_cast<int>(u.done / 1000000));
    return line;
  }
  return L"Downloading Roblox, about 160 MB the first time...";
}

std::wstring shaders_line(const UpdateState& u) {
  wchar_t line[64];
  std::swprintf(line, 64, L"Preparing shaders, %d%% done. Only needed after an update.",
                u.total ? static_cast<int>(std::min(u.done, u.total) * 100 / u.total) : 0);
  return line;
}

std::wstring status_line() {
  wchar_t line[160];
  switch (g.stage) {
    case Stage::Unpacking:
      std::swprintf(line, 160, g.repairing ? L"Repairing the runtime, %d%% done." : L"Unpacking the runtime, %d%% done. This only happens once.",
                    static_cast<int>(g.unpacked.load() * 100 + 0.5));
      return line;
    case Stage::Launching: return g.detail.empty() ? L"Waiting for Roblox's window..." : g.detail;
    case Stage::Running: return g.detail.empty() ? L"Close Roblox to come back here." : g.detail;
    case Stage::Failed:
      if (!g.unpack_error.empty()) return g.unpack_error;
      if (g.crashed) {
        if (!g.fatal.empty()) return g.fatal;
        if (!g.crash_module.empty())
          std::swprintf(line, 160, L"It crashed in %ls (exception 0x%08lX).", g.crash_module.c_str(), g.exit_code);
        else if (exception_exit(g.exit_code)) std::swprintf(line, 160, L"It crashed (exception 0x%08lX).", g.exit_code);
        else std::swprintf(line, 160, L"It stopped with code %lu.", g.exit_code);
        return line;
      }
      if (!g.removed.empty()) return g.removed;
      if (!g.wrong_date.empty()) return L"Windows says it's " + g.wrong_date + L". Set the right date and try again.";
      if (g.gpu_too_old)
        return !g.gpu_trouble.empty() ? g.gpu_trouble : L"Update the graphics driver, Roblox needs a DirectX 10 card or newer.";
      if (nvidia_ended(g.exit_code)) return nvidia_ended_line();
      if (!g.fatal.empty()) return g.fatal;
      if (g.backend != L"Vulkan") std::swprintf(line, 160, L"It exited with code %lu.", g.exit_code);
      else std::swprintf(line, 160, L"It exited with code %lu. Try OpenGL ES in Settings if it keeps happening.", g.exit_code);
      return line;
    default:
      if (webview2_row()) return webview2_line();
      if (g.detail.empty() && !g.waiting_version.empty() && !g.version.empty())
        return L"Roblox " + g.waiting_version + L" doesn't run on Direct3D 9 yet, " + g.version + L" stays for now.";
      return g.detail;
  }
}

bool driver_row() { return g.stage == Stage::Failed && g.gpu_too_old && g.wrong_date.empty() && !g.driver_link.empty(); }

bool page_file_row() { return g.stage == Stage::Failed && g.low_memory && g.wrong_date.empty(); }

std::wstring shown_status() { return fitted(status_line(), g.fonts.body, kStatusWidth * 3.5f); }

float status_height(const std::wstring& status) {
  IDWriteTextLayout* layout = nullptr;
  DWRITE_TEXT_METRICS metrics{};
  if (g.fonts.paragraph && SUCCEEDED(g.dw->CreateTextLayout(status.c_str(), static_cast<UINT32>(status.size()),
                                                            g.fonts.paragraph, kStatusWidth, 200, &layout))) {
    layout->GetMetrics(&metrics);
    layout->Release();
  }
  return 15.0f * static_cast<float>(std::max<UINT32>(1, metrics.lineCount));
}

float main_content_height() {
  float h = 101;
  if (const std::wstring status = shown_status(); !status.empty()) h += status_height(status) + 5;
  if ((g.stage == Stage::Failed && !g.wrong_date.empty()) || driver_row() || page_file_row()) h += 20;
  if (webview2_retry()) h += 20;
  if (busy() || webview2_bar()) h += 22;
  if (g.stage == Stage::Failed && g.details) h += 11 + 16 + 15 * static_cast<float>(std::max<size_t>(1, g.error_lines.size())) + 7 + 15;
  return h;
}

void fit_main_window() {
  if (!g.main.hwnd) return;
  const float wanted = main_content_height() + kCommandHeight;
  if (std::fabs(wanted - g.main.height) < 0.5f) return;
  RECT frame = {0, 0, static_cast<LONG>(std::lround(kMainWidth * g.main.dpi / 96)), static_cast<LONG>(std::lround(wanted * g.main.dpi / 96))};
  const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(g.main.hwnd, GWL_STYLE));
  AdjustWindowRectEx(&frame, style, FALSE, 0);
  if (IsIconic(g.main.hwnd)) {
    WINDOWPLACEMENT placement{};
    placement.length = sizeof placement;
    GetWindowPlacement(g.main.hwnd, &placement);
    placement.rcNormalPosition.bottom = placement.rcNormalPosition.top + (frame.bottom - frame.top);
    SetWindowPlacement(g.main.hwnd, &placement);
    return;
  }
  SetWindowPos(g.main.hwnd, nullptr, 0, 0, frame.right - frame.left, frame.bottom - frame.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void draw_main() {
  const float w = c->width, content = main_content_height();
  fill_rect(D2D1::RectF(0, 0, w, content), ink(theme.window));
  draw_logo(31, 32, 32);
  const float x = 62, tw = w - x - kMargin;
  text(headline(), g.fonts.instruction, rect(x, 9, tw, 22), theme.instruction);
  const std::pair<const wchar_t*, std::wstring> facts[] = {
      {L"Renderer:", g.backend},
      {L"Quality:", quality_line(g.settings)},
      {L"Device:", device_name(g.settings.device)}};
  float y = 37;
  for (const auto& [label, value] : facts) {
    text(label, g.fonts.body, rect(x, y, 64, 15), theme.secondary);
    text(value, g.fonts.body, rect(x + 64, y, tw - 64, 15), theme.text);
    y += 17;
  }
  y += 9;
  const std::wstring status = shown_status();
  if (!status.empty()) {
    const float rows = status_height(status);
    text(status, rows > 15 ? g.fonts.paragraph : g.fonts.body, rect(x, y, tw, rows),
         g.stage == Stage::Failed || webview2_failed() ? theme.error : theme.text);
    y += rows + 5;
  }
  if (g.stage == Stage::Failed && !g.wrong_date.empty()) {
    link(kDateLink, x, y, L"Open the Date and Time settings", [] {
      ShellExecuteW(g.main.hwnd, L"open", L"control.exe", L"timedate.cpl", nullptr, SW_SHOWNORMAL);
    });
    y += 20;
  }
  if (driver_row()) {
    link(kDriverLink, x, y, L"Find the driver on Microsoft's site", [] {
      ShellExecuteW(g.main.hwnd, L"open", g.driver_link.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    });
    y += 20;
  }
  if (page_file_row()) {
    link(kPageFileLink, x, y, L"Open the page file settings", [] {
      ShellExecuteW(g.main.hwnd, L"open", L"SystemPropertiesPerformance.exe", L"/pagefile", nullptr, SW_SHOWNORMAL);
    });
    y += 20;
  }
  if (webview2_retry()) {
    link(kWebView2Link, x, y, L"Try again", [] {
      begin_webview2();
      fit_main_window();
    });
    y += 20;
  }
  if (busy()) {
    const float done = g.stage == Stage::Launching ? download_fraction() : static_cast<float>(g.unpacked.load());
    progress_bar(rect(x, y, tw, 15), done, done < 0);
    y += 22;
  } else if (webview2_bar()) {
    const float done = webview2_fraction();
    progress_bar(rect(x, y, tw, 15), done, done < 0);
    y += 22;
  }
  if (g.stage == Stage::Failed && g.details) {
    y += 7;
    const float rows = static_cast<float>(std::max<size_t>(1, g.error_lines.size()));
    const D2D1_RECT_F box = D2D1::RectF(kMargin, y, w - kMargin, y + 16 + rows * 15);
    fill_rect(box, ink(tone(0xFBFBFB, 0x1A1A1A)));
    stroke_rect(box, theme.box_edge);
    float ly = box.top + 8;
    if (g.error_lines.empty())
      text(L"(no session log yet)", g.fonts.mono, rect(box.left + 7, ly, box.right - box.left - 14, 15),
           theme.secondary);
    for (const std::wstring& entry : g.error_lines) {
      text(entry, g.fonts.mono, rect(box.left + 7, ly, box.right - box.left - 14, 15), theme.text);
      ly += 15;
    }
    link(kLogsLink, kMargin, box.bottom + 7, L"Open the logs folder", [] {
      refresh_log_sizes(g.paths);
      ShellExecuteW(g.main.hwnd, L"open", logs_dir(g.paths).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    });
  }

  const D2D1_RECT_F bar = D2D1::RectF(0, content, w, content + kCommandHeight);
  fill_rect(bar, ink(theme.face));
  hline(0, w, bar.top, theme.separator);
  const float by = bar.top + kMargin;
  float discord_x = kMargin;
  if (g.stage == Stage::Failed && g.unpack_error.empty()) {
    discord_x += 27 + std::max(text_width(L"Show details", g.fonts.body), text_width(L"Hide details", g.fonts.body)) + 18;
    const int id = kDetailsButton;
    const float hv = hover(id);
    const D2D1_POINT_2F center = pt(kMargin + 9.5f, by + 11.5f);
    const uint32_t lit = mix(tone(0xFFFFFF, 0x4A4A4A), tone(0xEAF6FD, 0x3D5468), hv);
    const uint32_t shade = mix(tone(0xE0E0E0, 0x333333), tone(0xA7D9F5, 0x2B4054), hv);
    dot(center, 9.5f, 9.5f, gradient({{0, lit}, {1, shade}}, pt(0, by + 2), pt(0, by + 21)));
    ring(center, 9, ink(mix(tone(0x8E8F8F, 0x6A6A6A), tone(0x3C7FB1, 0x5AA0D6), hv)));
    const float d = g.details ? -1.0f : 1.0f;
    path({pt(center.x - 3.5f, center.y - 1.5f * d), pt(center.x, center.y + 2 * d), pt(center.x + 3.5f, center.y - 1.5f * d)},
         ink(tone(0x333333, 0xE0E0E0)), 1.4f, false);
    const std::wstring label = g.details ? L"Hide details" : L"Show details";
    text(label, g.fonts.body, rect(kMargin + 25, by + 4, 120, 15), theme.text);
    clickable(id, rect(kMargin, by, text_width(label, g.fonts.body) + 27, 23), [] {
      g.details = !g.details;
      fit_main_window();
    });
  }
  discord_link(discord_x, by + 4);
  const float right = w - kMargin;
  push_button(kSettingsButton, rect(right - kButtonWidth, by, kButtonWidth, kButtonHeight), L"Settings...", true,
              [] { open_settings(Tab::Graphics); });
  const bool again = g.stage == Stage::Failed && g.exit_code != kBadArgumentsExit;
  push_button(kPlayButton, rect(right - kButtonWidth * 2 - kGap, by, kButtonWidth, kButtonHeight),
              again ? L"Try again" : L"Play", can_play(), launch, true);
}

void mark_dirty() { g.dirty = true; }

float combo_row(const std::wstring& label, float x, float y, float label_width, float field_width, Control control,
                const std::vector<std::wstring>& labels, size_t selected, bool enabled, std::function<void(size_t)> pick) {
  text(label, g.fonts.body, rect(x, y + 4, label_width - 5, 15), enabled ? theme.text : theme.disabled);
  combo(control, rect(x + label_width, y, field_width, kButtonHeight), labels, selected, enabled, std::move(pick));
  return y + kButtonHeight;
}

bool old_cards_only() { return !g.vulkan_driver && no_directx10_card(); }

size_t shown_renderer(const Settings& s) {
  Settings next = launch_settings(s, g.vulkan_driver);
  if (runs_direct3d9(next)) {
    if (s.renderer_picked || !g.direct3d9_held) return kDirect3D9Item;
    next = without_direct3d9(next);
    if (next.backend == L"direct3d9") return kDirect3D9Item;
  } else if (uses_vulkan(s.backend) && !vulkan_held_back(s)) {
    return kVulkanItem;
  }
  return !next.angle ? kGlesItem : next.warp ? kWarpItem : kAngleItem;
}

bool shows_direct3d9(const Settings& s) { return shown_renderer(s) == kDirect3D9Item; }

bool runs_effects(const Settings& s) { return runs_vulkan(s) || shows_direct3d9(s); }

std::vector<std::wstring> renderer_labels() {
  const bool old = old_cards_only();
  std::wstring trouble = direct3d9_trouble(g.direct3d9, g.pending.gpu);
  if (trouble.empty() && g.direct3d9_held && !g.pending.renderer_picked) trouble = L"failed last time";
  std::vector<std::wstring> labels = {!g.vulkan_driver                 ? L"Vulkan (no Vulkan driver found)"
                                      : modded_driver(g.pending.gpu) ? L"Vulkan (modded driver, may not work)"
                                                                     : L"Vulkan (recommended, fastest)",
                                      old ? L"OpenGL ES (no DirectX 10 card)" : L"OpenGL ES",
                                      old ? L"ANGLE (no DirectX 10 card)" : L"ANGLE (OpenGL ES on Direct3D 11)", kWarpLabel};
  if (kDirect3D9Included) labels.insert(labels.end() - 1, trouble.empty() ? L"Direct3D 9" : L"Direct3D 9 (" + trouble + L")");
  return labels;
}

void page_graphics(const D2D1_RECT_F& page) {
  const float x = page.left + kMargin, w = page.right - page.left - kMargin * 2, ix = x + 9, iw = w - 18;
  float y = page.top + kMargin;
  group(rect(x, y, w, 50), L"Renderer");
  const size_t renderer = shown_renderer(g.pending);
  combo_row(L"Use:", ix, y + 16, 64, iw - 64, kRenderer, renderer_labels(), renderer, true, [](size_t i) {
    g.pending.backend = i == kVulkanItem ? L"direct-vulkan" : i == kDirect3D9Item ? L"direct3d9" : L"opengl";
    g.pending.vulkan_on_modded_driver = i == kVulkanItem && modded_driver(g.pending.gpu);
    g.pending.renderer_picked = true;
    g.pending.angle = i == kAngleItem || i == kWarpItem;
    g.pending.warp = i == kWarpItem;
    mark_dirty();
  });
  y += 50 + kMargin;

  const std::vector<PresetChoice> presets = preset_choices();
  std::vector<std::wstring> preset_labels;
  size_t preset = 0;
  for (size_t i = 0; i < presets.size(); ++i) {
    preset_labels.push_back(presets[i].label);
    if (presets[i].id == g.pending.quality) preset = i;
  }
  const bool locked = quality_locked(g.pending);
  const float quality_height = locked ? 124 : 102;
  group(rect(x, y, w, quality_height), L"Quality");
  combo_row(L"Preset:", ix, y + 16, 64, 200, kQuality, preset_labels, preset, true, [presets](size_t i) {
    g.pending.quality = presets[i].id;
    mark_dirty();
  });
  push_button(kAdvancedButton, rect(ix + iw - kButtonWidth, y + 16, kButtonWidth, kButtonHeight), L"Advanced...", true,
              open_advanced);
  static const int resolutions[] = {0, -1, 10, 8, 7, 6, 5, 4, 3, 2};
  const int tenths = effective_resolution(g.pending);
  Settings automatic = g.pending;
  automatic.resolution = 0;
  std::vector<std::wstring> resolution_labels{L"Auto (" + resolution_name(effective_resolution(automatic)) + L")"};
  size_t resolution = 0;
  for (size_t i = 1; i < std::size(resolutions); ++i) {
    resolution_labels.push_back(resolution_name(resolutions[i]));
    if (resolutions[i] == g.pending.resolution) resolution = i;
  }
  combo_row(L"Resolution:", ix, y + 42, 64, 120, kRenderScale, resolution_labels, resolution, true, [](size_t i) {
    g.pending.resolution = resolutions[i];
    mark_dirty();
  });
  if (tenths >= 2 && tenths <= 8) {
    const SIZE size = scene_size(g.client, tenths);
    text(L"3D at " + std::to_wstring(size.cx) + L" x " + std::to_wstring(size.cy), g.fonts.body,
         rect(ix + 194, y + 46, iw - 194, 15), theme.secondary);
  }
  static const std::vector<std::wstring> texture_modes = {L"auto", L"uncompressed", L"compressed"};
  combo_row(L"Textures:", ix, y + 68, 64, 120, kTextures, {L"Automatic", L"Uncompressed", L"Compressed"},
            index_of(texture_modes, g.pending.textures), runs_vulkan(g.pending) || shows_direct3d9(g.pending), [](size_t i) {
              g.pending.textures = texture_modes[i];
              mark_dirty();
            });
  if (locked)
    text(L"Roblox's in-game graphics slider is locked.", g.fonts.body, rect(ix, y + 99, iw, 15), theme.secondary);
  y += quality_height + kMargin;

  std::vector<std::wstring> labels{L"Automatic"};
  size_t selected = g.pending.gpu.empty() ? 0 : g.gpus.size() + 1;
  for (size_t i = 0; i < g.gpus.size(); ++i) {
    labels.push_back(g.gpus[i].name);
    if (g.gpus[i].id == g.pending.gpu) selected = i + 1;
  }
  std::wstring note;
  const bool choice = g.gpus.size() > 1;
  if (!choice) {
    labels = {g.gpus.empty() ? L"No graphics card listed" : g.gpus[0].name};
    selected = 0;
  } else if (selected > g.gpus.size()) {
    note = L"The card picked earlier is gone, so Roblox picks one.";
  }
  group(rect(x, y, w, note.empty() ? 50 : 72), L"Graphics card");
  combo_row(L"Use:", ix, y + 16, 64, iw - 64, kGpu, labels, selected, choice && renderer != kWarpItem, [](size_t i) {
    g.pending.gpu = i == 0 ? std::wstring() : g.gpus[i - 1].id;
    mark_dirty();
  });
  if (!note.empty()) text(note, g.fonts.body, rect(ix, y + 46, iw, 15), theme.secondary);
}

void page_display(const D2D1_RECT_F& page) {
  const float x = page.left + kMargin, w = page.right - page.left - kMargin * 2, ix = x + 9, iw = w - 18;
  float y = page.top + kMargin;
  std::vector<std::pair<int, int>> sizes;
  for (const auto& size : {std::pair{1280, 720}, std::pair{1366, 768}, std::pair{1600, 900}, std::pair{1920, 1080},
                           std::pair{2560, 1440}, std::pair{3840, 2160}})
    if (size.first <= g.screen_w && size.second <= g.screen_h) sizes.push_back(size);
  if (sizes.empty()) sizes.push_back({1280, 720});
  const std::pair<int, int> current{g.pending.width, g.pending.height};
  if (std::find(sizes.begin(), sizes.end(), current) == sizes.end()) sizes.push_back(current);
  std::vector<std::wstring> labels;
  for (const auto& size : sizes) labels.push_back(std::to_wstring(size.first) + L" x " + std::to_wstring(size.second));

  group(rect(x, y, w, 104), L"Window");
  combo_row(L"Size:", ix, y + 16, 92, 190, kWindowSize, labels,
            static_cast<size_t>(std::find(sizes.begin(), sizes.end(), current) - sizes.begin()), true, [sizes](size_t i) {
              g.pending.width = sizes[i].first;
              g.pending.height = sizes[i].second;
              g.client = startup_client_size(g.paths, g.pending);
              mark_dirty();
            });
  const int windows_scale = static_cast<int>(std::lround(c->dpi * 100 / 96));
  std::vector<int> scales{0};
  for (int s = 100; s <= std::max(200, windows_scale + 50); s += 25) scales.push_back(s);
  if (std::find(scales.begin(), scales.end(), g.pending.ui_scale) == scales.end()) scales.push_back(g.pending.ui_scale);
  std::vector<std::wstring> scale_names;
  for (const int s : scales)
    scale_names.push_back(s == 0                ? L"Same as Windows (" + std::to_wstring(windows_scale) + L"%)"
                          : s == windows_scale ? std::to_wstring(s) + L"% (Windows)"
                                               : std::to_wstring(s) + L"%");
  combo_row(L"UI scale:", ix, y + 46, 92, 190, kUiScale, scale_names,
            static_cast<size_t>(std::find(scales.begin(), scales.end(), g.pending.ui_scale) - scales.begin()), true,
            [scales](size_t i) {
              g.pending.ui_scale = scales[i];
              mark_dirty();
            });
  checkbox(kFullscreen, ix, y + 76, iw, g.pending.fullscreen, L"Start Roblox in fullscreen", [] {
    g.pending.fullscreen = !g.pending.fullscreen;
    g.client = startup_client_size(g.paths, g.pending);
    mark_dirty();
  });
  y += 104 + kMargin;

  group(rect(x, y, w, 50), L"Fullscreen");
  std::vector<int> rates{0};
  for (const int hz : g.rates) rates.push_back(hz);
  if (std::find(rates.begin(), rates.end(), g.pending.refresh_rate) == rates.end()) rates.push_back(g.pending.refresh_rate);
  std::vector<std::wstring> names;
  for (const int hz : rates)
    names.push_back(hz == 0 ? L"Same as the desktop (" + std::to_wstring(g.monitor_hz) + L" Hz)" : std::to_wstring(hz) + L" Hz");
  combo_row(L"Refresh rate:", ix, y + 16, 92, 200, kRefresh, names,
            static_cast<size_t>(std::find(rates.begin(), rates.end(), g.pending.refresh_rate) - rates.begin()), true,
            [rates](size_t i) {
              g.pending.refresh_rate = rates[i];
              mark_dirty();
            });
  y += 50 + kMargin;

  group(rect(x, y, w, 50), L"Launcher");
  std::vector<std::wstring> themes{L"light", L"dark"}, theme_names{L"Light", L"Dark"};
  if (g.os.major >= 10) {
    themes.insert(themes.begin(), L"");
    theme_names.insert(theme_names.begin(), L"Same as Windows");
  }
  const std::wstring chosen = g.os.major < 10 && g.pending.theme.empty() ? L"light" : g.pending.theme;
  combo_row(L"Theme:", ix, y + 16, 92, 190, kTheme, theme_names,
            static_cast<size_t>(std::find(themes.begin(), themes.end(), chosen) - themes.begin()), true,
            [themes](size_t i) {
              g.pending.theme = themes[i];
              mark_dirty();
            });
  y += 50 + kMargin;

  group(rect(x, y, w, 44), L"Desktop");
  const wchar_t* shortcut_label = L"Roblox shortcut that starts Roblox directly";
  checkbox(kRobloxShortcut, ix, y + 16, iw, g.pending.roblox_shortcut, shortcut_label, [] {
    g.pending.roblox_shortcut = !g.pending.roblox_shortcut;
    mark_dirty();
  });
}

std::wstring frame_label(const std::wstring& value) {
  if (value == L"-1") return L"Roblox decides";
  if (value == L"unlimited") return L"No limit";
  if (value == L"display") return L"Match the display";
  return value + L" FPS";
}

void take_rate() {
  const int fps = _wtoi(g.rate_text.c_str());
  g.pending.frame_rate_limit = fps > 0 ? std::to_wstring(std::clamp(fps, kSlowestRate, kFastestRate)) : g.rate_kept;
  mark_dirty();
}

void pick_own_rate() {
  if (_wtoi(g.pending.frame_rate_limit.c_str()) <= 0) g.pending.frame_rate_limit = std::to_wstring(g.monitor_hz);
  g.custom_rate = true;
  g.rate_text = g.rate_kept = g.pending.frame_rate_limit;
  g.focus = kRateField;
  g.caret = g.rate_text.size();
  mark_dirty();
}

std::wstring cache_size_label() {
  if (g.clearing) return L"Clearing...";
  if (!g.cache_known) return L"Counting...";
  const double megabytes = static_cast<double>(g.cache_bytes) / 1048576;
  if (megabytes < 1) return L"Empty";
  wchar_t label[32];
  if (megabytes < 1000) std::swprintf(label, 32, L"%.0f MB", megabytes);
  else std::swprintf(label, 32, L"%.1f GB", megabytes / 1024);
  return label;
}

void count_cache() {
  if (g.clearing) return;
  g.cache_known = false;
  std::thread([paths = g.paths, hwnd = g.main.hwnd] {
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
    PostMessageW(hwnd, kCacheCounted, static_cast<WPARAM>(game_cache_size(paths)), 0);
  }).detach();
}

void clear_cache() {
  const wchar_t* question = L"Roblox downloads your games again the next time you join them, so that takes longer.\n\n"
                            L"Clear the game cache?";
  if (MessageBoxW(g.dialog.hwnd, question, L"Blox7", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
  g.clearing = true;
  std::thread([paths = g.paths, hwnd = g.main.hwnd] {
    const bool cleared = clear_game_cache(paths);
    PostMessageW(hwnd, kCacheCleared, static_cast<WPARAM>(game_cache_size(paths)), cleared);
  }).detach();
}

void page_performance(const D2D1_RECT_F& page) {
  const float x = page.left + kMargin, w = page.right - page.left - kMargin * 2, ix = x + 9, iw = w - 18;
  float y = page.top + kMargin;
  std::vector<std::wstring> values = {L"-1", L"60", L"120", L"144", L"240", L"unlimited"};
  const std::wstring own = std::to_wstring(g.monitor_hz);
  if (std::find(values.begin(), values.end(), own) == values.end()) {
    auto at = values.begin() + 1;
    while (at != values.end() - 1 && _wtoi(at->c_str()) < g.monitor_hz) ++at;
    values.insert(at, own);
  }
  if (g.pending.frame_rate_limit == L"display") values.insert(values.begin() + 1, L"display");
  std::vector<std::wstring> labels;
  for (const std::wstring& value : values) labels.push_back(frame_label(value));
  labels.push_back(L"Custom");
  const bool custom = g.custom_rate || index_of(values, g.pending.frame_rate_limit) == values.size();

  group(rect(x, y, w, 80), L"Frame rate");
  combo_row(L"Limit:", ix, y + 16, 64, 160, kFrameRate, labels,
            custom ? values.size() : index_of(values, g.pending.frame_rate_limit), true, [values](size_t i) {
              if (i == values.size()) return pick_own_rate();
              g.custom_rate = false;
              g.pending.frame_rate_limit = values[i];
              mark_dirty();
            });
  if (custom) {
    if (g.focus != kRateField) g.rate_text = g.rate_kept = g.pending.frame_rate_limit;
    text_field(kRateField, rect(ix + 64 + 160 + kGap, y + 16, 44, kButtonHeight), g.rate_text);
    text(L"FPS", g.fonts.body, rect(ix + 64 + 160 + kGap + 50, y + 20, 40, 15), theme.text);
  }
  static const std::vector<std::wstring> syncs = {L"auto", L"on", L"off"};
  combo_row(L"VSync:", ix, y + 46, 64, 160, kVsync, {L"Automatic", L"On", L"Off"}, index_of(syncs, g.pending.vsync), true,
            [](size_t i) {
              g.pending.vsync = syncs[i];
              mark_dirty();
            });
  y += 80 + kMargin;

  static const std::vector<std::wstring> workers = {L"auto", L"throughput", L"latency"};
  group(rect(x, y, w, 74), L"Processor");
  combo_row(L"Workers:", ix, y + 16, 64, 160, kWorkers, {L"Roblox decides", L"Throughput", L"Latency"},
            index_of(workers, g.pending.worker_mode), true, [](size_t i) {
              g.pending.worker_mode = workers[i];
              mark_dirty();
            });
  checkbox(kThreadedRendering, ix, y + 46, iw, g.pending.threaded_rendering, L"Multithreaded rendering", [] {
    g.pending.threaded_rendering = !g.pending.threaded_rendering;
    mark_dirty();
  });
  y += 74 + kMargin;

  if (g.os.aero()) {
    group(rect(x, y, w, 44), L"Screen sharing");
    checkbox(kAeroOff, ix, y + 16, iw, g.pending.aero_off, L"Turn off Aero while Roblox runs", [] {
      g.pending.aero_off = !g.pending.aero_off;
      mark_dirty();
    });
    y += 44 + kMargin;
  }
  group(rect(x, y, w, 48), L"Game cache");
  text(L"Size:", g.fonts.body, rect(ix, y + 20, 59, 15), theme.text);
  text(cache_size_label(), g.fonts.body, rect(ix + 64, y + 20, 160, 15), theme.text);
  push_button(kClearCache, rect(ix + iw - kButtonWidth, y + 16, kButtonWidth, kButtonHeight), L"Clear...",
              g.cache_known && !g.clearing && g.cache_bytes > 0, clear_cache);
}

void add_flag() {
  std::wstring name = g.name_text, value = g.value_text;
  while (!name.empty() && name.back() == L' ') name.pop_back();
  while (!name.empty() && name.front() == L' ') name.erase(0, 1);
  const std::wstring error = check_fast_flag(name, &value, g.pending);
  if (!error.empty()) {
    g.flag_message = error;
    g.flag_error = true;
    return;
  }
  for (FastFlag& flag : g.flags)
    if (flag.name == name) {
      if (flag.managed) {
        g.flag_message = owner_message(flag.owner);
        g.flag_error = true;
        return;
      }
      flag.value = value;
      g.flag_message = L"Changed " + name + L" to " + value + L".";
      g.flag_error = false;
      g.name_text.clear();
      g.value_text.clear();
      mark_dirty();
      return;
    }
  g.flags.push_back({name, value, false, {}});
  g.flag_selected = static_cast<int>(g.flags.size()) - 1;
  g.flag_message = L"Added " + name + L".";
  g.flag_error = false;
  g.name_text.clear();
  g.value_text.clear();
  g.focus = kNameField;
  g.caret = 0;
  mark_dirty();
}

void remove_flag() {
  if (g.flag_selected < 0 || g.flag_selected >= static_cast<int>(g.flags.size())) return;
  if (g.flags[g.flag_selected].managed) return;
  g.flag_message = L"Removed " + g.flags[g.flag_selected].name + L".";
  g.flag_error = false;
  g.flags.erase(g.flags.begin() + g.flag_selected);
  g.flag_selected = -1;
  mark_dirty();
}

bool run_file_dialog(OPENFILENAMEW& dialog, bool save) {
  using DialogFn = BOOL(WINAPI*)(LPOPENFILENAMEW);
  static HMODULE comdlg = system_library(L"comdlg32.dll");
  const auto run = reinterpret_cast<DialogFn>(GetProcAddress(comdlg, save ? "GetSaveFileNameW" : "GetOpenFileNameW"));
  return run && run(&dialog);
}

std::wstring flags_file_dialog(bool save) {
  wchar_t file[MAX_PATH] = L"ClientAppSettings.json";
  OPENFILENAMEW dialog{};
  dialog.lStructSize = sizeof dialog;
  dialog.hwndOwner = g.dialog.hwnd;
  dialog.lpstrFilter = L"Flag files (*.json)\0*.json\0All files\0*.*\0";
  dialog.lpstrFile = file;
  dialog.nMaxFile = MAX_PATH;
  dialog.lpstrDefExt = L"json";
  dialog.lpstrTitle = save ? L"Export fast flags" : L"Import fast flags";
  dialog.Flags = OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_EXPLORER | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
  if (!run_file_dialog(dialog, save)) return {};
  return file;
}

void import_flags() {
  const std::wstring file = flags_file_dialog(false);
  if (file.empty()) return;
  const size_t before = g.flags.size();
  bool failed = false;
  const std::vector<FastFlag> old = g.flags;
  g.flag_message = import_fast_flags(file, &g.flags, g.pending, &failed);
  g.flag_error = failed;
  if (g.flags.size() != before || g.flags.size() != old.size() ||
      !std::equal(g.flags.begin(), g.flags.end(), old.begin(), [](const FastFlag& a, const FastFlag& b) { return a.value == b.value; }))
    mark_dirty();
}

void export_flags() {
  const std::wstring file = flags_file_dialog(true);
  if (file.empty()) return;
  const std::wstring error = export_fast_flags(file, g.flags);
  g.flag_error = !error.empty();
  g.flag_message = error.empty() ? L"Exported to " + file.substr(file.find_last_of(L"\\/") + 1) + L"." : error;
}

void reset_flags() {
  const int own = reset_fast_flags(&g.flags);
  g.flag_selected = -1;
  g.flag_error = false;
  g.flag_message = own == 0   ? L"These are Blox7's defaults already."
                   : own == 1 ? L"Removed 1 flag, back to Blox7's defaults."
                              : L"Removed " + std::to_wstring(own) + L" flags, back to Blox7's defaults.";
  if (own == 0) return;
  g.name_text.clear();
  g.value_text.clear();
  mark_dirty();
}

bool flag_matches(const FastFlag& flag) {
  if (g.find_text.empty()) return true;
  const auto lower = [](std::wstring text) {
    for (wchar_t& ch : text) ch = static_cast<wchar_t>(towlower(ch));
    return text;
  };
  return lower(flag.name).find(lower(g.find_text)) != std::wstring::npos;
}

void page_flags(const D2D1_RECT_F& page) {
  const float x = page.left + kMargin, w = page.right - page.left - kMargin * 2;
  float y = page.top + kMargin;
  text(L"Find:", g.fonts.body, rect(x, y + 4, 40, 15), theme.text);
  text_field(kFindField, rect(x + 38, y, w - 38 - kButtonWidth * 3 - kGap * 3, kButtonHeight), g.find_text);
  push_button(kImportFlags, rect(x + w - kButtonWidth * 3 - kGap * 2, y, kButtonWidth, kButtonHeight), L"Import...", true, import_flags);
  push_button(kExportFlags, rect(x + w - kButtonWidth * 2 - kGap, y, kButtonWidth, kButtonHeight), L"Export...", !g.flags.empty(), export_flags);
  push_button(kResetFlags, rect(x + w - kButtonWidth, y, kButtonWidth, kButtonHeight), L"Reset all", true, reset_flags);
  y += kButtonHeight + kGap;

  constexpr float header = 22, row = 20;
  const int visible = 6;
  const D2D1_RECT_F list = rect(x, y, w, header + row * visible + 2);
  g.flag_list_area = list;
  fill_rect(list, ink(theme.window));
  stroke_rect(list, theme.list_edge);
  const float name_width = (w - 2) * 0.66f;
  fill_vgrad(D2D1::RectF(list.left + 1, list.top + 1, list.right - 1, list.top + header), 0,
             {{0, tone(kWhite, 0x2A2A2A)}, {1, tone(0xF6F7F9, 0x262626)}});
  hline(list.left + 1, list.right - 1, list.top + header - 1, tone(0xE5E5E5, 0x3A3A3A));
  vline(list.left + 1 + name_width, list.top + 4, list.top + header - 4, tone(0xE3E8EC, 0x404040));
  text(L"Name", g.fonts.field, D2D1::RectF(list.left + 7, list.top + 1, list.left + name_width, list.top + header),
       theme.header_text);
  text(L"Value", g.fonts.field,
       D2D1::RectF(list.left + name_width + 8, list.top + 1, list.right - 6, list.top + header), theme.header_text);

  std::vector<int> shown;
  for (int i = 0; i < static_cast<int>(g.flags.size()); ++i)
    if (flag_matches(g.flags[i])) shown.push_back(i);
  const int count = static_cast<int>(shown.size());
  g.flag_scroll = std::clamp(g.flag_scroll, 0, std::max(0, count - visible));
  const bool scrolling = count > visible;
  const float rows_right = scrolling ? list.right - 12 : list.right - 2;
  if (count == 0)
    text(g.flags.empty() ? L"No fast flags yet. Add one below." : L"No flag matches.", g.fonts.centered,
         D2D1::RectF(list.left, list.top + header, list.right, list.bottom - 1), theme.secondary);
  for (int k = g.flag_scroll; k < std::min(count, g.flag_scroll + visible); ++k) {
    const int i = shown[k];
    const FastFlag& flag = g.flags[i];
    const float ry = list.top + header + 1 + row * static_cast<float>(k - g.flag_scroll);
    const D2D1_RECT_F item = D2D1::RectF(list.left + 2, ry, rows_right, ry + row - 1);
    const int id = kFlagRowFirst + (k - g.flag_scroll);
    explorer_highlight(item, g.flag_selected == i, g.flag_selected == i ? 0 : hover(id));
    const uint32_t ink_color = flag.managed ? theme.disabled : theme.text;
    text(flag.name, g.fonts.field, D2D1::RectF(item.left + 5, item.top, list.left + name_width - 4, item.bottom), ink_color);
    text(flag.managed ? flag.value + L" (" + flag.owner + L")" : flag.value, g.fonts.field,
         D2D1::RectF(list.left + name_width + 8, item.top, item.right - 4, item.bottom), ink_color);
    clickable(id, item, [i] {
      g.flag_selected = i;
      g.flag_message.clear();
      if (!g.flags[i].managed) {
        g.name_text = g.flags[i].name;
        g.value_text = g.flags[i].value;
      }
    });
  }
  if (scrolling) {
    const D2D1_RECT_F track = D2D1::RectF(list.right - 11, list.top + header + 1, list.right - 2, list.bottom - 2);
    fill_rect(track, ink(tone(0xF4F4F4, 0x262626)));
    const float span = track.bottom - track.top, size = std::max(18.0f, span * visible / count);
    const float top = track.top + (span - size) * g.flag_scroll / std::max(1, count - visible);
    fill_round(D2D1::RectF(track.left + 1, top + 1, track.right - 1, top + size - 1), 2,
               gradient({{0, tone(0xF3F3F3, 0x4A4A4A)}, {1, tone(0xD9D9D9, 0x404040)}}, pt(track.left, 0),
                        pt(track.right, 0)));
    stroke_round(D2D1::RectF(track.left + 1.5f, top + 1.5f, track.right - 1.5f, top + size - 1.5f), 2,
                 tone(0x9A9A9A, 0x5E5E5E));
  }
  y = list.bottom + kMargin;

  text(L"Name:", g.fonts.body, rect(x, y + 4, 40, 15), theme.text);
  text_field(kNameField, rect(x + 38, y, 168, kButtonHeight), g.name_text);
  text(L"Value:", g.fonts.body, rect(x + 217, y + 4, 40, 15), theme.text);
  text_field(kValueField, rect(x + 255, y, w - 255 - 58, kButtonHeight), g.value_text);
  push_button(kAddFlag, rect(x + w - 51, y, 51, kButtonHeight), L"Add", !g.name_text.empty(), add_flag);
  y += kButtonHeight + kGap;

  const bool removable = g.flag_selected >= 0 && g.flag_selected < static_cast<int>(g.flags.size()) &&
                         !g.flags[g.flag_selected].managed;
  if (!g.flag_message.empty())
    text(g.flag_message, g.fonts.body, rect(x, y + 4, w - kButtonWidth - kGap, 15),
         g.flag_error ? theme.error : theme.secondary);
  push_button(kRemoveFlag, rect(x + w - kButtonWidth, y, kButtonWidth, kButtonHeight), L"Remove", removable, remove_flag);

  const float wy = page.bottom - kMargin - 15;
  warning_sign(x, wy + 1);
  text(L"Some flags send capability bits to Roblox. Use at your own risk.", g.fonts.body, rect(x + 21, wy, w - 21, 15),
       theme.secondary);
}

Glyph device_glyph(DeviceKind kind) { return kind == DeviceKind::kPc ? Glyph::Pc : Glyph::Phone; }

void page_device(const D2D1_RECT_F& page) {
  const float x = page.left + kMargin, w = page.right - page.left - kMargin * 2;
  float y = page.top + kMargin;
  const std::wstring current = canonical_device(g.pending.device);
  bool known = false;
  for (const DeviceChoice& device : g.devices) known |= device.id == current;
  text(known ? L"Roblox sees Blox7 as this device."
             : L"config.yaml asks for \"" + g.pending.device + L"\". Picking a device here replaces it.",
       g.fonts.body, rect(x, y, w, 15), theme.text);
  y += 15 + kGap;
  constexpr float tile_height = 36, gap = 4;
  const float tile_width = (w - gap) / 2;
  for (size_t i = 0; i < g.devices.size(); ++i) {
    const DeviceChoice& device = g.devices[i];
    const D2D1_RECT_F tile = rect(x + (tile_width + gap) * static_cast<float>(i % 2),
                                  y + (tile_height + gap) * static_cast<float>(i / 2), tile_width, tile_height);
    const bool checked = device.id == current;
    const int id = option_id(kProfile, i);
    explorer_highlight(tile, checked, checked ? 0 : hover(id));
    draw_glyph(device_glyph(device.kind), tile.left + 5, tile.top + 4, 28);
    text(device.name, g.fonts.body, D2D1::RectF(tile.left + 38, tile.top + 3, tile.right - 4, tile.top + 18),
         theme.text);
    text(device.detail, g.fonts.body, D2D1::RectF(tile.left + 38, tile.top + 18, tile.right - 4, tile.top + 33),
         theme.secondary);
    if (!checked)
      clickable(id, tile, [i] {
        g.pending.device = g.devices[i].id;
        mark_dirty();
      });
  }
}

void page_about(const D2D1_RECT_F& page) {
  const float x = page.left + kMargin, w = page.right - page.left - kMargin * 2;
  float y = page.top + kMargin;
  draw_logo(x + 24, y + 24, 36);
  text(L"Blox7", g.fonts.instruction, rect(x + 60, y, w - 60, 21), theme.instruction);
  text(L"Version 0.8", g.fonts.body, rect(x + 60, y + 24, w - 60, 15), theme.secondary);
  text(L"Roblox ported back to Windows 7.", g.fonts.body, rect(x + 60, y + 39, w - 60, 15), theme.text);
  y += 66;
  text(L"Runs Roblox's Android app natively on Windows Vista through 11. Built on Mocktail by komaruworld.",
       g.fonts.paragraph, rect(x, y, w, 32), theme.text);
  y += 40;
  text(L"Blox7 is not affiliated with or endorsed by Roblox Corporation or Microsoft. Roblox and the Roblox logo are "
       L"trademarks of Roblox Corporation. Windows is a trademark of Microsoft.",
       g.fonts.paragraph, rect(x, y, w, 46), theme.secondary);
  y += 58;
  link(kDataLink, x, y, L"Open the data folder", [] { ShellExecuteW(g.dialog.hwnd, L"open", g.paths.data.c_str(), nullptr, nullptr, SW_SHOWNORMAL); });
  link(kLogsLink, x + 140, y, L"Open the logs folder", [] {
    refresh_log_sizes(g.paths);
    ShellExecuteW(g.dialog.hwnd, L"open", logs_dir(g.paths).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
  });
  link(kLicensesLink, x + 280, y, L"View licenses", [] {
    const std::wstring notices = g.paths.runtime + L"\\THIRD-PARTY-NOTICES.txt";
    ShellExecuteW(g.dialog.hwnd, L"open", notices.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
  });
  y += 28;
  checkbox(kSelfUpdate, x, y, w, g.pending.self_update, L"Get new versions of Blox7 as they come out", [] {
    g.pending.self_update = !g.pending.self_update;
    mark_dirty();
  });
  y += 23;
  checkbox(kJoinLinks, x, y, w, g.pending.join_links, L"Join games from roblox.com in Blox7", [] {
    g.pending.join_links = !g.pending.join_links;
    mark_dirty();
  });

  const float before = text_width(L"Made with ", g.fonts.body), after = text_width(L" by Zeph", g.fonts.body);
  const float left = std::round(x + (w - before - 11 - after) / 2), cy = page.bottom - kMargin - 15;
  text(L"Made with ", g.fonts.body, rect(left, cy, before + 2, 15), theme.secondary);
  heart(left + before + 5.5f, cy + 8);
  text(L" by Zeph", g.fonts.body, rect(left + before + 11, cy, after + 2, 15), theme.secondary);
}

void slider(Control control, float x, float y, float w, float value, float lo, float hi, bool enabled,
            const std::function<void(float)>& set) {
  const int id = option_id(control, 0);
  const float left = x + 6, right = x + w - 6;
  const float t = std::clamp((value - lo) / (hi - lo), 0.0f, 1.0f);
  const D2D1_RECT_F channel = D2D1::RectF(left - 2, y + 7, right + 2, y + 11);
  fill_rect(channel, ink(tone(0xE7EAEA, 0x1A1A1A)));
  stroke_rect(channel, tone(0xB0B5BA, 0x555555));
  const uint32_t tick = enabled ? tone(0xA0A0A0, 0x6A6A6A) : tone(0xCCCCCC, 0x404040);
  for (int i = 0; i <= 10; ++i)
    vline(std::round(left + (right - left) * static_cast<float>(i) / 10), y + 19, y + 22, tick);
  const float cx = std::round(left + (right - left) * t) + 0.5f;
  const Look look = !enabled ? Look::Disabled : c->pressed == id ? Look::Pressed : Look::Normal;
  static const uint32_t faces[2][4][3] = {
      {{0x707070, 0xF2F2F2, 0xD6D6D6}, {0x3C7FB1, 0xEAF6FD, 0xA7D9F5}, {0x2C628B, 0xC4E5F6, 0x68B3DB},
       {0xADB2B5, 0xF4F4F4, 0xF4F4F4}},
      {{0x6A6A6A, 0x505050, 0x3C3C3C}, {0x5AA0D6, 0x3D5468, 0x2B4054}, {0x4A8CC2, 0x283A4A, 0x1E3042},
       {0x464646, 0x2F2F2F, 0x2F2F2F}}};
  const auto thumb = [&](const uint32_t* face, float alpha) {
    ID2D1LinearGradientBrush* fill = gradient({{0, face[1]}, {1, face[2]}}, pt(0, y + 1), pt(0, y + 17));
    if (fill) fill->SetOpacity(alpha);
    path({pt(cx - 5, y + 1), pt(cx + 5, y + 1), pt(cx + 5, y + 13), pt(cx, y + 18), pt(cx - 5, y + 13)}, fill, 0, true, true);
    path({pt(cx - 5, y + 1), pt(cx + 5, y + 1), pt(cx + 5, y + 13), pt(cx, y + 18), pt(cx - 5, y + 13)}, ink(face[0], alpha), 1,
         true);
  };
  thumb(faces[theme.dark][static_cast<int>(look)], 1);
  if (look == Look::Normal) {
    const float hv = hover(id);
    if (hv > 0.01f) thumb(faces[theme.dark][1], hv);
  }
  if (enabled)
    draggable(id, D2D1::RectF(x, y - 2, x + w, y + 22), [left, right, lo, hi, set](float mx) {
      set(lo + std::clamp((mx - left) / (right - left), 0.0f, 1.0f) * (hi - lo));
    });
}

void browse_shader() {
  wchar_t file[MAX_PATH] = {};
  if (!g.pending.shader.empty()) wcsncpy(file, g.pending.shader.c_str(), MAX_PATH - 1);
  const std::wstring folder = g.paths.runtime + L"\\share\\blox7\\shaders";
  OPENFILENAMEW dialog{};
  dialog.lStructSize = sizeof dialog;
  dialog.hwndOwner = g.dialog.hwnd;
  dialog.lpstrFilter = L"Shaders (*.frag, *.glsl)\0*.frag;*.glsl\0All files\0*.*\0";
  dialog.lpstrFile = file;
  dialog.nMaxFile = MAX_PATH;
  dialog.lpstrInitialDir = folder.c_str();
  dialog.lpstrTitle = L"Pick a custom shader";
  dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_EXPLORER;
  if (!run_file_dialog(dialog, false)) return;
  g.pending.shader = file;
  g.shader_error = compile_shader(g.paths, file, shows_direct3d9(g.pending));
  mark_dirty();
}

void page_effects(const D2D1_RECT_F& page) {
  const float x = page.left + kMargin, w = page.right - page.left - kMargin * 2, ix = x + 9, iw = w - 18;
  float y = page.top + kMargin;
  const bool works = runs_effects(g.pending);
  static const std::vector<std::wstring> presets = {L"off", L"crisp", L"vivid", L"cinematic", L"custom"};
  const float look = works ? 158 : 177;
  group(rect(x, y, w, look), L"Look");
  combo_row(L"Preset:", ix, y + 16, 80, 120, kEffects, {L"Off", L"Crisp", L"Vivid", L"Cinematic", L"Custom"},
            index_of(presets, g.pending.effects), works, [](size_t i) {
              effects_preset(&g.pending, presets[i]);
              mark_dirty();
            });
  checkbox(kFxaa, ix + 214, y + 19, iw - 214, g.pending.fxaa, L"Smooth edges (FXAA)", [] {
    g.pending.fxaa = !g.pending.fxaa;
    mark_dirty();
  }, works);
  struct Row {
    const wchar_t* label;
    Control control;
    float* value;
    float lo, hi, scale;
  };
  const Row rows[] = {{L"Sharpening:", kSharpen, &g.pending.sharpen, 0, 1, 100},
                      {L"Vibrance:", kVibrance, &g.pending.vibrance, -1, 1, 100},
                      {L"Contrast:", kContrast, &g.pending.contrast, 0.5f, 1.5f, 100},
                      {L"Brightness:", kBrightness, &g.pending.brightness, -0.25f, 0.25f, 400}};
  float ry = y + 46;
  for (const Row& row : rows) {
    text(row.label, g.fonts.body, rect(ix, ry + 3, 80, 15), works ? theme.text : theme.disabled);
    slider(row.control, ix + 80, ry, iw - 80 - 48, *row.value, row.lo, row.hi, works, [value = row.value](float v) {
      *value = std::round(v * 100) / 100;
      g.pending.effects = L"custom";
      mark_dirty();
    });
    wchar_t shown[16];
    const int number = static_cast<int>(std::lround(*row.value * row.scale));
    std::swprintf(shown, 16, row.lo < 0 && number > 0 ? L"+%d%%" : L"%d%%", number);
    text(shown, g.fonts.body, rect(ix + iw - 42, ry + 3, 42, 15), works ? theme.text : theme.disabled);
    ry += 26;
  }
  if (!works)
    text(kDirect3D9Included ? L"Effects need the Vulkan or Direct3D 9 renderer (Graphics tab)." : L"Effects need the Vulkan renderer (Graphics tab).",
         g.fonts.body, rect(ix, ry + 2, iw, 15), theme.secondary);
  y += look + kMargin;

  group(rect(x, y, w, g.shader_error.empty() ? 50 : 72), L"Custom shader");
  const D2D1_RECT_F box = rect(ix, y + 16, iw - kButtonWidth * 2 - kGap * 2, kButtonHeight);
  fill_rect(box, ink(works ? theme.window : tone(0xF4F4F4, 0x262626)));
  stroke_rect(box, theme.box_edge);
  const size_t slash = g.pending.shader.find_last_of(L"\\/");
  const std::wstring name = g.pending.shader.empty() ? L"(none)"
                            : slash == std::wstring::npos ? g.pending.shader
                                                          : g.pending.shader.substr(slash + 1);
  text(name, g.fonts.field, D2D1::RectF(box.left + 5, box.top, box.right - 5, box.bottom),
       g.pending.shader.empty() ? theme.disabled : theme.text);
  push_button(kBrowseShader, rect(box.right + kGap, y + 16, kButtonWidth, kButtonHeight), L"Browse...", works, browse_shader);
  push_button(kRemoveShader, rect(box.right + kGap * 2 + kButtonWidth, y + 16, kButtonWidth, kButtonHeight), L"Remove",
              works && !g.pending.shader.empty(), [] {
                g.pending.shader.clear();
                g.shader_error.clear();
                mark_dirty();
              });
  if (!g.shader_error.empty()) text(g.shader_error, g.fonts.body, rect(ix, y + 46, iw, 15), theme.error);
}

std::wstring encoder_label() {
  std::wstring name;
  for (const wchar_t ch : hardware_video_encoder())
    if (ch >= 32 && ch < 127 && !(ch == L' ' && (name.empty() || name.back() == L' '))) name += ch;
  for (const wchar_t* tail : {L" H.264 Encoder MFT", L" Encoder MFT", L" MFT"})
    if (const size_t at = name.find(tail); at != std::wstring::npos) {
      name.erase(at);
      break;
    }
  while (!name.empty() && name.back() == L' ') name.pop_back();
  return name.empty() ? L"Graphics card (none found)" : L"Graphics card (" + name + L")";
}

std::wstring pick_folder(const std::wstring& start, const wchar_t* title) {
  HMODULE ole = system_library(L"ole32.dll");
  using InitFn = HRESULT(WINAPI*)(LPVOID, DWORD);
  using UninitFn = void(WINAPI*)();
  using CreateFn = HRESULT(WINAPI*)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID*);
  using FreeFn = void(WINAPI*)(LPVOID);
  const auto init = ole ? reinterpret_cast<InitFn>(GetProcAddress(ole, "CoInitializeEx")) : nullptr;
  const auto uninit = ole ? reinterpret_cast<UninitFn>(GetProcAddress(ole, "CoUninitialize")) : nullptr;
  const auto create = ole ? reinterpret_cast<CreateFn>(GetProcAddress(ole, "CoCreateInstance")) : nullptr;
  const auto free_memory = ole ? reinterpret_cast<FreeFn>(GetProcAddress(ole, "CoTaskMemFree")) : nullptr;
  if (!init || !uninit || !create || !free_memory) return {};
  static const CLSID kFileOpenDialog = {0xDC1C5A9C, 0xE88A, 0x4DDE, {0xA5, 0xA1, 0x60, 0xF8, 0x2A, 0x20, 0xAE, 0xF7}};
  const HRESULT com = init(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
  std::wstring picked;
  IFileOpenDialog* dialog = nullptr;
  if (SUCCEEDED(create(kFileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, __uuidof(IFileOpenDialog), reinterpret_cast<void**>(&dialog)))) {
    FILEOPENDIALOGOPTIONS options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    dialog->SetTitle(title);
    std::wstring folder = start;
    while (!folder.empty() && GetFileAttributesW(folder.c_str()) == INVALID_FILE_ATTRIBUTES) {
      const size_t slash = folder.find_last_of(L'\\');
      folder = slash == std::wstring::npos || slash < 3 ? std::wstring() : folder.substr(0, slash);
    }
    IShellItem* item = nullptr;
    if (!folder.empty() && SUCCEEDED(SHCreateItemFromParsingName(folder.c_str(), nullptr, __uuidof(IShellItem), reinterpret_cast<void**>(&item)))) {
      dialog->SetFolder(item);
      item->Release();
      item = nullptr;
    }
    if (SUCCEEDED(dialog->Show(g.dialog.hwnd)) && SUCCEEDED(dialog->GetResult(&item))) {
      PWSTR path = nullptr;
      if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) picked = path;
      if (path) free_memory(path);
      item->Release();
    }
    dialog->Release();
  }
  if (SUCCEEDED(com)) uninit();
  return picked;
}

void change_capture_folder(bool videos) {
  Settings defaults = g.pending;
  defaults.screenshots_dir.clear();
  defaults.videos_dir.clear();
  const std::wstring picked =
      pick_folder(capture_folder(g.pending, videos), videos ? L"Pick where videos are saved" : L"Pick where screenshots are saved");
  if (picked.empty()) return;
  (videos ? g.pending.videos_dir : g.pending.screenshots_dir) =
      _wcsicmp(picked.c_str(), capture_folder(defaults, videos).c_str()) == 0 ? std::wstring() : picked;
  mark_dirty();
}

void open_capture_folder(bool videos) {
  const std::wstring folder = capture_folder(g.pending, videos);
  if (folder.empty()) return;
  SHCreateDirectoryExW(nullptr, folder.c_str(), nullptr);
  ShellExecuteW(g.dialog.hwnd, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void page_captures(const D2D1_RECT_F& page) {
  const float x = page.left + kMargin, w = page.right - page.left - kMargin * 2, ix = x + 9, iw = w - 18;
  float y = page.top + kMargin;
  static const int sizes[] = {720, 1080, 1440, 0};
  static const std::vector<std::wstring> qualities = {L"auto", L"high", L"highest"};
  const size_t size = std::find(std::begin(sizes), std::end(sizes), g.pending.capture_size) - std::begin(sizes);
  group(rect(x, y, w, 150), L"Videos");
  combo_row(L"Resolution:", ix, y + 16, 76, 168, kCaptureSize, {L"720p, like a phone", L"1080p", L"1440p", L"Same as the game"},
            size < std::size(sizes) ? size : 0, true, [](size_t i) {
              g.pending.capture_size = sizes[i];
              mark_dirty();
            });
  combo_row(L"Frame rate:", ix, y + 42, 76, 168, kCaptureRate, {L"30 FPS, like a phone", L"60 FPS"}, g.pending.capture_fps == 60 ? 1 : 0,
            true, [](size_t i) {
              g.pending.capture_fps = i == 1 ? 60 : 30;
              mark_dirty();
            });
  combo_row(L"Quality:", ix, y + 68, 76, 168, kCaptureQuality, {L"Roblox decides", L"High", L"Highest"},
            index_of(qualities, g.pending.capture_quality), true, [](size_t i) {
              g.pending.capture_quality = qualities[i];
              mark_dirty();
            });
  combo_row(L"Encoder:", ix, y + 94, 76, iw - 76, kCaptureEncoder, {encoder_label(), L"Processor (OpenH264)"},
            g.pending.capture_processor ? 1 : 0, true, [](size_t i) {
              g.pending.capture_processor = i == 1;
              mark_dirty();
            });
  const SIZE frame = capture_frame(g.client, g.pending);
  wchar_t note[128];
  std::swprintf(note, 128, L"Videos come out at %ld x %ld, about %.0f MB per 30 seconds.", frame.cx, frame.cy,
                std::max(1.0, capture_megabytes(g.client, g.pending)));
  text(note, g.fonts.body, rect(ix, y + 124, iw, 15), theme.secondary);
  y += 150 + kMargin;

  group(rect(x, y, w, 100), L"Saved to");
  const auto folder_row = [&](float row, const wchar_t* label, bool videos, int button) {
    text(label, g.fonts.body, rect(ix, row + 4, 76, 15), theme.text);
    const D2D1_RECT_F box = rect(ix + 76, row, iw - 76 - kButtonWidth - kGap, kButtonHeight);
    fill_rect(box, ink(theme.window));
    stroke_rect(box, theme.box_edge);
    text(capture_folder(g.pending, videos), g.fonts.field,
         D2D1::RectF(box.left + 5, box.top, box.right - 5, box.bottom), theme.text);
    push_button(button, rect(box.right + kGap, row, kButtonWidth, kButtonHeight), L"Change...", true, [videos] { change_capture_folder(videos); });
  };
  folder_row(y + 16, L"Screenshots:", false, kScreenshotsFolder);
  folder_row(y + 44, L"Videos:", true, kVideosFolder);
  link(kScreenshotsLink, ix, y + 76, L"Open screenshots", [] { open_capture_folder(false); });
  link(kVideosLink, ix + 120, y + 76, L"Open videos", [] { open_capture_folder(true); });
  if (!g.pending.screenshots_dir.empty() || !g.pending.videos_dir.empty())
    link(kDefaultFoldersLink, ix + 220, y + 76, L"Use the default folders", [] {
      g.pending.screenshots_dir.clear();
      g.pending.videos_dir.clear();
      mark_dirty();
    });
}

struct ModPicker {
  const wchar_t* label;
  std::wstring Settings::*file;
  int browse, remove;
  const wchar_t* none;
  const wchar_t* filter;
  const wchar_t* title;
  std::wstring (*check)(const std::wstring&);
};

const ModPicker kModPickers[] = {
    {L"Arrow cursor:", &Settings::cursor_arrow, kArrowBrowse, kArrowRemove, L"Roblox's arrow", L"PNG images (*.png)\0*.png\0",
     L"Pick an arrow cursor (a PNG with the tip in the middle)", check_cursor},
    {L"Hand cursor:", &Settings::cursor_hand, kHandBrowse, kHandRemove, L"Roblox's hand", L"PNG images (*.png)\0*.png\0",
     L"Pick a hand cursor (a PNG with the fingertip in the middle)", check_cursor},
    {L"Font:", &Settings::font, kFontBrowse, kFontRemove, L"Roblox's fonts", L"Fonts (*.ttf, *.otf)\0*.ttf;*.otf\0",
     L"Pick a font for Roblox's text", check_font},
    {L"Icon:", &Settings::window_icon, kIconBrowse, kIconRemove, L"Blox7's icon",
     L"Icons and pictures (*.ico, *.png)\0*.ico;*.png\0All pictures\0*.ico;*.png;*.bmp;*.gif;*.jpg;*.jpeg;*.tif;*.tiff\0",
     L"Pick a window icon", check_icon},
};

void browse_mod(size_t index) {
  const ModPicker& picker = kModPickers[index];
  std::wstring& value = g.pending.*picker.file;
  wchar_t file[MAX_PATH] = {};
  if (!value.empty()) wcsncpy(file, value.c_str(), MAX_PATH - 1);
  OPENFILENAMEW dialog{};
  dialog.lStructSize = sizeof dialog;
  dialog.hwndOwner = g.dialog.hwnd;
  dialog.lpstrFilter = picker.filter;
  dialog.lpstrFile = file;
  dialog.nMaxFile = MAX_PATH;
  dialog.lpstrTitle = picker.title;
  dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_EXPLORER;
  if (!run_file_dialog(dialog, false)) return;
  g.mod_error[index] = picker.check(file);
  if (!g.mod_error[index].empty()) return;
  value = file;
  mark_dirty();
}

void open_mods_folder() {
  const std::wstring folder = mods_folder(g.paths);
  SHCreateDirectoryExW(nullptr, (folder + L"\\content").c_str(), nullptr);
  ShellExecuteW(g.dialog.hwnd, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void page_mods(const D2D1_RECT_F& page) {
  const float x = page.left + kMargin, w = page.right - page.left - kMargin * 2, ix = x + 9, iw = w - 18, label = 84;
  float y = page.top + kMargin;
  const auto file_row = [&](float row, size_t index) {
    const ModPicker& picker = kModPickers[index];
    const std::wstring& value = g.pending.*picker.file;
    const std::wstring& error = g.mod_error[index];
    text(picker.label, g.fonts.body, rect(ix, row + 4, label, 15), theme.text);
    const D2D1_RECT_F box = rect(ix + label, row, iw - label - kButtonWidth * 2 - kGap * 2, kButtonHeight);
    fill_rect(box, ink(theme.window));
    stroke_rect(box, theme.box_edge);
    const size_t slash = value.find_last_of(L"\\/");
    const std::wstring shown = !error.empty() ? error : value.empty() ? picker.none : value.substr(slash == std::wstring::npos ? 0 : slash + 1);
    text(shown, g.fonts.field, D2D1::RectF(box.left + 5, box.top, box.right - 5, box.bottom),
         !error.empty() ? theme.error : value.empty() ? theme.disabled : theme.text);
    push_button(picker.browse, rect(box.right + kGap, row, kButtonWidth, kButtonHeight), L"Browse...", true, [index] { browse_mod(index); });
    push_button(picker.remove, rect(box.right + kGap * 2 + kButtonWidth, row, kButtonWidth, kButtonHeight), L"Remove", !value.empty(),
                [index] {
                  (g.pending.*kModPickers[index].file).clear();
                  g.mod_error[index].clear();
                  mark_dirty();
                });
  };

  group(rect(x, y, w, 100), L"Roblox");
  file_row(y + 16, 0);
  file_row(y + 44, 1);
  file_row(y + 72, 2);
  y += 100 + kMargin;

  group(rect(x, y, w, 72), L"Window");
  text(L"Title:", g.fonts.body, rect(ix, y + 20, label, 15), theme.text);
  const D2D1_RECT_F title = rect(ix + label, y + 16, iw - label, kButtonHeight);
  text_field(kTitleField, title, g.pending.window_title);
  if (g.pending.window_title.empty() && g.focus != kTitleField)
    text(L"Roblox", g.fonts.field, D2D1::RectF(title.left + 4, title.top + 1, title.right - 4, title.bottom - 1),
         theme.disabled);
  file_row(y + 44, 3);
  y += 72 + kMargin;

  link(kModsLink, x, y, L"Open the mods folder", open_mods_folder);
}

void draw_tabs(const D2D1_RECT_F& strip) {
  float x = strip.left + 2;
  D2D1_RECT_F chosen{};
  for (size_t i = 0; i < std::size(kTabs); ++i) {
    const float w = text_width(kTabs[i].label, g.fonts.body) + 12;
    const bool selected = g.tab == kTabs[i].tab;
    const int id = kTabFirst + static_cast<int>(i);
    if (selected) {
      chosen = D2D1::RectF(x - 2, strip.top, x + w + 2, strip.bottom + 1);
    } else {
      const D2D1_RECT_F r = D2D1::RectF(x, strip.top + 2, x + w, strip.bottom);
      fill_vgrad(r, 0, {{0, tone(0xF3F3F3, 0x3A3A3A)}, {0.5f, tone(0xEBEBEB, 0x363636)},
                        {0.5f, tone(0xDDDDDD, 0x313131)}, {1, tone(0xCFCFCF, 0x2E2E2E)}});
      const float hv = hover(id);
      if (hv > 0.01f)
        fill_vgrad(r, 0, {{0, tone(0xEAF6FD, 0x3D5468)}, {0.5f, tone(0xD9F0FC, 0x384E62)},
                          {0.5f, tone(0xBEE6FD, 0x2F4558)}, {1, tone(0xA7D9F5, 0x2B4054)}}, hv);
      const uint32_t edge = mix(theme.tab_edge, tone(0x3C7FB1, 0x5AA0D6), hv);
      hline(r.left, r.right, r.top, edge);
      vline(r.left, r.top, r.bottom, edge);
      vline(r.right - 1, r.top, r.bottom, edge);
      text(kTabs[i].label, g.fonts.centered, D2D1::RectF(r.left, r.top + 1, r.right, r.bottom), theme.text);
      clickable(id, r, [tab = kTabs[i].tab] {
        g.tab = tab;
        g.focus = 0;
      });
    }
    x += w;
  }
  if (chosen.right > chosen.left) {
    fill_rect(chosen, ink(theme.window));
    hline(chosen.left, chosen.right, chosen.top, theme.tab_edge);
    vline(chosen.left, chosen.top, chosen.bottom, theme.tab_edge);
    vline(chosen.right - 1, chosen.top, chosen.bottom, theme.tab_edge);
    for (size_t i = 0; i < std::size(kTabs); ++i)
      if (g.tab == kTabs[i].tab)
        text(kTabs[i].label, g.fonts.centered, D2D1::RectF(chosen.left, chosen.top, chosen.right, chosen.bottom - 2),
             theme.text);
  }
}

void draw_dialog() {
  const float w = c->width, h = c->height;
  fill_rect(D2D1::RectF(0, 0, w, h), ink(theme.face));
  const D2D1_RECT_F strip = D2D1::RectF(kMargin, kMargin, w - kMargin, kMargin + kTabHeight);
  const D2D1_RECT_F page = D2D1::RectF(kMargin, strip.bottom, w - kMargin, h - kMargin - kButtonHeight - kMargin);
  fill_rect(page, ink(theme.window));
  stroke_rect(page, theme.tab_edge);
  draw_tabs(strip);
  const D2D1_RECT_F inner = inset(page, 1);
  switch (g.tab) {
    case Tab::Graphics: page_graphics(inner); break;
    case Tab::Display: page_display(inner); break;
    case Tab::Effects: page_effects(inner); break;
    case Tab::Mods: page_mods(inner); break;
    case Tab::Captures: page_captures(inner); break;
    case Tab::Performance: page_performance(inner); break;
    case Tab::Flags: page_flags(inner); break;
    case Tab::Device: page_device(inner); break;
    case Tab::About: page_about(inner); break;
  }
  const float by = h - kMargin - kButtonHeight, right = w - kMargin;
  push_button(kApplyButton, rect(right - kButtonWidth, by, kButtonWidth, kButtonHeight), L"Apply", g.dirty, apply_settings);
  push_button(kCancelButton, rect(right - kButtonWidth * 2 - kGap, by, kButtonWidth, kButtonHeight), L"Cancel", true, close_settings);
  push_button(kOkButton, rect(right - kButtonWidth * 3 - kGap * 2, by, kButtonWidth, kButtonHeight), L"OK", true, [] {
    apply_settings();
    if (!g.dirty) close_settings();
  }, true);
}

bool d2d_draws_text() {
  ID2D1DCRenderTarget* rt = nullptr;
  const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
      D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
  if (!g.fonts.body || FAILED(g.d2d->CreateDCRenderTarget(&props, &rt))) return true;
  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof info.bmiHeader;
  info.bmiHeader.biWidth = 8;
  info.bmiHeader.biHeight = -8;
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  void* bits = nullptr;
  HDC dc = CreateCompatibleDC(nullptr);
  HBITMAP pixels = dc ? CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
  HGDIOBJ previous = pixels ? SelectObject(dc, pixels) : nullptr;
  ID2D1SolidColorBrush* brush = nullptr;
  const RECT area{0, 0, 8, 8};
  bool drawn = true;
  if (previous && SUCCEEDED(rt->BindDC(dc, &area)) && SUCCEEDED(rt->CreateSolidColorBrush(rgb(theme.text), &brush))) {
    rt->BeginDraw();
    rt->DrawText(L"x", 1, g.fonts.body, D2D1::RectF(0, 0, 8, 8), brush);
    drawn = SUCCEEDED(rt->EndDraw());
  }
  release(brush);
  release(rt);
  if (previous) SelectObject(dc, previous);
  if (pixels) DeleteObject(pixels);
  if (dc) DeleteDC(dc);
  return drawn;
}

HRESULT draw_frame() {
  c->hits.clear();
  c->popup.active = false;
  c->popup.pick = nullptr;
  for (auto& entry : c->springs)
    if (entry.first < kStateFirst) entry.second.target = 0;
  if (c->masks.size() > 512) drop_masks(*c);
  c->rt->BeginDraw();
  c->rt->SetTransform(D2D1::Matrix3x2F::Identity());
  if (c->draw) c->draw();
  draw_popup();
  return c->rt->EndDraw();
}

HRESULT frame() {
  HRESULT result = draw_frame();
  if (FAILED(result) && result != D2DERR_RECREATE_TARGET && !g.text_checked) {
    g.text_checked = true;
    if (os_info().vista() && !d2d_draws_text()) {
      g.glyph_text = true;
      g.dw->CreateRenderingParams(&g.text_params);
      result = draw_frame();
    }
  }
  return result;
}

void paint() {
  g.clock = static_cast<float>(GetTickCount64() % 3600000) / 1000.0f;
  if (!create_device(*c)) return;
  if (frame() == D2DERR_RECREATE_TARGET) drop_device(*c);
  sync_timer();
}

void repaint(Canvas& canvas) {
  if (canvas.hwnd) InvalidateRect(canvas.hwnd, nullptr, FALSE);
}

void check_direct3d9() {
  if (!kDirect3D9Included) return;
  std::thread([exe = g.paths.exe, hwnd = g.main.hwnd] {
    auto* support = new Direct3D9Support(direct3d9_support(exe));
    if (!PostMessageW(hwnd, kDirect3D9Checked, 0, reinterpret_cast<LPARAM>(support))) delete support;
  }).detach();
}

bool windows_dark() {
  DWORD light = 1, size = sizeof light;
  return RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                      L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size) == ERROR_SUCCESS &&
         light == 0;
}

bool dark_frame(HWND hwnd) {
  if (g.os.major < 10 || g.os.build < 17763) return false;
  using SetAttribute = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
  static const auto set = [] {
    HMODULE dwm = system_library(L"dwmapi.dll");
    return dwm ? reinterpret_cast<SetAttribute>(GetProcAddress(dwm, "DwmSetWindowAttribute")) : nullptr;
  }();
  const BOOL dark = theme.dark;
  return set && SUCCEEDED(set(hwnd, g.os.build >= 18985 ? 20 : 19, &dark, sizeof dark));
}

void follow_theme() {
  const bool dark = g.settings.theme == L"dark" || (g.settings.theme.empty() && windows_dark());
  if (dark == theme.dark) return;
  theme = dark ? kDark : kLight;
  for (Canvas* canvas : {&g.main, &g.dialog, &g.advanced}) {
    if (!canvas->hwnd) continue;
    if (dark_frame(canvas->hwnd)) SendMessageW(canvas->hwnd, WM_NCACTIVATE, canvas->active, 0);
    repaint(*canvas);
  }
}

void apply_settings() {
  if (!g.dirty) return;
  std::wstring error = save_settings(g.paths, g.pending);
  if (error.empty()) error = save_fast_flags(g.paths, g.flags);
  if (error.empty() && g.pending.fullscreen != g.fullscreen_before && !pick_fullscreen(g.paths, g.pending.fullscreen))
    error = L"cannot write the fullscreen setting";
  if (!error.empty()) {
    MessageBoxW(g.dialog.hwnd, (L"Blox7 couldn't save the settings: " + error).c_str(), L"Blox7", MB_ICONERROR);
    return;
  }
  if (g.pending.gpu != g.settings.gpu) check_direct3d9();
  g.pending.renderer_picked = false;
  g.settings = g.pending;
  g.fullscreen_before = g.pending.fullscreen;
  follow_theme();
  own_flags(g.paths, launch_settings(g.settings, g.vulkan_driver));
  g.flags = load_fast_flags(g.paths);
  g.dirty = false;
  refresh_info();
  repaint(g.main);
}

void close_advanced(bool keep) {
  if (!g.advanced.hwnd) return;
  if (!keep) g.pending = g.advanced_before;
  if (!keep || g.pending.advanced == g.advanced_before.advanced) g.dirty = g.advanced_dirty_before;
  EnableWindow(g.dialog.hwnd, TRUE);
  SetForegroundWindow(g.dialog.hwnd);
  DestroyWindow(g.advanced.hwnd);
  repaint(g.dialog);
}

void leave_advanced() {
  const bool changed = g.pending.advanced != g.advanced_before.advanced;
  const int answer =
      changed ? MessageBoxW(g.advanced.hwnd, L"Keep the changes you made?", L"Blox7", MB_YESNOCANCEL | MB_ICONQUESTION) : IDNO;
  if (answer == IDYES || answer == IDNO) close_advanced(answer == IDYES);
}

void draw_advanced() {
  const float w = c->width, h = c->height;
  fill_rect(D2D1::RectF(0, 0, w, h), ink(theme.face));
  const D2D1_RECT_F page = D2D1::RectF(kMargin, kMargin, w - kMargin, h - kMargin - kButtonHeight - kMargin);
  fill_rect(page, ink(theme.window));
  stroke_rect(page, theme.tab_edge);
  const std::vector<AdvancedControl> controls = advanced_controls(g.pending);
  const bool vulkan = runs_vulkan(g.pending);
  const bool scaled_ui = g.pending.ui_scale > 100 || (g.pending.ui_scale == 0 && g.main.dpi > 96);
  const int tenths = effective_resolution(g.pending);
  const float column = (page.right - page.left - kMargin * 3) / 2, label_width = 108, field_width = column - 18 - label_width;
  float tops[2] = {page.top + kMargin, page.top + kMargin};
  const wchar_t* const groups[] = {L"Detail", L"Image", L"Textures", L"Lighting"};
  for (size_t at = 0; at < std::size(groups); ++at) {
    const int side = at < 2 ? 0 : 1;
    std::vector<size_t> rows;
    for (size_t i = 0; i < controls.size(); ++i)
      if (controls[i].group == groups[at]) rows.push_back(i);
    std::wstring status;
    for (const size_t i : rows) {
      if (controls[i].vulkan_only && !vulkan) status = L"Needs the Vulkan renderer.";
      else if (controls[i].id == "ssao" && scaled_ui && status.empty()) status = L"Off while UI scale is above 100%.";
    }
    const float gx = page.left + kMargin + side * (column + kMargin);
    const float height = 24 + 26 * static_cast<float>(rows.size()) + (status.empty() ? 0 : 22);
    group(rect(gx, tops[side], column, height), groups[at]);
    float ry = tops[side] + 16;
    for (const size_t i : rows) {
      const AdvancedControl& control = controls[i];
      std::vector<std::wstring> labels;
      for (const AdvancedOption& option : control.options) labels.push_back(option.label);
      const std::wstring automatic = advanced_default(g.pending, control.id);
      if (!automatic.empty()) labels[0] = L"Auto (" + automatic + L")";
      const auto found = g.pending.advanced.find(control.id);
      size_t selected = 0;
      for (size_t j = 1; j < control.options.size(); ++j)
        if (found != g.pending.advanced.end() && control.options[j].id == found->second) selected = j;
      bool enabled = !control.vulkan_only || vulkan;
      if (control.id == "filter") enabled = tenths >= 2 && tenths <= 8;
      if (control.id == "ssao" && scaled_ui) enabled = false;
      const std::string id = control.id;
      const std::vector<AdvancedOption> options = control.options;
      combo_row(control.label, gx + 9, ry, label_width, field_width, static_cast<Control>(kAdvancedFirst + static_cast<int>(i)),
                labels, selected, enabled, [id, options](size_t pick) {
                  if (pick == 0) g.pending.advanced.erase(id);
                  else g.pending.advanced[id] = options[pick].id;
                  mark_dirty();
                });
      ry += 26;
    }
    if (!status.empty()) text(status, g.fonts.body, rect(gx + 9, ry + 3, column - 18, 15), theme.secondary);
    tops[side] += height + kMargin;
  }
  const float by = h - kMargin - kButtonHeight, right = w - kMargin;
  link(kAdvancedReset, kMargin + 2, by + 4, L"Set all to Auto", [] {
    if (g.pending.advanced.empty()) return;
    g.pending.advanced.clear();
    mark_dirty();
  });
  push_button(kAdvancedCancel, rect(right - kButtonWidth, by, kButtonWidth, kButtonHeight), L"Cancel", true,
              [] { close_advanced(false); });
  push_button(kAdvancedOk, rect(right - kButtonWidth * 2 - kGap, by, kButtonWidth, kButtonHeight), L"OK", true,
              [] { close_advanced(true); }, true);
}

void open_advanced() {
  if (g.advanced.hwnd) {
    SetForegroundWindow(g.advanced.hwnd);
    return;
  }
  g.advanced_before = g.pending;
  g.advanced_dirty_before = g.dirty;
  g.advanced.draw = draw_advanced;
  HWND hwnd = create_window(g.advanced, kDialogClass, L"Advanced graphics", WS_POPUP | WS_CAPTION | WS_SYSMENU,
                            WS_EX_DLGMODALFRAME, kAdvancedWidth, kAdvancedHeight, g.dialog.hwnd);
  if (!hwnd) return;
  EnableWindow(g.dialog.hwnd, FALSE);
  ShowWindow(hwnd, SW_SHOW);
}

void close_settings() {
  close_advanced(false);
  if (!g.dialog.hwnd) return;
  EnableWindow(g.main.hwnd, TRUE);
  SetForegroundWindow(g.main.hwnd);
  DestroyWindow(g.dialog.hwnd);
}

void leave_settings() {
  const int answer =
      g.dirty ? MessageBoxW(g.dialog.hwnd, L"Save the changes you made?", L"Blox7", MB_YESNOCANCEL | MB_ICONQUESTION) : IDNO;
  if (answer == IDYES) apply_settings();
  if (answer == IDNO || (answer == IDYES && !g.dirty)) close_settings();
}

void restart_if_idle() {
  if (g.dialog.hwnd || g.child.hProcess || g.stage != Stage::Ready) return;
  std::wstring command = L"\"" + g.paths.exe + L"\"";
  STARTUPINFOW startup{};
  startup.cb = sizeof startup;
  PROCESS_INFORMATION process{};
  if (g.single) {
    ReleaseMutex(g.single);
    CloseHandle(g.single);
  }
  if (!CreateProcessW(g.paths.exe.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) {
    g.single = CreateMutexW(nullptr, TRUE, L"Local\\Blox7.Launcher");
    return;
  }
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  DestroyWindow(g.main.hwnd);
}

std::wstring sentence(std::wstring text) {
  if (text.empty()) return text;
  text[0] = static_cast<wchar_t>(towupper(text[0]));
  return text + L".";
}

void show_unpacking() {
  g.stage = Stage::Unpacking;
  g.repairing = GetFileAttributesW(g.paths.runtime.c_str()) != INVALID_FILE_ATTRIBUTES;
}

void start_unpack() {
  show_unpacking();
  g.unpacked = 0;
  fit_main_window();
  repaint(g.main);
  std::thread([] {
    std::wstring error = install_runtime(g.paths, [](double done) {
      g.unpacked = done;
      PostMessageW(g.main.hwnd, kUnpackProgress, 0, 0);
    });
    const bool installed = error.empty();
    if (installed) prepare_data(g.paths);
    auto* result = new std::wstring(std::move(error));
    if (!PostMessageW(g.main.hwnd, kUnpackDone, 0, reinterpret_cast<LPARAM>(result))) delete result;
    if (installed) remove_old_runtimes(g.paths);
  }).detach();
}

constexpr wchar_t kGameClass[] = L"SDL_app";
constexpr wchar_t kMessageBoxClass[] = L"#32770";

bool child_shows(const wchar_t* window_class) {
  for (HWND hwnd = nullptr; (hwnd = FindWindowExW(nullptr, hwnd, window_class, nullptr)) != nullptr;) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == g.child.dwProcessId && IsWindowVisible(hwnd) && !GetWindow(hwnd, GW_OWNER)) return true;
  }
  return false;
}

bool child_has_window() {
  return child_shows(kGameClass) || (g.main.hwnd && !g.followed && child_shows(kMessageBoxClass));
}

void raise_window(HWND hwnd) {
  SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
  SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void bring_up(HWND hwnd) {
  if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
  raise_window(hwnd);
  SetForegroundWindow(hwnd);
}

bool end_visit() {
  const bool leave = g.visiting && g.stage != Stage::Failed && !g.dialog.hwnd;
  g.visiting = false;
  if (leave) DestroyWindow(g.main.hwnd);
  return leave;
}

void forget_failure() {
  g.runs++;
  g.wrong_date.clear();
  g.unpack_error.clear();
  g.removed.clear();
  g.gpu_too_old = false;
  g.gpu_trouble.clear();
  g.driver_link.clear();
  g.crashed = false;
  g.crash_module.clear();
  g.fatal.clear();
  g.low_memory = false;
  g.memory_peak = windows_memory().peak;
}

void show_launching() {
  g.window_seen = false;
  g.update = {};
  g.detail.clear();
  g.error_lines.clear();
  g.details = false;
  g.stage = Stage::Launching;
  SetTimer(g.main.hwnd, kWatchTimer, 250, nullptr);
  fit_main_window();
  repaint(g.main);
}

void launch() {
  if (!can_play()) return;
  forget_failure();
  if (g.stage != Stage::Failed) g.link.clear();
  if (!runtime_ready(g.paths)) {
    start_unpack();
    return;
  }
  std::wstring command = L"\"" + g.paths.exe + L"\" --play" + (g.link.empty() ? L"" : L" \"" + g.link + L"\"");
  STARTUPINFOW startup{};
  startup.cb = sizeof startup;
  if (!CreateProcessW(g.paths.exe.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &g.child)) {
    g.stage = Stage::Failed;
    g.exit_code = GetLastError();
    g.error_lines = {L"Blox7 could not start its own play process."};
    fit_main_window();
    return;
  }
  GetSystemTimeAsFileTime(&g.launched);
  g.followed = false;
  show_launching();
}

void watch_shader() {
  static int tick = 0;
  static FILETIME failed{};
  if (g.stage != Stage::Running || ++tick % 4 || g.settings.shader.empty() || !runs_effects(g.settings)) return;
  WIN32_FILE_ATTRIBUTE_DATA source{};
  if (!GetFileAttributesExW(g.settings.shader.c_str(), GetFileExInfoStandard, &source) ||
      CompareFileTime(&source.ftLastWriteTime, &failed) == 0)
    return;
  bool rebuilt = false;
  const std::wstring error = refresh_shader(g.paths, g.settings.shader, shows_direct3d9(g.settings), &rebuilt);
  if (!error.empty()) {
    failed = source.ftLastWriteTime;
    g.detail = L"Shader: " + error;
  } else if (rebuilt) {
    g.detail = L"Rebuilt the custom shader, Roblox switches to it in a moment.";
  } else {
    return;
  }
  fit_main_window();
  repaint(g.main);
}

void name_graphics_cards() {
  const std::vector<GraphicsCard> cards = graphics_cards();
  g.gpu_trouble = graphics_trouble(cards);
  g.driver_link = driver_search(cards);
  g.error_lines.push_back(graphics_line(cards));
  append_line(newest_session_log(g.paths), g.error_lines.back());
  refresh_log_sizes(g.paths);
}

std::wstring no_memory_line() {
  constexpr uint64_t kAlmostFull = uint64_t{10} << 30;
  wchar_t windows[MAX_PATH] = {}, line[80];
  ULARGE_INTEGER left{};
  if (!GetSystemWindowsDirectoryW(windows, MAX_PATH) || windows[1] != L':' ||
      !GetDiskFreeSpaceExW(windows, &left, nullptr, nullptr) || left.QuadPart >= kAlmostFull)
    return kNoMemoryLine;
  std::swprintf(line, 80, kNoMemoryFullDiskLine, windows[0]);
  return line;
}

bool note_memory_limit() {
  FILETIME written{};
  const std::wstring line = memory_limit_line(windows_memory(), g.memory_peak);
  const std::wstring log = newest_session_log(g.paths, &written);
  if (line.empty() || CompareFileTime(&written, &g.launched) < 0 || !append_line(log, line)) return false;
  refresh_log_sizes(g.paths);
  return true;
}

void read_error_lines(bool startup) {
  FILETIME written{};
  const std::vector<std::wstring> log = session_log_lines(g.paths, &written);
  const bool fresh = CompareFileTime(&written, &g.launched) >= 0;
  g.error_lines.assign(log.end() - static_cast<long>(std::min<size_t>(10, log.size())), log.end());
  g.wrong_date = startup ? wrong_clock_date(fresh ? g.error_lines : std::vector<std::wstring>()) : L"";
  const auto recent = log.end() - static_cast<long>(std::min<size_t>(100, log.size()));
  const auto logged = [&](const wchar_t* words) {
    return fresh && std::any_of(recent, log.end(), [words](const std::wstring& line) {
      return line.find(words) != std::wstring::npos;
    });
  };
  g.test_start_died = startup && logged(L"[process] Windows ended process");
  g.low_memory =
      g.exit_code == kNoMemoryStatus || g.exit_code == kCommitLimitStatus || logged(L"Windows ran out of memory");
  g.gpu_too_old = startup && fresh && !g.low_memory && std::any_of(log.begin(), log.end(), [](const std::wstring& line) {
    return line.find(L"no OpenGL ES 3.0 from the graphics driver or from ANGLE") != std::wstring::npos;
  });
  if (g.gpu_too_old) name_graphics_cards();
  g.fatal.clear();
  if (g.exit_code == kBadArgumentsExit || g.exit_code == kAlreadyRunningExit) {
    g.fatal = g.exit_code == kBadArgumentsExit ? kBadLinkLine : kAlreadyOpenLine;
    g.error_lines.clear();
    if (!g.link.empty()) g.error_lines.push_back(g.link);
    if (g.exit_code == kBadArgumentsExit) g.link.clear();
    return;
  }
  if (g.low_memory) {
    g.fatal = no_memory_line();
    return;
  }
  if (logged(L"RBXCRASH: OutOfMemoryGraphics")) {
    g.fatal = logged(L"textures are stored as BC from the next start") ? kSmallerTexturesLine : kNoGraphicsMemoryLine;
    return;
  }
  if (!fresh || g.exit_code != kFatalExit) return;
  const auto said = std::find_if(log.rbegin(), log.rend(), [](const std::wstring& line) { return line.rfind(L"blox7: ", 0) == 0; });
  if (said == log.rend()) return;
  const std::wstring message = said->substr(7);
  g.fatal = message.substr(0, std::min(message.find(L". "), message.size() - 1) + 1);
}

void find_crash_record(DWORD pid, FILETIME created) {
  FILETIME written{};
  std::wstring log = newest_session_log(g.paths, &written);
  if (CompareFileTime(&written, &g.launched) < 0) log.clear();
  std::thread([pid, created, log, paths = g.paths, run = g.runs, hwnd = g.main.hwnd] {
    CrashRecord record;
    for (int tries = 0; tries < 20 && record.line.empty(); tries++) {
      if (tries) Sleep(250);
      record = windows_crash_record(pid, created);
    }
    if (record.line.empty()) return;
    if (!log.empty()) {
      append_line(log, record.line);
      refresh_log_sizes(paths);
    }
    auto* found = new CrashRecord(record);
    if (!PostMessageW(hwnd, kCrashRecord, run, reinterpret_cast<LPARAM>(found))) delete found;
  }).detach();
}

void watch_child() {
  if (!g.child.hProcess) {
    KillTimer(g.main.hwnd, kWatchTimer);
    return;
  }
  watch_shader();
  if (!g.window_seen && child_has_window()) {
    g.window_seen = true;
    g.detail = g.fallback_run ? g.fallback_reason + L" It runs on " + g.fallback_name + L"." : std::wstring();
    g.stage = Stage::Running;
    if (end_visit()) return;
    if (!g.followed && !IsIconic(g.main.hwnd)) {
      ShowWindow(g.main.hwnd, SW_MINIMIZE);
      g.minimized_by_us = true;
    }
    fit_main_window();
    repaint(g.main);
  }
  if (WaitForSingleObject(g.child.hProcess, 0) == WAIT_OBJECT_0) {
    DWORD code = 0;
    GetExitCodeProcess(g.child.hProcess, &code);
    FILETIME created{}, exited{}, kernel{}, user{};
    GetProcessTimes(g.child.hProcess, &created, &exited, &kernel, &user);
    const DWORD pid = g.child.dwProcessId;
    CloseHandle(g.child.hProcess);
    CloseHandle(g.child.hThread);
    g.child = {};
    KillTimer(g.main.hwnd, kWatchTimer);
    g.exit_code = code;
    g.ended = created;
    const bool fallback_run = std::exchange(g.fallback_run, false);
    const bool d3d9_exit =
        !fallback_run && (code == kDirect3D9Exit || (code != 0 && !g.window_seen && direct3d9_crashed(g.paths, pid)));
    std::wstring d3d9_message;
    const Direct3D9Next d3d9_next =
        d3d9_exit ? direct3d9_after_exit(g.paths, pid, g.window_seen, g.launched, &d3d9_message) : Direct3D9Next::kMessage;
    if (!d3d9_exit && code != 0) show_direct3d9_record(g.paths, pid, g.launched, &d3d9_message);
    if (d3d9_exit && d3d9_next == Direct3D9Next::kMessage) {
      g.stage = Stage::Failed;
      g.crashed = g.window_seen;
      read_error_lines(false);
      g.fatal = d3d9_message;
    } else if (code == kMadeRoomExit || (code == 0 && g.followed && !g.window_seen)) {
      g.stage = Stage::Ready;
      g.detail.clear();
      g.minimized_by_us = false;
    } else if (!g.window_seen && code != 0) {
      g.stage = Stage::Failed;
      read_error_lines(true);
      if (g.test_start_died && !g.low_memory && note_memory_limit()) read_error_lines(true);
      g.removed = sentence(runtime_damage(g.paths));
      if (g.test_start_died) find_crash_record(0, g.launched);
    } else if (crash_exit(code)) {
      g.stage = Stage::Failed;
      g.crashed = true;
      read_error_lines(false);
      if (exception_exit(code) && !g.low_memory && note_memory_limit()) read_error_lines(false);
      if (g.fatal.empty()) g.fatal = d3d9_message;
      if (exception_exit(code)) find_crash_record(pid, created);
    } else {
      g.stage = Stage::Ready;
      g.detail = !g.window_seen       ? L"Roblox closed before it opened a window."
                 : nvidia_ended(code) ? nvidia_ended_line()
                 : fallback_run       ? g.fallback_reason + L" It ran on " + g.fallback_name + L"."
                                      : L"Roblox closed. See you next time.";
    }
    if (end_visit()) return;
    if (g.minimized_by_us) {
      ShowWindow(g.main.hwnd, SW_RESTORE);
      SetForegroundWindow(g.main.hwnd);
      g.minimized_by_us = false;
    }
    refresh_info();
    g.settings = load_settings(g.paths);
    fit_main_window();
    if (d3d9_exit && d3d9_next != Direct3D9Next::kMessage) {
      const bool warp = d3d9_next == Direct3D9Next::kWarp;
      wchar_t backend[32] = L"", angle[32] = L"";
      const DWORD kept_backend = GetEnvironmentVariableW(L"BLOX7_GRAPHICS_BACKEND", backend, 32);
      const DWORD kept_angle = GetEnvironmentVariableW(L"BLOX7_ANGLE", angle, 32);
      SetEnvironmentVariableW(L"BLOX7_GRAPHICS_BACKEND", L"opengl");
      if (warp) SetEnvironmentVariableW(L"BLOX7_ANGLE", L"warp");
      g.stage = Stage::Failed;
      launch();
      SetEnvironmentVariableW(L"BLOX7_GRAPHICS_BACKEND", kept_backend && kept_backend < 32 ? backend : nullptr);
      SetEnvironmentVariableW(L"BLOX7_ANGLE", kept_angle && kept_angle < 32 ? angle : nullptr);
      g.fallback_run = g.stage == Stage::Launching;
      if (g.fallback_run) {
        g.fallback_reason = d3d9_message;
        g.fallback_name = warp ? L"WARP" : L"OpenGL ES";
        g.detail = g.fallback_reason + L" Starting it on " + g.fallback_name + L"...";
        if (g.backend.rfind(L"Direct3D 9", 0) == 0) g.backend = warp ? kWarpLabel : L"OpenGL ES";
      }
      fit_main_window();
      repaint(g.main);
    } else if (g.followed && !ended_well(code)) {
      bring_up(g.main.hwnd);
    }
  } else if (g.stage == Stage::Launching) {
    const UpdateState update = update_state(g.paths);
    if (CompareFileTime(&update.written, &g.launched) > 0) {
      g.update = update;
      const bool idle = !update.message.empty() || update.phase == L"checking";
      if (g.fallback_run && idle) return;
      if (!update.message.empty()) g.detail = update.message;
      else if (update.phase == L"checking") g.detail = L"Checking for a newer Roblox...";
      else if (update.phase == L"downloading") g.detail = download_line(update);
      else if (update.phase == L"unpacking") g.detail = L"Unpacking Roblox...";
      else if (update.phase == L"shaders") g.detail = shaders_line(update);
      else if (update.phase == L"verifying") g.detail = L"Testing the new Roblox before switching to it...";
      fit_main_window();
    }
  } else {
    return;
  }
  repaint(g.main);
}

bool follow(DWORD pid, const std::wstring& link) {
  HANDLE game = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  FILETIME created, exited, kernel, user;
  if (!GetProcessTimes(game, &created, &exited, &kernel, &user)) return false;
  const bool known = CompareFileTime(&created, &g.launched) == 0 || CompareFileTime(&created, &g.ended) == 0;
  if (known || !can_play()) {
    CloseHandle(game);
    return known;
  }
  forget_failure();
  g.child.hProcess = game;
  g.child.dwProcessId = pid;
  g.launched = created;
  g.followed = true;
  g.link = link;
  show_launching();
  watch_child();
  if (g.visiting) raise_window(g.main.hwnd);
  return true;
}

bool tell_launcher(const wchar_t* link) {
  COPYDATASTRUCT game{};
  game.dwData = g.child.dwProcessId;
  game.cbData = static_cast<DWORD>(wcslen(link) * sizeof(wchar_t));
  game.lpData = const_cast<wchar_t*>(link);
  DWORD_PTR follows = 0;
  if (HWND launcher = FindWindowW(kMainClass, nullptr))
    SendMessageTimeoutW(launcher, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&game), SMTO_ABORTIFHUNG, 1000, &follows);
  return follows != 0;
}

std::wstring image_path(HANDLE process) {
  std::wstring path(32768, L'\0');
  DWORD length = 32768;
  path.resize(QueryFullProcessImageNameW(process, 0, path.data(), &length) ? length : 0);
  return path;
}

HWND game_window() {
  const std::wstring own = image_path(GetCurrentProcess());
  HWND game = nullptr;
  while ((game = FindWindowExW(nullptr, game, kGameClass, nullptr)) != nullptr) {
    DWORD pid = 0;
    GetWindowThreadProcessId(game, &pid);
    HANDLE process = IsWindowVisible(game) ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr;
    const bool ours = process && _wcsicmp(image_path(process).c_str(), own.c_str()) == 0;
    if (process) CloseHandle(process);
    if (ours) return game;
  }
  return nullptr;
}

DWORD running_game() {
  DWORD pid = 0;
  if (HWND game = game_window()) GetWindowThreadProcessId(game, &pid);
  return pid;
}

void watch_webview2() {
  const wv2_status before = g.webview2;
  const bool job = g.webview2_job;
  wv2_status status;
  if (wv2_status_read(&status)) {
    if (status.state == WV2_STATE_IDLE) status.state = WV2_STATE_PREPARING;
    if (status.state == WV2_STATE_FAILED && status.error == WV2_OK) status.error = WV2_ERROR_INTERNAL;
    g.webview2 = status;
    g.webview2_job = true;
    g.webview2_wait = 0;
  } else if (g.webview2_job || (g.webview2_wait && (GetTickCount64() >= g.webview2_wait ||
                                                    webview2_failure_time() != g.webview2_failure ||
                                                    !webview2_setup_wanted(g.paths)))) {
    end_webview2();
  } else if (g.webview2.state == WV2_STATE_DONE && GetTickCount64() >= g.webview2_ready) {
    g.webview2 = {};
    KillTimer(g.main.hwnd, kWebView2Timer);
  }
  const wv2_status& now = g.webview2;
  if (job == g.webview2_job && before.state == now.state && before.error == now.error && before.done == now.done &&
      before.total == now.total)
    return;
  fit_main_window();
  repaint(g.main);
}

Canvas* canvas_of(HWND hwnd) { return reinterpret_cast<Canvas*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA)); }

void track_mouse(LPARAM lp) {
  c->mouse_x = static_cast<float>(static_cast<short>(LOWORD(lp))) * 96.0f / c->dpi;
  c->mouse_y = static_cast<float>(static_cast<short>(HIWORD(lp))) * 96.0f / c->dpi;
}

void mouse_moved(LPARAM lp) {
  track_mouse(lp);
  const Hit* over = hit_at(c->mouse_x, c->mouse_y);
  const int hot = over ? over->id : 0;
  if (hot != c->hot) {
    c->hot = hot;
    InvalidateRect(c->hwnd, nullptr, FALSE);
  }
  if (!c->tracking) {
    TRACKMOUSEEVENT track{sizeof track, TME_LEAVE, c->hwnd, 0};
    c->tracking = TrackMouseEvent(&track);
  }
}

std::wstring* focused_text() {
  if (c == &g.dialog && g.tab == Tab::Mods && g.focus == kTitleField) return &g.pending.window_title;
  if (c == &g.dialog && g.tab == Tab::Performance && g.focus == kRateField) return &g.rate_text;
  if (c != &g.dialog || g.tab != Tab::Flags) return nullptr;
  if (g.focus == kNameField) return &g.name_text;
  if (g.focus == kValueField) return &g.value_text;
  if (g.focus == kFindField) return &g.find_text;
  return nullptr;
}

void restart_caret() {
  g.caret_on = true;
  if (g.dialog.hwnd) SetTimer(g.dialog.hwnd, kCaretTimer, GetCaretBlinkTime(), nullptr);
}

bool takes(const std::wstring& field, wchar_t ch) {
  if (&field == &g.rate_text) return ch >= L'0' && ch <= L'9' && field.size() < 4;
  return ch >= 0x20 && ch < 0x7F && field.size() < 200;
}

void field_changed(const std::wstring* field) {
  if (field == &g.pending.window_title) mark_dirty();
  if (field == &g.rate_text) take_rate();
}

bool edit_key(WPARAM key) {
  std::wstring* field = focused_text();
  if (!field) return false;
  const size_t before = field->size();
  g.caret = std::min(g.caret, field->size());
  const bool control = GetKeyState(VK_CONTROL) < 0;
  switch (key) {
    case VK_LEFT: if (g.caret > 0) --g.caret; break;
    case VK_RIGHT: if (g.caret < field->size()) ++g.caret; break;
    case VK_HOME: g.caret = 0; break;
    case VK_END: g.caret = field->size(); break;
    case VK_DELETE: if (g.caret < field->size()) field->erase(g.caret, 1); break;
    case 'V':
      if (!control || !OpenClipboard(c->hwnd)) return control;
      if (HANDLE data = GetClipboardData(CF_UNICODETEXT)) {
        if (const wchar_t* pasted = static_cast<const wchar_t*>(GlobalLock(data))) {
          for (const wchar_t* p = pasted; *p; ++p)
            if (takes(*field, *p)) field->insert(g.caret++, 1, *p);
          GlobalUnlock(data);
        }
      }
      CloseClipboard();
      break;
    default: return false;
  }
  if (field->size() != before) field_changed(field);
  restart_caret();
  return true;
}

bool edit_char(wchar_t ch) {
  std::wstring* field = focused_text();
  if (!field) return false;
  const size_t before = field->size();
  g.caret = std::min(g.caret, field->size());
  if (ch == L'\b') {
    if (g.caret > 0) field->erase(--g.caret, 1);
  } else if ((ch == L'\t' || ch == L'\r') && (g.focus == kTitleField || g.focus == kRateField)) {
    g.focus = 0;
  } else if (ch == L'\t') {
    g.focus = g.focus == kFindField ? kNameField : g.focus == kNameField ? kValueField : kFindField;
    g.caret = focused_text()->size();
  } else if (ch == L'\r') {
    if (g.focus != kFindField && !g.name_text.empty()) add_flag();
  } else if (ch == 27) {
    g.focus = 0;
  } else if (takes(*field, ch)) {
    field->insert(g.caret++, 1, ch);
  } else {
    return ch < 0x20 || field == &g.rate_text;
  }
  if (field->size() != before) field_changed(field);
  restart_caret();
  return true;
}

UINT window_dpi(HWND hwnd) {
  using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
  static auto get = reinterpret_cast<GetDpiForWindowFn>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
  if (get && hwnd) return get(hwnd);
  HDC screen = GetDC(nullptr);
  const UINT dpi = static_cast<UINT>(GetDeviceCaps(screen, LOGPIXELSX));
  ReleaseDC(nullptr, screen);
  return dpi ? dpi : 96;
}

LRESULT handle(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
  switch (message) {
    case WM_PAINT: {
      PAINTSTRUCT ps;
      BeginPaint(hwnd, &ps);
      paint();
      EndPaint(hwnd, &ps);
      return 0;
    }
    case WM_ERASEBKGND:
      return 1;
    case WM_SIZE:
      if (wp == SIZE_MINIMIZED) return 0;
      c->width = static_cast<float>(LOWORD(lp)) * 96.0f / c->dpi;
      c->height = static_cast<float>(HIWORD(lp)) * 96.0f / c->dpi;
      if (c->window_rt) c->window_rt->Resize(D2D1::SizeU(LOWORD(lp), HIWORD(lp)));
      InvalidateRect(hwnd, nullptr, FALSE);
      return 0;
    case WM_DPICHANGED: {
      c->dpi = static_cast<float>(HIWORD(wp));
      const RECT* suggested = reinterpret_cast<const RECT*>(lp);
      SetWindowPos(hwnd, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                   suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
      if (c->rt) c->rt->SetDpi(c->dpi, c->dpi);
      return 0;
    }
    case WM_DISPLAYCHANGE:
    case WM_SETTINGCHANGE:
      if (message == WM_SETTINGCHANGE && lp && wcscmp(reinterpret_cast<const wchar_t*>(lp), L"ImmersiveColorSet") == 0)
        follow_theme();
      if (c == &g.dialog) g.client = startup_client_size(g.paths, g.pending);
      break;
    case WM_ACTIVATE:
      c->active = LOWORD(wp) != WA_INACTIVE;
      if (c == &g.dialog && c->active) g.client = startup_client_size(g.paths, g.pending);
      InvalidateRect(hwnd, nullptr, FALSE);
      break;
    case WM_MOUSEMOVE:
      mouse_moved(lp);
      if (c->drag && c->pressed) {
        const std::function<void(float)> drag = c->drag;
        drag(c->mouse_x);
        InvalidateRect(hwnd, nullptr, FALSE);
      }
      return 0;
    case WM_MOUSELEAVE:
      c->tracking = false;
      c->hot = 0;
      InvalidateRect(hwnd, nullptr, FALSE);
      return 0;
    case WM_MOUSEWHEEL:
      if (c == &g.dialog && g.tab == Tab::Flags && inside(g.flag_list_area, c->mouse_x, c->mouse_y)) {
        g.flag_scroll -= GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA * 3;
        InvalidateRect(hwnd, nullptr, FALSE);
      }
      return 0;
    case WM_LBUTTONDOWN: {
      track_mouse(lp);
      const Hit* hit = hit_at(c->mouse_x, c->mouse_y);
      c->pressed = hit ? hit->id : 0;
      c->drag = hit ? hit->drag : nullptr;
      if (c->drag) c->drag(c->mouse_x);
      if (c == &g.dialog && (!hit || (hit->id != kNameField && hit->id != kValueField && hit->id != kFindField &&
                                      hit->id != kAddFlag && hit->id != kTitleField && hit->id != kRateField)))
        g.focus = 0;
      if (c->pressed) SetCapture(hwnd);
      InvalidateRect(hwnd, nullptr, FALSE);
      return 0;
    }
    case WM_LBUTTONUP:
      track_mouse(lp);
      if (c->pressed) {
        ReleaseCapture();
        const int pressed = c->pressed;
        c->pressed = 0;
        c->drag = nullptr;
        const Hit* hit = hit_at(c->mouse_x, c->mouse_y);
        if (hit && hit->id == pressed && hit->action) {
          const std::function<void()> action = hit->action;
          action();
          if (g.focus) restart_caret();
        }
        if (IsWindow(hwnd)) InvalidateRect(hwnd, nullptr, FALSE);
      }
      return 0;
    case WM_SETCURSOR:
      if (LOWORD(lp) == HTCLIENT) {
        const Hit* hit = hit_at(c->mouse_x, c->mouse_y);
        const Cursor cursor = hit ? hit->cursor : Cursor::Arrow;
        SetCursor(LoadCursorW(nullptr, cursor == Cursor::Hand ? IDC_HAND : cursor == Cursor::Beam ? IDC_IBEAM : IDC_ARROW));
        return TRUE;
      }
      break;
    case WM_CHAR:
      if (edit_char(static_cast<wchar_t>(wp))) {
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      break;
    case WM_KEYDOWN:
      if (edit_key(wp)) {
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      if (focused_text() && (wp == VK_RETURN || wp == VK_ESCAPE || wp == VK_TAB)) return 0;
      if (wp == VK_ESCAPE) {
        if (c->open_combo >= 0) c->open_combo = -1;
        else if (c == &g.advanced) leave_advanced();
        else if (c == &g.dialog) leave_settings();
      } else if (wp == VK_RETURN) {
        if (c == &g.main) launch();
        else if (c == &g.advanced && c->open_combo < 0) close_advanced(true);
        else if (c == &g.dialog && c->open_combo < 0) {
          apply_settings();
          if (!g.dirty) close_settings();
        }
      }
      if (IsWindow(hwnd)) InvalidateRect(hwnd, nullptr, FALSE);
      return 0;
    case WM_SYSCOMMAND:
      if ((wp & 0xFFF0) == kAboutCommand) {
        open_settings(Tab::About);
        return 0;
      }
      break;
    case WM_TIMER:
      if (wp == kAnimTimer) step_animation();
      else if (wp == kWatchTimer) watch_child();
      else if (wp == kWebView2Timer) watch_webview2();
      else if (wp == kVisitTimer) {
        KillTimer(hwnd, kVisitTimer);
        if (!IsWindowVisible(hwnd)) DestroyWindow(hwnd);
      }
      else if (wp == kCaretTimer) {
        g.caret_on = !g.caret_on;
        if (!g.focus) KillTimer(hwnd, kCaretTimer);
        InvalidateRect(hwnd, nullptr, FALSE);
      }
      return 0;
    case kUnpackProgress:
      InvalidateRect(hwnd, nullptr, FALSE);
      return 0;
    case kSelfUpdated:
      restart_if_idle();
      return 0;
    case kCacheCounted:
    case kCacheCleared:
      if (g.clearing && message == kCacheCounted) return 0;
      g.cache_bytes = static_cast<uint64_t>(wp);
      g.cache_known = true;
      g.clearing = false;
      repaint(g.main);
      repaint(g.dialog);
      if (message == kCacheCleared && !lp)
        MessageBoxW(g.dialog.hwnd ? g.dialog.hwnd : hwnd, L"Close Roblox first, it's using the game cache.", L"Blox7",
                    MB_ICONINFORMATION);
      return 0;
    case kDirect3D9Checked: {
      const std::unique_ptr<Direct3D9Support> support(reinterpret_cast<Direct3D9Support*>(lp));
      g.direct3d9 = *support;
      repaint(g.dialog);
      return 0;
    }
    case kCrashRecord: {
      std::unique_ptr<CrashRecord> record(reinterpret_cast<CrashRecord*>(lp));
      if (static_cast<unsigned>(wp) == g.runs && g.stage == Stage::Failed && (g.crashed || g.test_start_died)) {
        g.crashed = true;
        g.exit_code = record->code;
        g.crash_module = record->module;
        read_error_lines(false);
        fit_main_window();
        repaint(g.main);
      }
      return 0;
    }
    case kUnpackDone: {
      std::wstring* error = reinterpret_cast<std::wstring*>(lp);
      if (error->empty()) {
        g.stage = Stage::Ready;
        g.detail.clear();
        refresh_info();
      } else {
        g.stage = Stage::Failed;
        g.unpack_error = sentence(*error);
        g.details = false;
      }
      delete error;
      fit_main_window();
      InvalidateRect(hwnd, nullptr, FALSE);
      return 0;
    }
    case WM_COPYDATA: {
      const auto* game = reinterpret_cast<const COPYDATASTRUCT*>(lp);
      return follow(static_cast<DWORD>(game->dwData),
                    {static_cast<const wchar_t*>(game->lpData), game->cbData / sizeof(wchar_t)});
    }
    case WM_CLOSE:
      if (c == &g.advanced) {
        leave_advanced();
        return 0;
      }
      if (c == &g.dialog) {
        leave_settings();
        return 0;
      }
      break;
    case WM_DESTROY:
      drop_device(*c);
      KillTimer(hwnd, kAnimTimer);
      KillTimer(hwnd, kCaretTimer);
      c->timer_on = false;
      c->hwnd = nullptr;
      c->hits.clear();
      c->springs.clear();
      c->open_combo = -1;
      c->tracking = false;
      c->hot = 0;
      c->pressed = 0;
      c->drag = nullptr;
      if (c == &g.main) PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(hwnd, message, wp, lp);
}

LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
  if (message == WM_NCCREATE) {
    Canvas* canvas = static_cast<Canvas*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(canvas));
    canvas->hwnd = hwnd;
  }
  Canvas* canvas = canvas_of(hwnd);
  if (!canvas) return DefWindowProcW(hwnd, message, wp, lp);
  Canvas* previous = c;
  c = canvas;
  const LRESULT result = handle(hwnd, message, wp, lp);
  c = previous;
  return result;
}

HWND create_window(Canvas& canvas, const wchar_t* klass, const wchar_t* title, DWORD style, DWORD ex_style, float width,
                   float height, HWND owner) {
  canvas.dpi = static_cast<float>(window_dpi(owner));
  RECT frame = {0, 0, static_cast<LONG>(std::lround(width * canvas.dpi / 96)), static_cast<LONG>(std::lround(height * canvas.dpi / 96))};
  AdjustWindowRectEx(&frame, style, FALSE, ex_style);
  const int fw = frame.right - frame.left, fh = frame.bottom - frame.top;
  RECT area;
  if (owner) GetWindowRect(owner, &area);
  else SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
  int x = area.left + (area.right - area.left - fw) / 2, y = area.top + (area.bottom - area.top - fh) / 2;
  if (owner) {
    RECT work;
    MONITORINFO info{};
    info.cbSize = sizeof info;
    if (GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &info)) work = info.rcWork;
    else SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    x = std::clamp(x, static_cast<int>(work.left), std::max(static_cast<int>(work.left), static_cast<int>(work.right) - fw));
    y = std::clamp(y, static_cast<int>(work.top), std::max(static_cast<int>(work.top), static_cast<int>(work.bottom) - fh));
  }
  HWND hwnd = CreateWindowExW(ex_style, klass, title, style, x, y, fw, fh, owner, nullptr, GetModuleHandleW(nullptr), &canvas);
  if (!hwnd) return nullptr;
  if (theme.dark) dark_frame(hwnd);
  const float actual = static_cast<float>(window_dpi(hwnd));
  if (actual != canvas.dpi) {
    canvas.dpi = actual;
    RECT fix = {0, 0, static_cast<LONG>(std::lround(width * actual / 96)), static_cast<LONG>(std::lround(height * actual / 96))};
    AdjustWindowRectEx(&fix, style, FALSE, ex_style);
    SetWindowPos(hwnd, nullptr, 0, 0, fix.right - fix.left, fix.bottom - fix.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
  }
  RECT client;
  if (GetClientRect(hwnd, &client)) {
    canvas.width = static_cast<float>(client.right) * 96.0f / canvas.dpi;
    canvas.height = static_cast<float>(client.bottom) * 96.0f / canvas.dpi;
  }
  return hwnd;
}

void open_settings(Tab tab) {
  if (g.dialog.hwnd) {
    g.tab = tab;
    SetForegroundWindow(g.dialog.hwnd);
    repaint(g.dialog);
    return;
  }
  g.tab = tab;
  g.settings = load_settings(g.paths);
  g.pending = g.settings;
  g.fullscreen_before = g.pending.fullscreen;
  g.client = startup_client_size(g.paths, g.pending);
  own_flags(g.paths, launch_settings(g.settings, g.vulkan_driver));
  g.flags = load_fast_flags(g.paths);
  g.rates = refresh_rates();
  g.dirty = false;
  g.focus = 0;
  g.flag_selected = -1;
  g.flag_scroll = 0;
  g.flag_message.clear();
  g.shader_error.clear();
  for (std::wstring& error : g.mod_error) error.clear();
  g.name_text.clear();
  g.value_text.clear();
  g.custom_rate = false;
  g.dialog.draw = draw_dialog;
  HWND hwnd = create_window(g.dialog, kDialogClass, L"Blox7 Settings", WS_POPUP | WS_CAPTION | WS_SYSMENU, WS_EX_DLGMODALFRAME,
                            kDialogWidth, kDialogHeight, g.main.hwnd);
  if (!hwnd) return;
  EnableWindow(g.main.hwnd, FALSE);
  ShowWindow(hwnd, SW_SHOW);
  count_cache();
  check_direct3d9();
}

bool init_graphics() {
  HMODULE d2d1 = system_library(L"d2d1.dll");
  HMODULE dwrite = system_library(L"dwrite.dll");
  using CreateD2D = HRESULT(WINAPI*)(D2D1_FACTORY_TYPE, REFIID, const D2D1_FACTORY_OPTIONS*, void**);
  using CreateDWrite = HRESULT(WINAPI*)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**);
  auto create_d2d = d2d1 ? reinterpret_cast<CreateD2D>(GetProcAddress(d2d1, "D2D1CreateFactory")) : nullptr;
  auto create_dw = dwrite ? reinterpret_cast<CreateDWrite>(GetProcAddress(dwrite, "DWriteCreateFactory")) : nullptr;
  if (!create_d2d || !create_dw ||
      FAILED(create_d2d(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr, reinterpret_cast<void**>(&g.d2d))) ||
      FAILED(create_dw(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&g.dw)))) {
    return false;
  }
  const D2D1_STROKE_STYLE_PROPERTIES round =
      D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
  g.d2d->CreateStrokeStyle(round, nullptr, 0, &g.round);
  build_logo();
  g.discord = svg_path(kDiscordMark);
  create_fonts();
  return true;
}

void read_machine() {
  g.os = os_info();
  forget_boosters(g.paths);
  g.settings = load_settings(g.paths);
  g.pending = g.settings;
  g.gpus = gpu_choices();
  g.devices = device_choices();
  g.rates = refresh_rates();
  DEVMODEW mode{};
  mode.dmSize = sizeof mode;
  if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &mode)) {
    if (mode.dmDisplayFrequency > 1) g.monitor_hz = static_cast<int>(mode.dmDisplayFrequency);
    g.screen_w = static_cast<int>(mode.dmPelsWidth);
    g.screen_h = static_cast<int>(mode.dmPelsHeight);
  }
}

bool save_png(IWICImagingFactory* wic, IWICBitmap* bitmap, const std::wstring& file) {
  IWICStream* stream = nullptr;
  IWICBitmapEncoder* encoder = nullptr;
  IWICBitmapFrameEncode* frame = nullptr;
  bool ok = SUCCEEDED(wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(file.c_str(), GENERIC_WRITE)) &&
            SUCCEEDED(wic->CreateEncoder(kPngContainer, nullptr, &encoder)) && SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) &&
            SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) && SUCCEEDED(frame->Initialize(nullptr)) &&
            SUCCEEDED(frame->WriteSource(bitmap, nullptr)) && SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
  release(frame);
  release(encoder);
  release(stream);
  return ok;
}

bool render_canvas(IWICImagingFactory* wic, Canvas& canvas, float scale, const std::wstring& file) {
  IWICBitmap* bitmap = nullptr;
  if (FAILED(wic->CreateBitmap(static_cast<UINT>(std::lround(canvas.width * scale)), static_cast<UINT>(std::lround(canvas.height * scale)),
                               kPremultipliedBgra, WICBitmapCacheOnLoad, &bitmap)))
    return false;
  const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
      D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96 * scale, 96 * scale);
  bool ok = false;
  canvas.dpi = 96 * scale;
  if (SUCCEEDED(g.d2d->CreateWicBitmapRenderTarget(bitmap, props, &canvas.rt)) &&
      SUCCEEDED(canvas.rt->CreateSolidColorBrush(rgb(theme.text), &canvas.brush))) {
    Canvas* previous = c;
    c = &canvas;
    frame();
    c = previous;
    ok = save_png(wic, bitmap, file);
  }
  for (auto& entry : canvas.gradients) release(entry.second);
  canvas.gradients.clear();
  drop_masks(canvas);
  release(canvas.brush);
  release(canvas.rt);
  release(bitmap);
  return ok;
}

}  // namespace

int render_ui(const std::wstring& dir) {
  if (!init_graphics()) return 1;
  HMODULE ole = system_library(L"ole32.dll");
  using CoInit = HRESULT(WINAPI*)(LPVOID, DWORD);
  using CoCreate = HRESULT(WINAPI*)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID*);
  auto init = ole ? reinterpret_cast<CoInit>(GetProcAddress(ole, "CoInitializeEx")) : nullptr;
  auto create = ole ? reinterpret_cast<CoCreate>(GetProcAddress(ole, "CoCreateInstance")) : nullptr;
  if (!init || !create) return 1;
  init(nullptr, COINIT_APARTMENTTHREADED);
  IWICImagingFactory* wic = nullptr;
  if (FAILED(create(kWicFactory, nullptr, CLSCTX_INPROC_SERVER, __uuidof(IWICImagingFactory), reinterpret_cast<void**>(&wic)))) return 1;
  g.paths = resolve_paths();
  read_machine();
  g.settings = Settings{};
  g.settings.quality = L"superhq";
  g.settings.frame_rate_limit = L"144";
  g.settings.resolution = 6;
  g.settings.cursor_arrow = L"C:\\Mods\\2013\\ArrowFarCursor.png";
  g.settings.cursor_hand = L"C:\\Mods\\2013\\ArrowCursor.png";
  g.settings.window_icon = L"C:\\Mods\\roblox-2013.ico";
  effects_preset(&g.settings, L"vivid");
  g.pending = g.settings;
  g.version = L"2.746.1266";
  g.backend = L"Vulkan";
  g.error_lines = {L"[engine] joining startup thread with timeout 120000ms",
                   L"[runtime] could not open the Vulkan driver: VK_ERROR_INCOMPATIBLE_DRIVER",
                   L"[FATAL] no graphics backend could start"};
  g.flags = {{L"FIntDebugForceMSAASamples", L"8", true, L"Ultra"},
             {L"FFlagDebugGraphicsPreferD3D11", L"False", false, {}},
             {L"FIntFRMMinGrassDistance", L"0", false, {}}};
  g.cache_bytes = 2480926720;
  g.cache_known = true;
  CreateDirectoryW(dir.c_str(), nullptr);
  g.main.draw = draw_main;
  g.dialog.draw = draw_dialog;
  g.client = startup_client_size(g.paths, g.settings);
  int written = 0;
  struct MainShot {
    const wchar_t* name;
    Stage stage;
    bool details;
    int hot;
  } mains[] = {{L"main-ready", Stage::Ready, false, kPlayButton},
               {L"main-unpacking", Stage::Unpacking, false, 0},
               {L"main-repairing", Stage::Unpacking, false, 0},
               {L"main-launching", Stage::Launching, false, 0},
               {L"main-running", Stage::Running, false, 0},
               {L"main-failed", Stage::Failed, true, kDetailsButton},
               {L"main-crashed", Stage::Failed, true, kDetailsButton},
               {L"main-fatal", Stage::Failed, true, kDetailsButton},
               {L"main-clock", Stage::Failed, false, 0},
               {L"main-old-gpu", Stage::Failed, false, 0},
               {L"main-no-driver", Stage::Failed, false, 0},
               {L"main-no-space", Stage::Failed, false, 0},
               {L"main-antivirus", Stage::Failed, false, 0},
               {L"main-memory", Stage::Failed, false, 0},
               {L"main-graphics-memory", Stage::Failed, false, 0},
               {L"main-smaller-textures", Stage::Failed, false, 0},
               {L"main-link", Stage::Failed, true, 0},
               {L"main-roblox-downloading", Stage::Launching, false, 0},
               {L"main-webview2-downloading", Stage::Ready, false, 0},
               {L"main-webview2-unpacking", Stage::Ready, false, 0},
               {L"main-webview2-ready", Stage::Ready, false, 0},
               {L"main-webview2-failed", Stage::Ready, false, 0}};
  const std::pair<const wchar_t*, wv2_status> setups[] = {
      {L"main-webview2-downloading", {WV2_STATE_DOWNLOADING, WV2_OK, 0, 0, 37400000, 150552536}},
      {L"main-webview2-unpacking", {WV2_STATE_UNPACKING, WV2_OK, 0, 0, 209302290, 465116199}},
      {L"main-webview2-ready", {WV2_STATE_DONE, WV2_OK, 0, 0, 0, 0}},
      {L"main-webview2-failed", {WV2_STATE_FAILED, WV2_ERROR_BLOCKED, 0, 0, 0, 0}}};
  struct DialogShot {
    const wchar_t* name;
    Tab tab;
    int hot;
    int open;
  } dialogs[] = {{L"settings-graphics", Tab::Graphics, kTabFirst + 1, -1},
                 {L"settings-graphics-open", Tab::Graphics, kPopupFirst + 3, kQuality},
                 {L"settings-graphics-low", Tab::Graphics, kAdvancedButton, -1},
                 {L"settings-graphics-ultra", Tab::Graphics, 0, -1},
                 {L"settings-graphics-res-open", Tab::Graphics, kPopupFirst + 6, kRenderScale},
                 {L"settings-graphics-renderer-open", Tab::Graphics, kPopupFirst + kDirect3D9Item, kRenderer},
                 {L"settings-graphics-direct3d9", Tab::Graphics, 0, -1},
                 {L"settings-graphics-direct3d9-missing", Tab::Graphics, kPopupFirst + kGlesItem, kRenderer},
                 {L"settings-graphics-warp", Tab::Graphics, 0, -1},
                 {L"settings-graphics-gles", Tab::Graphics, 0, -1},
                 {L"settings-display", Tab::Display, option_id(kFullscreen, 0), -1},
                 {L"settings-effects", Tab::Effects, option_id(kVibrance, 0), -1},
                 {L"settings-effects-direct3d9", Tab::Effects, 0, -1},
                 {L"settings-effects-gles", Tab::Effects, 0, -1},
                 {L"settings-mods", Tab::Mods, kModsLink, -1},
                 {L"settings-captures", Tab::Captures, kVideosFolder, -1},
                 {L"settings-captures-open", Tab::Captures, kPopupFirst + 1, kCaptureSize},
                 {L"settings-performance", Tab::Performance, kOkButton, -1},
                 {L"settings-performance-win7", Tab::Performance, kAeroOff, -1},
                 {L"settings-performance-open", Tab::Performance, kPopupFirst + 6, kFrameRate},
                 {L"settings-performance-custom", Tab::Performance, 0, -1},
                 {L"settings-flags", Tab::Flags, kFlagRowFirst + 1, -1},
                 {L"settings-device", Tab::Device, option_id(kProfile, 1), -1},
                 {L"settings-about", Tab::About, kDataLink, -1},
                 {L"settings-display-theme-open", Tab::Display, kPopupFirst + 2, kTheme}};
  const std::vector<std::wstring> startup_lines = g.error_lines;
  const std::vector<std::wstring> crash_lines = {
      L"[FLog::CreatorOutput] [FrozenCrossing] Preloading 3/9 batches",
      L"[FLog::CreatorOutput] [FrozenCrossing] Preloading 4/9 batches",
      L"[crash] Windows: exception 0xc0000005 in nvwgf2umx.dll 23.21.13.9135 at offset 0x12a4f0"};
  const std::vector<std::wstring> fatal_lines = {
      L"[FLog::CreatorOutput] [FrozenCrossing] Preloading 4/9 batches",
      L"[gles] out of graphics memory: glTexSubImage2D failed and the context is lost (reset status 0x8253)",
      L"blox7: Roblox ran out of memory for its graphics and can't draw anymore. Close other programs or pick Low in "
      L"Settings, then start it again."};
  const std::pair<const Palette*, float> passes[] = {{&kLight, 1.0f}, {&kLight, 1.5f}, {&kDark, 1.0f}, {&kDark, 1.5f}};
  for (const auto& [look, scale] : passes) {
    theme = *look;
    const wchar_t* const suffix = theme.dark ? L"-dark" : L"";
    for (const MainShot& shot : mains) {
      g.stage = shot.stage;
      g.details = shot.details;
      g.unpacked = 0.42;
      g.clock = 0.9f;
      const bool fatal = wcscmp(shot.name, L"main-fatal") == 0;
      g.crashed = fatal || wcscmp(shot.name, L"main-crashed") == 0;
      g.crash_module = g.crashed && !fatal ? L"nvwgf2umx.dll" : L"";
      g.low_memory = wcscmp(shot.name, L"main-memory") == 0;
      const bool unreadable = wcscmp(shot.name, L"main-link") == 0;
      g.fatal = fatal ? L"Roblox ran out of memory for its graphics and can't draw anymore."
                : g.low_memory ? kNoMemoryLine
                : wcscmp(shot.name, L"main-graphics-memory") == 0  ? kNoGraphicsMemoryLine
                : wcscmp(shot.name, L"main-smaller-textures") == 0 ? kSmallerTexturesLine
                : unreadable ? kBadLinkLine
                             : L"";
      g.exit_code = fatal ? kFatalExit : g.crashed ? 0xC0000005u : unreadable ? kBadArgumentsExit : 1;
      g.error_lines = fatal ? fatal_lines : g.crashed ? crash_lines : startup_lines;
      if (unreadable) g.error_lines = {L"roblox://navigation/game_details?gameId=13822889"};
      g.wrong_date = wcscmp(shot.name, L"main-clock") == 0 ? L"1 January 2018" : L"";
      const bool bare = wcscmp(shot.name, L"main-no-driver") == 0;
      g.gpu_too_old = bare || wcscmp(shot.name, L"main-old-gpu") == 0;
      std::vector<GraphicsCard> cards(1);
      cards[0].vendor = bare ? 0x1002 : 0x10de;
      cards[0].name = bare ? L"Standard VGA Graphics Adapter" : L"NVIDIA GeForce 6150SE nForce 430";
      cards[0].has_driver = cards[0].too_old = !bare;
      g.gpu_trouble = graphics_trouble(cards);
      g.driver_link = driver_search(cards);
      g.repairing = wcscmp(shot.name, L"main-repairing") == 0;
      g.removed = wcscmp(shot.name, L"main-antivirus") == 0
                      ? L"An antivirus removed part of Blox7, allow Blox7 in it and try again."
                      : L"";
      g.unpack_error = wcscmp(shot.name, L"main-no-space") == 0
                           ? L"Not enough space on C:, unpacking needs 50 MB and 2 MB is free."
                           : L"";
      g.webview2 = {};
      for (const auto& [name, status] : setups)
        if (wcscmp(shot.name, name) == 0) g.webview2 = status;
      g.update = {};
      if (wcscmp(shot.name, L"main-roblox-downloading") == 0) g.update = {L"downloading", L"", 61200000, 159240833, {}, {}};
      g.detail = shot.stage == Stage::Launching ? L"Checking for a newer Roblox..." : L"";
      if (!g.update.phase.empty()) g.detail = download_line(g.update);
      g.main.springs.clear();
      g.main.hot = shot.hot;
      g.main.active = true;
      g.main.width = kMainWidth;
      g.main.height = main_content_height() + kCommandHeight;
      wchar_t file[64];
      std::swprintf(file, 64, L"\\%ls%ls@%gx.png", shot.name, suffix, scale);
      written += render_canvas(wic, g.main, scale, dir + file);
    }
    g.stage = Stage::Ready;
    const OsInfo machine = g.os;
    for (const DialogShot& shot : dialogs) {
      if (!kDirect3D9Included && wcsstr(shot.name, L"direct3d9")) continue;
      const bool seven = wcscmp(shot.name, L"settings-performance-win7") == 0;
      g.os = seven ? OsInfo{6, 1, 7601} : machine;
      g.pending = g.settings;
      g.pending.aero_off = seven;
      if (wcscmp(shot.name, L"settings-graphics-low") == 0) {
        g.pending.quality = L"low";
        g.pending.resolution = 0;
      } else if (wcscmp(shot.name, L"settings-graphics-ultra") == 0) {
        g.pending.quality = L"ultra";
        g.pending.resolution = 0;
      } else if (wcscmp(shot.name, L"settings-graphics-direct3d9") == 0 || wcscmp(shot.name, L"settings-effects-direct3d9") == 0) {
        g.pending.backend = L"direct3d9";
      } else if (wcscmp(shot.name, L"settings-graphics-gles") == 0 || wcscmp(shot.name, L"settings-effects-gles") == 0) {
        g.pending.backend = L"opengl";
      } else if (wcscmp(shot.name, L"settings-graphics-warp") == 0) {
        g.pending.backend = L"opengl";
        g.pending.angle = true;
        g.pending.warp = true;
      } else if (wcscmp(shot.name, L"settings-performance-custom") == 0) {
        g.pending.frame_rate_limit = L"90";
      }
      g.direct3d9 = {true, true, parse_direct3d9_adapters(wcscmp(shot.name, L"settings-graphics-direct3d9-missing") == 0
                                                              ? "1002:71c5 000003bb\n"
                                                              : "10de:2c59 000003bf\n")};
      g.tab = shot.tab;
      g.dialog.springs.clear();
      g.dialog.hot = shot.hot;
      g.dialog.open_combo = shot.open;
      g.dialog.active = true;
      g.dirty = shot.tab == Tab::Flags;
      g.flag_selected = shot.tab == Tab::Flags ? 3 : -1;
      g.name_text = shot.tab == Tab::Flags ? L"FFlagDebugGraphicsPreferD3D11" : L"";
      g.value_text = shot.tab == Tab::Flags ? L"False" : L"";
      g.focus = shot.tab == Tab::Flags ? kValueField : 0;
      g.caret = g.value_text.size();
      g.caret_on = true;
      g.flag_message = shot.tab == Tab::Flags ? L"Blox7 sets this flag itself, so it can't be added." : L"";
      g.flag_error = shot.tab == Tab::Flags;
      g.dialog.width = kDialogWidth;
      g.dialog.height = kDialogHeight;
      wchar_t file[64];
      std::swprintf(file, 64, L"\\%ls%ls@%gx.png", shot.name, suffix, scale);
      written += render_canvas(wic, g.dialog, scale, dir + file);
    }
    struct AdvancedShot {
      const wchar_t* name;
      const wchar_t* quality;
      const wchar_t* backend;
      int open;
    } advanced[] = {{L"advanced", L"superhq", L"direct-vulkan", -1},
                    {L"advanced-open", L"superhq", L"direct-vulkan", kAdvancedFirst},
                    {L"advanced-low", L"low", L"direct-vulkan", -1},
                    {L"advanced-ultra", L"ultra", L"direct-vulkan", -1},
                    {L"advanced-gles", L"superhq", L"opengl", -1},
                    {L"advanced-ui150", L"superhq", L"direct-vulkan", -1}};
    g.advanced.draw = draw_advanced;
    for (const AdvancedShot& shot : advanced) {
      g.pending = g.settings;
      g.pending.quality = shot.quality;
      g.pending.backend = shot.backend;
      g.pending.resolution = 0;
      g.pending.ui_scale = wcscmp(shot.name, L"advanced-ui150") == 0 ? 150 : 100;
      g.pending.advanced.clear();
      if (wcscmp(shot.name, L"advanced") == 0) {
        g.pending.resolution = 5;
        g.pending.advanced = {{"msaa", "8"}, {"shadows", "half"}};
      }
      g.advanced.springs.clear();
      g.advanced.hot = 0;
      g.advanced.open_combo = shot.open;
      g.advanced.active = true;
      g.advanced.width = kAdvancedWidth;
      g.advanced.height = kAdvancedHeight;
      wchar_t file[64];
      std::swprintf(file, 64, L"\\%ls%ls@%gx.png", shot.name, suffix, scale);
      written += render_canvas(wic, g.advanced, scale, dir + file);
    }
  }
  release(wic);
  return written ? 0 : 1;
}

int run_launcher(HINSTANCE instance, int show) {
  HANDLE single = g.single = CreateMutexW(nullptr, TRUE, L"Local\\Blox7.Launcher");
  if (single && GetLastError() == ERROR_ALREADY_EXISTS) {
    if (g.visiting) return 0;
    if (g.child.hProcess) {
      g.paths = resolve_paths();
      watch_child();
      const bool started_again = g.child.hProcess != nullptr;
      for (; g.child.hProcess; Sleep(250)) watch_child();
      if (started_again && g.stage != Stage::Failed && !nvidia_ended(g.exit_code)) return 0;
      MessageBoxW(nullptr, (headline() + L".\n\n" + status_line()).c_str(), L"Blox7",
                  MB_ICONERROR | MB_SETFOREGROUND | MB_TOPMOST);
    } else if (HWND other = FindWindowW(kMainClass, nullptr)) {
      ShowWindow(other, SW_RESTORE);
      SetForegroundWindow(other);
    }
    return 0;
  }
  if (!init_graphics()) {
    if (os_info().vista()) {
      if (!offer_platform_update(init_graphics)) return 1;
    } else {
      MessageBoxW(nullptr, L"Blox7 needs Direct2D (Windows 7 SP1 or newer).", L"Blox7", MB_ICONERROR);
      return 1;
    }
  }
  g.paths = resolve_paths();
  tidy_update(g.paths);
  read_machine();
  follow_theme();
  refresh_info();
  refresh_join_links(g.paths);
  refresh_roblox_shortcut(g.paths);

  WNDCLASSEXW wc{};
  wc.cbSize = sizeof wc;
  wc.lpfnWndProc = window_proc;
  wc.hInstance = instance;
  wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
  wc.hIconSm = wc.hIcon;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.lpszClassName = kMainClass;
  RegisterClassExW(&wc);
  wc.hIcon = nullptr;
  wc.hIconSm = nullptr;
  wc.lpszClassName = kDialogClass;
  RegisterClassExW(&wc);

  g.main.draw = draw_main;
  if (!g.child.hProcess && !g.visiting && !runtime_ready(g.paths)) show_unpacking();
  if (webview2_setup_wanted(g.paths)) begin_webview2();
  else if (g.paths.webview2.empty() && wv2_leftover()) std::thread([] { wv2_leftover_remove(); }).detach();
  HWND hwnd = create_window(g.main, kMainClass, L"Blox7", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, 0, kMainWidth,
                            main_content_height() + kCommandHeight, nullptr);
  if (!hwnd) return 1;
  if (g.webview2.state != WV2_STATE_IDLE) SetTimer(hwnd, kWebView2Timer, 500, nullptr);
  if (HMENU menu = GetSystemMenu(hwnd, FALSE)) {
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kAboutCommand, L"About Blox7...");
  }
  const bool failed = g.child.hProcess != nullptr;
  if (failed) watch_child();
  else if (const DWORD game = running_game()) follow(game, L"");
  if (g.visiting) SetTimer(hwnd, kVisitTimer, kQuietStartMs, nullptr);
  else ShowWindow(hwnd, show == SW_HIDE ? SW_SHOWNORMAL : show);
  if (failed) bring_up(hwnd);
  UpdateWindow(hwnd);

  if (g.stage == Stage::Unpacking) start_unpack();
  else if (!g.visiting) std::thread([] {
    prepare_data(g.paths);
    remove_old_runtimes(g.paths);
  }).detach();
  if (g.settings.self_update && !g.visiting) std::thread([hwnd] {
    if (update_self(g.paths)) PostMessageW(hwnd, kSelfUpdated, 0, 0);
  }).detach();

  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  return static_cast<int>(msg.wParam);
}

void start_watcher(const Paths& paths, std::wstring link) {
  std::wstring lower = link;
  for (wchar_t& ch : lower) ch = static_cast<wchar_t>(towlower(ch));
  for (size_t ticket; (ticket = lower.find(L"+gameinfo:")) != std::wstring::npos;) {
    const size_t length = std::min(lower.find(L'+', ticket + 1), lower.size()) - ticket;
    lower.erase(ticket, length);
    link.erase(ticket, length);
  }
  if (link.find_first_of(L"\"\\ \t") != std::wstring::npos) link.clear();
  HANDLE self = nullptr;
  if (!DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &self,
                       SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, TRUE, 0))
    return;
  std::wstring command = L"\"" + paths.exe + L"\" --watch " + std::to_wstring(reinterpret_cast<uintptr_t>(self)) +
                         L" \"" + link + L"\"";
  SIZE_T size = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
  std::vector<char> attributes(size);
  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = sizeof startup;
  startup.StartupInfo.dwFlags = STARTF_FORCEOFFFEEDBACK;
  startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
  PROCESS_INFORMATION process{};
  if (InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &size)) {
    if (UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &self, sizeof self,
                                  nullptr, nullptr) &&
        CreateProcessW(paths.exe.c_str(), command.data(), nullptr, nullptr, TRUE, EXTENDED_STARTUPINFO_PRESENT, nullptr,
                       paths.home.c_str(), &startup.StartupInfo, &process)) {
      CloseHandle(process.hThread);
      CloseHandle(process.hProcess);
    }
    DeleteProcThreadAttributeList(startup.lpAttributeList);
  }
  CloseHandle(self);
}

int show_start(HINSTANCE instance) {
  g.visiting = true;
  return run_launcher(instance, SW_HIDE);
}

void open_launcher() {
  const std::wstring exe = image_path(GetCurrentProcess());
  std::wstring command = L"\"" + exe + L"\" --starting";
  STARTUPINFOW startup{};
  startup.cb = sizeof startup;
  PROCESS_INFORMATION process{};
  if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process))
    return;
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
}

int watch_link(HINSTANCE instance, const wchar_t* process, const wchar_t* link) {
  g.child.hProcess = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(wcstoull(process, nullptr, 10)));
  g.child.dwProcessId = GetProcessId(g.child.hProcess);
  FILETIME exited{}, kernel{}, user{};
  if (!g.child.dwProcessId || !GetProcessTimes(g.child.hProcess, &g.launched, &exited, &kernel, &user)) return 1;
  const ULONGLONG quiet_until = GetTickCount64() + kQuietStartMs;
  bool shown = false;
  g.memory_peak = windows_memory().peak;
  while (WaitForSingleObject(g.child.hProcess, g.window_seen ? INFINITE : 250) == WAIT_TIMEOUT) {
    g.window_seen = child_has_window();
    tell_launcher(link);
    shown = shown || FindWindowW(kMainClass, nullptr);
    if (shown || g.window_seen || GetTickCount64() < quiet_until || child_shows(kMessageBoxClass) || running_game())
      continue;
    shown = true;
    open_launcher();
  }
  DWORD code = 0;
  GetExitCodeProcess(g.child.hProcess, &code);
  const auto someone_shows = [] { return FindWindowW(kMainClass, nullptr) || running_game(); };
  bool refused = code == kAlreadyRunningExit && !someone_shows();
  for (int i = 0; refused && i < 20; i++) {
    Sleep(250);
    refused = !someone_shows();
  }
  if (HWND game = code == kAlreadyRunningExit ? game_window() : nullptr) {
    if (IsIconic(game)) ShowWindow(game, SW_RESTORE);
    SetForegroundWindow(game);
  }
  if ((ended_well(code) && !refused) || tell_launcher(link)) return 0;
  g.stage = Stage::Launching;
  g.link = link;
  return run_launcher(instance, SW_SHOWNORMAL);
}

}  // namespace blox7
