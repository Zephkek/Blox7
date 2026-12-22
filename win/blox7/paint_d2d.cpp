#include "paint.h"

#include <dwrite.h>
#include <wincodec.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <map>
#include <unordered_map>
#include <vector>

#include "blox7.h"

namespace blox7 {
namespace {

D2D1_COLOR_F rgb(uint32_t hex, float alpha = 1.0f) { return D2D1::ColorF(hex, alpha); }

struct Mask {
  ID2D1Bitmap* bitmap = nullptr;
  D2D1_RECT_F at{};
};

class Direct2DDrawing final : public Drawing {
 public:
  bool start();
  std::unique_ptr<Painter> window(HWND hwnd, float dpi) override;
  std::unique_ptr<Painter> picture(UINT width, UINT height, float dpi) override;
  void measure_at(float) override {}
  float text_width(const std::wstring& s, Font font) override;
  size_t text_lines(const std::wstring& s, Font font, float width) override;

  IDWriteTextFormat* format(Font font) const { return formats[static_cast<size_t>(font)]; }
  ID2D1PathGeometry* geometry(Shape shape) const { return shapes[static_cast<size_t>(shape)]; }
  bool draws_text();

  ID2D1Factory* d2d = nullptr;
  IDWriteFactory* dw = nullptr;
  IDWriteRenderingParams* text_params = nullptr;
  bool glyph_text = false;
  bool text_checked = false;
  ID2D1StrokeStyle* round = nullptr;

 private:
  IDWriteTextFormat* make_font(float size, DWRITE_FONT_WEIGHT weight, DWRITE_TEXT_ALIGNMENT align, bool middle, bool single_line,
                               const wchar_t* family = L"Segoe UI");
  void create_fonts();
  ID2D1PathGeometry* combine(ID2D1Geometry* a, ID2D1Geometry* b, D2D1_COMBINE_MODE mode);
  void build_logo();
  ID2D1PathGeometry* svg_path(const char* d);

  IDWriteTextFormat* formats[6] = {};
  ID2D1PathGeometry* shapes[5] = {};
};

Direct2DDrawing g_direct2d;

IDWriteTextFormat* Direct2DDrawing::make_font(float size, DWRITE_FONT_WEIGHT weight, DWRITE_TEXT_ALIGNMENT align, bool middle,
                                              bool single_line, const wchar_t* family) {
  IDWriteTextFormat* format = nullptr;
  if (FAILED(dw->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size,
                                  L"en-us", &format)))
    return nullptr;
  format->SetTextAlignment(align);
  if (middle) format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
  if (single_line) {
    format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    IDWriteInlineObject* dots = nullptr;
    if (SUCCEEDED(dw->CreateEllipsisTrimmingSign(format, &dots))) {
      DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
      format->SetTrimming(&trimming, dots);
      dots->Release();
    }
  }
  return format;
}

void Direct2DDrawing::create_fonts() {
  constexpr auto lead = DWRITE_TEXT_ALIGNMENT_LEADING;
  constexpr auto normal = DWRITE_FONT_WEIGHT_NORMAL;
  const auto set = [this](Font font, IDWriteTextFormat* made) { formats[static_cast<size_t>(font)] = made; };
  set(Font::Body, make_font(12, normal, lead, false, true));
  set(Font::Centered, make_font(12, normal, DWRITE_TEXT_ALIGNMENT_CENTER, true, true));
  set(Font::Field, make_font(12, normal, lead, true, true));
  set(Font::Instruction, make_font(16, normal, lead, false, true));
  set(Font::Paragraph, make_font(12, normal, lead, false, false));
  if (format(Font::Paragraph)) format(Font::Paragraph)->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, 15, 12);
  set(Font::Mono, make_font(12, normal, lead, false, true, L"Consolas"));
}

float Direct2DDrawing::text_width(const std::wstring& s, Font font) {
  IDWriteTextLayout* layout = nullptr;
  DWRITE_TEXT_METRICS metrics{};
  if (format(font) && SUCCEEDED(dw->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()), format(font), 4000, 200, &layout))) {
    layout->GetMetrics(&metrics);
    layout->Release();
  }
  return metrics.widthIncludingTrailingWhitespace;
}

size_t Direct2DDrawing::text_lines(const std::wstring& s, Font font, float width) {
  IDWriteTextLayout* layout = nullptr;
  DWRITE_TEXT_METRICS metrics{};
  if (format(font) && SUCCEEDED(dw->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()), format(font), width, 200, &layout))) {
    layout->GetMetrics(&metrics);
    layout->Release();
  }
  return metrics.lineCount;
}

ID2D1PathGeometry* Direct2DDrawing::combine(ID2D1Geometry* a, ID2D1Geometry* b, D2D1_COMBINE_MODE mode) {
  ID2D1PathGeometry* out = nullptr;
  ID2D1GeometrySink* sink = nullptr;
  if (!a || !b || FAILED(d2d->CreatePathGeometry(&out)) || FAILED(out->Open(&sink))) {
    release(out);
    return nullptr;
  }
  const HRESULT hr = a->CombineWithGeometry(b, mode, nullptr, 0.02f, sink);
  sink->Close();
  sink->Release();
  if (FAILED(hr)) release(out);
  return out;
}

void Direct2DDrawing::build_logo() {
  constexpr float half = kLogoHalf, gap = kLogoGap, counter = kLogoCounter, corner = kLogoCorner;
  ID2D1RoundedRectangleGeometry* outer = nullptr;
  ID2D1RectangleGeometry* hole = nullptr;
  d2d->CreateRoundedRectangleGeometry(D2D1::RoundedRect(D2D1::RectF(-half, -half, half, half), corner, corner), &outer);
  d2d->CreateRectangleGeometry(D2D1::RectF(-counter, -counter, counter, counter), &hole);
  const D2D1_RECT_F panes[4] = {D2D1::RectF(-half, -half, -gap / 2, -gap / 2), D2D1::RectF(gap / 2, -half, half, -gap / 2),
                                D2D1::RectF(-half, gap / 2, -gap / 2, half), D2D1::RectF(gap / 2, gap / 2, half, half)};
  for (int i = 0; i < 4; ++i) {
    ID2D1RectangleGeometry* pane = nullptr;
    d2d->CreateRectangleGeometry(panes[i], &pane);
    ID2D1PathGeometry* clipped = combine(outer, pane, D2D1_COMBINE_MODE_INTERSECT);
    shapes[i] = combine(clipped, hole, D2D1_COMBINE_MODE_EXCLUDE);
    release(clipped);
    release(pane);
  }
  release(outer);
  release(hole);
}

struct GeometrySink {
  ID2D1GeometrySink* sink;
  void begin(D2D1_POINT_2F at) { sink->BeginFigure(at, D2D1_FIGURE_BEGIN_FILLED); }
  void bezier(D2D1_POINT_2F a, D2D1_POINT_2F b, D2D1_POINT_2F to) { sink->AddBezier(D2D1::BezierSegment(a, b, to)); }
  void arc(D2D1_POINT_2F to, float rx, float ry, float angle, bool large, bool sweep) {
    sink->AddArc(D2D1::ArcSegment(to, D2D1::SizeF(rx, ry), angle,
                                  sweep ? D2D1_SWEEP_DIRECTION_CLOCKWISE : D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE,
                                  large ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
  }
  void close() { sink->EndFigure(D2D1_FIGURE_END_CLOSED); }
};

ID2D1PathGeometry* Direct2DDrawing::svg_path(const char* d) {
  ID2D1PathGeometry* geometry = nullptr;
  ID2D1GeometrySink* sink = nullptr;
  if (FAILED(d2d->CreatePathGeometry(&geometry)) || FAILED(geometry->Open(&sink))) {
    release(geometry);
    return nullptr;
  }
  GeometrySink to{sink};
  read_svg_path(d, to);
  const bool ok = SUCCEEDED(sink->Close());
  sink->Release();
  if (!ok) release(geometry);
  return geometry;
}

bool Direct2DDrawing::start() {
  HMODULE d2d1 = system_library(L"d2d1.dll");
  HMODULE dwrite = system_library(L"dwrite.dll");
  using CreateD2D = HRESULT(WINAPI*)(D2D1_FACTORY_TYPE, REFIID, const D2D1_FACTORY_OPTIONS*, void**);
  using CreateDWrite = HRESULT(WINAPI*)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**);
  auto create_d2d = d2d1 ? reinterpret_cast<CreateD2D>(GetProcAddress(d2d1, "D2D1CreateFactory")) : nullptr;
  auto create_dw = dwrite ? reinterpret_cast<CreateDWrite>(GetProcAddress(dwrite, "DWriteCreateFactory")) : nullptr;
  if (!create_d2d || !create_dw ||
      FAILED(create_d2d(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr, reinterpret_cast<void**>(&d2d))) ||
      FAILED(create_dw(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&dw)))) {
    return false;
  }
  const D2D1_STROKE_STYLE_PROPERTIES style =
      D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
  d2d->CreateStrokeStyle(style, nullptr, 0, &round);
  build_logo();
  shapes[static_cast<size_t>(Shape::Discord)] = svg_path(kDiscordMark);
  create_fonts();
  return true;
}

bool Direct2DDrawing::draws_text() {
  ID2D1DCRenderTarget* rt = nullptr;
  const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
      D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
  if (!format(Font::Body) || FAILED(d2d->CreateDCRenderTarget(&props, &rt))) return true;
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
  if (previous && SUCCEEDED(rt->BindDC(dc, &area)) && SUCCEEDED(rt->CreateSolidColorBrush(rgb(0), &brush))) {
    rt->BeginDraw();
    rt->DrawText(L"x", 1, format(Font::Body), D2D1::RectF(0, 0, 8, 8), brush);
    drawn = SUCCEEDED(rt->EndDraw());
  }
  release(brush);
  release(rt);
  if (previous) SelectObject(dc, previous);
  if (pixels) DeleteObject(pixels);
  if (dc) DeleteDC(dc);
  return drawn;
}

IWICImagingFactory* wic_factory() {
  static IWICImagingFactory* const factory = [] {
    HMODULE ole = system_library(L"ole32.dll");
    using CoInit = HRESULT(WINAPI*)(LPVOID, DWORD);
    using CoCreate = HRESULT(WINAPI*)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID*);
    auto init = ole ? reinterpret_cast<CoInit>(GetProcAddress(ole, "CoInitializeEx")) : nullptr;
    auto create = ole ? reinterpret_cast<CoCreate>(GetProcAddress(ole, "CoCreateInstance")) : nullptr;
    IWICImagingFactory* wic = nullptr;
    if (init && create && SUCCEEDED(init(nullptr, COINIT_APARTMENTTHREADED)))
      create(kWicFactory, nullptr, CLSCTX_INPROC_SERVER, __uuidof(IWICImagingFactory), reinterpret_cast<void**>(&wic));
    return wic;
  }();
  return factory;
}

class Direct2DPainter final : public Painter {
 public:
  ~Direct2DPainter() override;
  bool open(HWND hwnd, float dpi);
  bool open(UINT width, UINT height, float dpi);

  bool frame(void (*scene)()) override;
  void resize(UINT width, UINT height) override {
    if (window_rt) window_rt->Resize(D2D1::SizeU(width, height));
  }
  void set_dpi(float dpi) override { rt->SetDpi(dpi, dpi); }
  bool save(const std::wstring& file) override;

  void fill_rect(const D2D1_RECT_F& r, const Ink& ink) override {
    if (ID2D1Brush* b = brush(ink)) rt->FillRectangle(&r, b);
  }
  void fill_round(const D2D1_RECT_F& r, float radius, const Ink& ink) override {
    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(r, radius, radius);
    if (ID2D1Brush* b = brush(ink)) rt->FillRoundedRectangle(&rr, b);
  }
  void fill_ellipse(D2D1_POINT_2F center, float rx, float ry, const Ink& ink) override {
    const D2D1_ELLIPSE e = D2D1::Ellipse(center, rx, ry);
    if (ID2D1Brush* b = brush(ink)) rt->FillEllipse(&e, b);
  }
  void fill_path(Points points, const Ink& ink) override {
    ID2D1Brush* b = brush(ink);
    ID2D1PathGeometry* geometry = b ? polyline(points, true, true) : nullptr;
    if (geometry) rt->FillGeometry(geometry, b);
    release(geometry);
  }
  void fill_shape(Shape shape, const Ink& ink) override {
    ID2D1PathGeometry* geometry = g_direct2d.geometry(shape);
    ID2D1Brush* b = geometry ? brush(ink) : nullptr;
    if (b) rt->FillGeometry(geometry, b);
  }
  void stroke_rect(const D2D1_RECT_F& r, const Ink& ink) override {
    if (ID2D1Brush* b = brush(ink)) rt->DrawRectangle(&r, b, 1);
  }
  void stroke_round(const D2D1_RECT_F& r, float radius, const Ink& ink) override {
    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(r, radius, radius);
    if (ID2D1Brush* b = brush(ink)) rt->DrawRoundedRectangle(&rr, b, 1);
  }
  void stroke_ellipse(D2D1_POINT_2F center, float radius, const Ink& ink) override {
    const D2D1_ELLIPSE e = D2D1::Ellipse(center, radius, radius);
    if (ID2D1Brush* b = brush(ink)) rt->DrawEllipse(&e, b, 1);
  }
  void stroke_path(Points points, const Ink& ink, float width, bool closed) override {
    ID2D1Brush* b = brush(ink);
    ID2D1PathGeometry* geometry = b ? polyline(points, closed, false) : nullptr;
    if (geometry) rt->DrawGeometry(geometry, b, width, g_direct2d.round);
    release(geometry);
  }
  void stroke_shape(Shape shape, const Ink& ink, float width) override {
    ID2D1PathGeometry* geometry = g_direct2d.geometry(shape);
    ID2D1Brush* b = geometry ? brush(ink) : nullptr;
    if (b) rt->DrawGeometry(geometry, b, width);
  }
  void line(D2D1_POINT_2F from, D2D1_POINT_2F to, const Ink& ink) override {
    if (ID2D1Brush* b = brush(ink)) rt->DrawLine(from, to, b, 1);
  }
  void text(const std::wstring& s, Font font, const D2D1_RECT_F& area, uint32_t color) override;
  void text_line(const std::wstring& s, Font font, D2D1_POINT_2F at, float height, uint32_t color) override;

  void clip(const D2D1_RECT_F& r, bool smooth) override {
    rt->PushAxisAlignedClip(&r, smooth ? D2D1_ANTIALIAS_MODE_PER_PRIMITIVE : D2D1_ANTIALIAS_MODE_ALIASED);
  }
  void unclip() override { rt->PopAxisAlignedClip(); }
  D2D1_MATRIX_3X2_F transform() override {
    D2D1_MATRIX_3X2_F m;
    rt->GetTransform(&m);
    return m;
  }
  void set_transform(const D2D1_MATRIX_3X2_F& m) override { rt->SetTransform(m); }

  float pixels_per_dip() const;
  void rasterize(std::vector<Mask>& out, float x, float y, DWRITE_MEASURING_MODE measuring, const DWRITE_GLYPH_RUN* run);
  void bar(std::vector<Mask>& out, float x, float y, float width, float thickness);

 private:
  ID2D1Brush* solid(uint32_t color, float alpha = 1) {
    brush_->SetColor(rgb(color, alpha));
    return brush_;
  }
  ID2D1Brush* brush(const Ink& ink) { return ink.count ? gradient(ink) : solid(ink.color, ink.alpha); }
  ID2D1Brush* gradient(const Ink& ink);
  ID2D1PathGeometry* polyline(Points points, bool closed, bool filled);
  HRESULT draw(void (*scene)());
  void drop_masks();
  const std::vector<Mask>& masks_for(const std::wstring& s, IDWriteTextFormat* format, float x, float y, float w, float h);
  void draw_masks(const std::vector<Mask>& masks, ID2D1Brush* brush);

  ID2D1RenderTarget* rt = nullptr;
  ID2D1HwndRenderTarget* window_rt = nullptr;
  IWICBitmap* bitmap = nullptr;
  ID2D1SolidColorBrush* brush_ = nullptr;
  std::map<uint64_t, ID2D1LinearGradientBrush*> gradients;
  std::unordered_map<std::wstring, std::vector<Mask>> masks;
};

Direct2DPainter::~Direct2DPainter() {
  for (auto& entry : gradients) release(entry.second);
  drop_masks();
  release(brush_);
  release(rt);
  release(bitmap);
}

bool Direct2DPainter::open(HWND hwnd, float dpi) {
  RECT client;
  GetClientRect(hwnd, &client);
  const D2D1_SIZE_U size = D2D1::SizeU(static_cast<UINT32>(client.right), static_cast<UINT32>(client.bottom));
  const D2D1_RENDER_TARGET_TYPE type =
      os_info().windows8_preview() ? D2D1_RENDER_TARGET_TYPE_SOFTWARE : D2D1_RENDER_TARGET_TYPE_DEFAULT;
  const D2D1_RENDER_TARGET_PROPERTIES props =
      D2D1::RenderTargetProperties(type, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), dpi, dpi);
  if (FAILED(g_direct2d.d2d->CreateHwndRenderTarget(props, D2D1::HwndRenderTargetProperties(hwnd, size), &window_rt))) return false;
  rt = window_rt;
  return SUCCEEDED(rt->CreateSolidColorBrush(rgb(0), &brush_));
}

bool Direct2DPainter::open(UINT width, UINT height, float dpi) {
  IWICImagingFactory* wic = wic_factory();
  if (!wic || FAILED(wic->CreateBitmap(width, height, kPremultipliedBgra, WICBitmapCacheOnLoad, &bitmap))) return false;
  const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
      D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), dpi, dpi);
  return SUCCEEDED(g_direct2d.d2d->CreateWicBitmapRenderTarget(bitmap, props, &rt)) &&
         SUCCEEDED(rt->CreateSolidColorBrush(rgb(0), &brush_));
}

bool Direct2DPainter::save(const std::wstring& file) {
  IWICImagingFactory* wic = wic_factory();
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

// d2d charges per gradient so we cache them
ID2D1Brush* Direct2DPainter::gradient(const Ink& ink) {
  uint64_t key = 1469598103934665603ULL;
  const auto feed = [&key](uint64_t value) { key = (key ^ value) * 1099511628211ULL; };
  D2D1_GRADIENT_STOP raw[8];
  for (size_t i = 0; i < ink.count; ++i) {
    const Stop& stop = ink.stops[i];
    feed(static_cast<uint64_t>(stop.at * 10000));
    feed(stop.color);
    feed(static_cast<uint64_t>(stop.alpha * 1000));
    raw[i] = {stop.at, rgb(stop.color, stop.alpha)};
  }
  const auto found = gradients.find(key);
  ID2D1LinearGradientBrush* made = found == gradients.end() ? nullptr : found->second;
  if (!made) {
    ID2D1GradientStopCollection* collection = nullptr;
    if (SUCCEEDED(rt->CreateGradientStopCollection(raw, static_cast<UINT32>(ink.count), &collection))) {
      rt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(ink.from, ink.to), collection, &made);
      collection->Release();
    }
    if (!made) return nullptr;
    gradients[key] = made;
  }
  made->SetStartPoint(ink.from);
  made->SetEndPoint(ink.to);
  made->SetOpacity(ink.alpha);
  return made;
}

ID2D1PathGeometry* Direct2DPainter::polyline(Points points, bool closed, bool filled) {
  ID2D1PathGeometry* geometry = nullptr;
  ID2D1GeometrySink* sink = nullptr;
  if (FAILED(g_direct2d.d2d->CreatePathGeometry(&geometry)) || FAILED(geometry->Open(&sink))) {
    release(geometry);
    return nullptr;
  }
  const D2D1_POINT_2F* p = points.begin();
  sink->BeginFigure(*p, filled ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
  for (++p; p != points.end(); ++p) sink->AddLine(*p);
  sink->EndFigure(closed ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN);
  sink->Close();
  sink->Release();
  return geometry;
}

float Direct2DPainter::pixels_per_dip() const {
  FLOAT x = 96, y = 96;
  rt->GetDpi(&x, &y);
  return x / 96;
}

void Direct2DPainter::rasterize(std::vector<Mask>& out, float x, float y, DWRITE_MEASURING_MODE measuring, const DWRITE_GLYPH_RUN* run) {
  D2D1_MATRIX_3X2_F t;
  rt->GetTransform(&t);
  const float scale = pixels_per_dip();
  if (t._12 == 0 && t._21 == 0 && t._22 != 0) {
    const float pixel_y = (y * t._22 + t._32) * scale;
    y += (std::floor(pixel_y + 0.5f) - pixel_y) / (t._22 * scale);
  }
  const DWRITE_MATRIX m{t._11, t._12, t._21, t._22, t._31 * scale, t._32 * scale};
  DWRITE_RENDERING_MODE mode = DWRITE_RENDERING_MODE_CLEARTYPE_NATURAL_SYMMETRIC;
  if (g_direct2d.text_params) run->fontFace->GetRecommendedRenderingMode(run->fontEmSize, scale, measuring, g_direct2d.text_params, &mode);
  if (mode == DWRITE_RENDERING_MODE_DEFAULT || mode == DWRITE_RENDERING_MODE_OUTLINE)
    mode = DWRITE_RENDERING_MODE_CLEARTYPE_NATURAL_SYMMETRIC;
  const DWRITE_TEXTURE_TYPE type = mode == DWRITE_RENDERING_MODE_ALIASED ? DWRITE_TEXTURE_ALIASED_1x1 : DWRITE_TEXTURE_CLEARTYPE_3x1;
  IDWriteGlyphRunAnalysis* analysis = nullptr;
  if (FAILED(g_direct2d.dw->CreateGlyphRunAnalysis(run, scale, &m, mode, measuring, x, y, &analysis))) return;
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
  if (FAILED(rt->CreateBitmap(D2D1::SizeU(w, h), alpha.data(), pitch, props, &mask.bitmap))) return;
  mask.at = D2D1::RectF(static_cast<float>(b.left), static_cast<float>(b.top), static_cast<float>(b.right),
                        static_cast<float>(b.bottom));
  out.push_back(mask);
}

void Direct2DPainter::bar(std::vector<Mask>& out, float x, float y, float width, float thickness) {
  D2D1_MATRIX_3X2_F t;
  rt->GetTransform(&t);
  const float scale = pixels_per_dip();
  const auto at = [&](float px, float py) {
    return D2D1::Point2F((px * t._11 + py * t._21 + t._31) * scale, (px * t._12 + py * t._22 + t._32) * scale);
  };
  const D2D1_POINT_2F a = at(x, y), b = at(x + width, y + thickness);
  Mask mask;
  mask.at = D2D1::RectF(std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y));
  out.push_back(mask);
}

struct MaskTarget {
  Direct2DPainter* painter;
  std::vector<Mask>* masks;
};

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
  HRESULT STDMETHODCALLTYPE GetCurrentTransform(void* to, DWRITE_MATRIX* m) override {
    const D2D1_MATRIX_3X2_F t = static_cast<MaskTarget*>(to)->painter->transform();
    *m = {t._11, t._12, t._21, t._22, t._31, t._32};
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void* to, FLOAT* scale) override {
    *scale = static_cast<MaskTarget*>(to)->painter->pixels_per_dip();
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE DrawGlyphRun(void* to, FLOAT x, FLOAT y, DWRITE_MEASURING_MODE measuring, const DWRITE_GLYPH_RUN* run,
                                         const DWRITE_GLYPH_RUN_DESCRIPTION*, IUnknown*) override {
    const MaskTarget& target = *static_cast<MaskTarget*>(to);
    target.painter->rasterize(*target.masks, x, y, measuring, run);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE DrawUnderline(void* to, FLOAT x, FLOAT y, const DWRITE_UNDERLINE* line, IUnknown*) override {
    const MaskTarget& target = *static_cast<MaskTarget*>(to);
    target.painter->bar(*target.masks, x, y + line->offset, line->width, line->thickness);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE DrawStrikethrough(void* to, FLOAT x, FLOAT y, const DWRITE_STRIKETHROUGH* line, IUnknown*) override {
    const MaskTarget& target = *static_cast<MaskTarget*>(to);
    target.painter->bar(*target.masks, x, y + line->offset, line->width, line->thickness);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE DrawInlineObject(void* to, FLOAT x, FLOAT y, IDWriteInlineObject* object, BOOL sideways, BOOL rtl,
                                             IUnknown* effect) override {
    return object->Draw(to, this, x, y, sideways, rtl, effect);
  }
};

MaskRenderer g_masks;

const std::vector<Mask>& Direct2DPainter::masks_for(const std::wstring& s, IDWriteTextFormat* format, float x, float y, float w, float h) {
  D2D1_MATRIX_3X2_F t;
  rt->GetTransform(&t);
  std::wstring key = s;
  for (const float v : {x, y, w, h, t._11, t._12, t._21, t._22, t._31, t._32, pixels_per_dip()})
    key += L'\x1f' + std::to_wstring(std::bit_cast<uint32_t>(v));
  key += L'\x1f' + std::to_wstring(reinterpret_cast<uintptr_t>(format));
  if (const auto found = masks.find(key); found != masks.end()) return found->second;
  std::vector<Mask>& out = masks[key];
  IDWriteTextLayout* layout = nullptr;
  if (SUCCEEDED(g_direct2d.dw->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()), format, w, h, &layout))) {
    MaskTarget target{this, &out};
    layout->Draw(&target, &g_masks, x, y);
    layout->Release();
  }
  return out;
}

void Direct2DPainter::draw_masks(const std::vector<Mask>& list, ID2D1Brush* brush) {
  D2D1_MATRIX_3X2_F saved;
  rt->GetTransform(&saved);
  const float scale = pixels_per_dip();
  const D2D1_ANTIALIAS_MODE aa = rt->GetAntialiasMode();
  rt->SetTransform(D2D1::Matrix3x2F::Scale(1 / scale, 1 / scale));
  rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
  for (const Mask& mask : list) {
    if (mask.bitmap) rt->FillOpacityMask(mask.bitmap, brush, D2D1_OPACITY_MASK_CONTENT_TEXT_NATURAL, &mask.at, nullptr);
    else rt->FillRectangle(mask.at, brush);
  }
  rt->SetAntialiasMode(aa);
  rt->SetTransform(saved);
}

void Direct2DPainter::drop_masks() {
  for (auto& entry : masks)
    for (Mask& mask : entry.second) release(mask.bitmap);
  masks.clear();
}

void Direct2DPainter::text(const std::wstring& s, Font font, const D2D1_RECT_F& area, uint32_t color) {
  IDWriteTextFormat* format = g_direct2d.format(font);
  if (!format) return;
  if (g_direct2d.glyph_text)
    draw_masks(masks_for(s, format, area.left, area.top, area.right - area.left, area.bottom - area.top), solid(color));
  else
    rt->DrawText(s.c_str(), static_cast<UINT32>(s.size()), format, &area, solid(color));
}

void Direct2DPainter::text_line(const std::wstring& s, Font font, D2D1_POINT_2F at, float height, uint32_t color) {
  constexpr float room = 2000;
  IDWriteTextFormat* format = g_direct2d.format(font);
  if (!format) return;
  if (g_direct2d.glyph_text) {
    draw_masks(masks_for(s, format, at.x, at.y, room, height), solid(color));
    return;
  }
  IDWriteTextLayout* layout = nullptr;
  if (SUCCEEDED(g_direct2d.dw->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()), format, room, height, &layout))) {
    layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    rt->DrawTextLayout(at, layout, solid(color));
    layout->Release();
  }
}

HRESULT Direct2DPainter::draw(void (*scene)()) {
  if (masks.size() > 512) drop_masks();
  rt->BeginDraw();
  rt->SetTransform(D2D1::Matrix3x2F::Identity());
  scene();
  return rt->EndDraw();
}

bool Direct2DPainter::frame(void (*scene)()) {
  HRESULT result = draw(scene);
  if (FAILED(result) && result != D2DERR_RECREATE_TARGET && !g_direct2d.text_checked) {
    g_direct2d.text_checked = true;
    if (os_info().vista() && !g_direct2d.draws_text()) {
      g_direct2d.glyph_text = true;
      g_direct2d.dw->CreateRenderingParams(&g_direct2d.text_params);
      result = draw(scene);
    }
  }
  return result != D2DERR_RECREATE_TARGET;
}

std::unique_ptr<Painter> Direct2DDrawing::window(HWND hwnd, float dpi) {
  auto painter = std::make_unique<Direct2DPainter>();
  return painter->open(hwnd, dpi) ? std::move(painter) : nullptr;
}

std::unique_ptr<Painter> Direct2DDrawing::picture(UINT width, UINT height, float dpi) {
  auto painter = std::make_unique<Direct2DPainter>();
  return painter->open(width, height, dpi) ? std::move(painter) : nullptr;
}

}  // namespace

Drawing* direct2d_drawing() { return g_direct2d.start() ? &g_direct2d : nullptr; }

}  // namespace blox7
