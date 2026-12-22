#include "paint.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>
#include <vector>

#include "picture.h"

namespace blox7 {
namespace {

using Point = D2D1_POINT_2F;
using Loop = std::vector<Point>;
using Outline = std::vector<Loop>;

struct Face {
  const wchar_t* family;
  float points, line, baseline;
};

const Face& face_of(Font font) {
  static const Face text{L"Tahoma", 8, 15.96f, 12.95f}, heading{L"Tahoma", 12, 21.28f, 17.27f}, wrapped{L"Tahoma", 8, 15, 12},
      mono{L"Lucida Console", 7.5f, 14.05f, 11.04f};
  return font == Font::Instruction ? heading : font == Font::Paragraph ? wrapped : font == Font::Mono ? mono : text;
}

Point operator+(Point a, Point b) { return {a.x + b.x, a.y + b.y}; }
Point operator-(Point a, Point b) { return {a.x - b.x, a.y - b.y}; }
Point operator*(Point a, float by) { return {a.x * by, a.y * by}; }
float dot(Point a, Point b) { return a.x * b.x + a.y * b.y; }

void add_arc(Loop* loop, Point center, float rx, float ry, float from, float sweep, int pieces) {
  for (int i = 0; i <= pieces; ++i) {
    const float a = from + sweep * static_cast<float>(i) / static_cast<float>(pieces);
    loop->push_back({center.x + rx * std::cos(a), center.y + ry * std::sin(a)});
  }
}

constexpr float kQuarter = 1.57079633f;

Loop ellipse(Point center, float rx, float ry) {
  Loop loop;
  add_arc(&loop, center, rx, ry, 0, 4 * kQuarter, 48);
  return loop;
}

Loop round_rect(const D2D1_RECT_F& r, float radius) {
  if (radius <= 0) return {{r.left, r.top}, {r.right, r.top}, {r.right, r.bottom}, {r.left, r.bottom}};
  Loop loop;
  add_arc(&loop, {r.left + radius, r.top + radius}, radius, radius, 2 * kQuarter, kQuarter, 8);
  add_arc(&loop, {r.right - radius, r.top + radius}, radius, radius, 3 * kQuarter, kQuarter, 8);
  add_arc(&loop, {r.right - radius, r.bottom - radius}, radius, radius, 0, kQuarter, 8);
  add_arc(&loop, {r.left + radius, r.bottom - radius}, radius, radius, kQuarter, kQuarter, 8);
  return loop;
}

Loop backwards(Loop loop) {
  std::reverse(loop.begin(), loop.end());
  return loop;
}

D2D1_RECT_F grown(const D2D1_RECT_F& r, float by) { return D2D1::RectF(r.left - by, r.top - by, r.right + by, r.bottom + by); }

struct OutlineSink {
  Outline* outline;
  Point at{};
  void begin(Point p) {
    outline->push_back({p});
    at = p;
  }
  void bezier(Point a, Point b, Point to) {
    for (int i = 1; i <= 12; ++i) {
      const float t = static_cast<float>(i) / 12, u = 1 - t;
      outline->back().push_back(at * (u * u * u) + a * (3 * u * u * t) + b * (3 * u * t * t) + to * (t * t * t));
    }
    at = to;
  }
  void arc(Point to, float rx, float ry, float, bool large, bool sweep) {
    const Point half = (at - to) * 0.5f, middle = (at + to) * 0.5f;
    const float fit = std::sqrt(half.x * half.x / (rx * rx) + half.y * half.y / (ry * ry));
    if (fit > 1) {
      rx *= fit;
      ry *= fit;
    }
    const float along = rx * rx * half.y * half.y + ry * ry * half.x * half.x;
    const float away = std::sqrt(std::max(0.0f, (rx * rx * ry * ry - along) / along)) * (large == sweep ? -1.0f : 1.0f);
    const Point center{middle.x + away * rx * half.y / ry, middle.y - away * ry * half.x / rx};
    const float from = std::atan2((at.y - center.y) / ry, (at.x - center.x) / rx);
    float turn = std::atan2((to.y - center.y) / ry, (to.x - center.x) / rx) - from;
    if (sweep && turn < 0) turn += 4 * kQuarter;
    if (!sweep && turn > 0) turn -= 4 * kQuarter;
    add_arc(&outline->back(), center, rx, ry, from, turn, 12);
    at = to;
  }
  void close() {}
};

Outline logo_pane(float sx, float sy) {
  constexpr float half = kLogoHalf, edge = kLogoGap / 2, counter = kLogoCounter, corner = kLogoCorner;
  Loop loop{{half - corner, half}, {edge, half}, {edge, counter}, {counter, counter}, {counter, edge}, {half, edge}};
  add_arc(&loop, {half - corner, half - corner}, corner, corner, 0, kQuarter, 8);
  for (Point& p : loop) p = {p.x * sx, p.y * sy};
  return {loop};
}

const Outline& outline_of(Shape shape) {
  static const std::array<Outline, 5> outlines = [] {
    std::array<Outline, 5> made{logo_pane(-1, -1), logo_pane(1, -1), logo_pane(-1, 1), logo_pane(1, 1), {}};
    OutlineSink sink{&made[static_cast<size_t>(Shape::Discord)]};
    read_svg_path(kDiscordMark, sink);
    return made;
  }();
  return outlines[static_cast<size_t>(shape)];
}

class Coverage {
 public:
  explicit Coverage(const Outline& outline) {
    float x1 = 1e9f, y1 = 1e9f, x2 = -1e9f, y2 = -1e9f;
    for (const Loop& loop : outline)
      for (const Point p : loop) {
        x1 = std::min(x1, p.x);
        y1 = std::min(y1, p.y);
        x2 = std::max(x2, p.x);
        y2 = std::max(y2, p.y);
      }
    if (x1 > x2) return;
    left = static_cast<int>(std::floor(x1));
    top = static_cast<int>(std::floor(y1));
    width = static_cast<int>(std::ceil(x2)) - left + 2;
    height = static_cast<int>(std::ceil(y2)) - top;
    cells.assign(static_cast<size_t>(width) * static_cast<size_t>(std::max(height, 0)), 0);
    const Point origin{static_cast<float>(left), static_cast<float>(top)};
    for (const Loop& loop : outline)
      for (size_t i = 0; i < loop.size(); ++i) edge(loop[i] - origin, loop[(i + 1) % loop.size()] - origin);
  }

  int left = 0, top = 0, width = 0, height = 0;
  std::vector<float> cells;

 private:
  void edge(Point a, Point b) {
    if (a.y == b.y) return;
    const float way = a.y < b.y ? 1.0f : -1.0f;
    if (way < 0) std::swap(a, b);
    const float slope = (b.x - a.x) / (b.y - a.y);
    for (int row = static_cast<int>(a.y); static_cast<float>(row) < b.y && row < height; ++row) {
      const float from = std::max(a.y, static_cast<float>(row)), to = std::min(b.y, static_cast<float>(row + 1));
      const float x = a.x + (from - a.y) * slope, end = a.x + (to - a.y) * slope;
      const float low = std::min(x, end), high = std::max(x, end), tall = (to - from) * way;
      float* line = &cells[static_cast<size_t>(row) * static_cast<size_t>(width)];
      int cell = static_cast<int>(low);
      do {
        const float cell_from = std::max(low, static_cast<float>(cell)), cell_to = std::min(high, static_cast<float>(cell + 1));
        const float part = high > low ? tall * (cell_to - cell_from) / (high - low) : tall;
        const float inside = (cell_from + cell_to) / 2 - static_cast<float>(cell);
        line[cell] += part * (1 - inside);
        line[cell + 1] += part * inside;
      } while (static_cast<float>(++cell) < high);
    }
  }
};

struct Tone {
  float r = 0, g = 0, b = 0, a = 0;
};

Tone tone_of(uint32_t color, float alpha) {
  return {static_cast<float>((color >> 16) & 0xFF), static_cast<float>((color >> 8) & 0xFF), static_cast<float>(color & 0xFF), alpha};
}

class Shade {
 public:
  Shade(const Ink& ink, const D2D1_MATRIX_3X2_F& to_pixels) : ink_(ink) {
    if (!ink.count) return;
    const Point from = D2D1::Matrix3x2F::ReinterpretBaseType(&to_pixels)->TransformPoint(ink.from);
    const Point way = D2D1::Matrix3x2F::ReinterpretBaseType(&to_pixels)->TransformPoint(ink.to) - from;
    const float length = dot(way, way);
    step_ = length > 0 ? way * (1 / length) : Point{0, 0};
    start_ = -dot(from, step_);
  }
  bool by_row() const { return !ink_.count || std::fabs(step_.x) < 1e-6f; }
  Tone at(int x, int y) const {
    if (!ink_.count) return tone_of(ink_.color, ink_.alpha);
    const float t = (static_cast<float>(x) + 0.5f) * step_.x + (static_cast<float>(y) + 0.5f) * step_.y + start_;
    size_t next = 0;
    while (next < ink_.count && ink_.stops[next].at <= t) ++next;
    const Stop& before = ink_.stops[next ? next - 1 : 0];
    const Stop& after = ink_.stops[std::min(next, ink_.count - 1)];
    const Tone a = tone_of(before.color, before.alpha), b = tone_of(after.color, after.alpha);
    const float k = after.at > before.at ? std::clamp((t - before.at) / (after.at - before.at), 0.0f, 1.0f) : 0;
    return {a.r + (b.r - a.r) * k, a.g + (b.g - a.g) * k, a.b + (b.b - a.b) * k, (a.a + (b.a - a.a) * k) * ink_.alpha};
  }

 private:
  const Ink& ink_;
  Point step_{};
  float start_ = 0;
};

void blend(uint32_t* pixel, const Tone& tone, float cover) {
  const float a = tone.a * cover;
  const auto mixed = [&](int shift, float to) {
    const float was = static_cast<float>((*pixel >> shift) & 0xFF);
    return static_cast<uint32_t>(was + (to - was) * a + 0.5f) << shift;
  };
  *pixel = mixed(16, tone.r) | mixed(8, tone.g) | mixed(0, tone.b);
}

class GdiFonts {
 public:
  ~GdiFonts() {
    for (const auto& entry : fonts_) DeleteObject(entry.second);
  }
  HFONT get(Font font, float dpi) {
    const Face& face = face_of(font);
    HFONT& made = fonts_[{&face, static_cast<int>(dpi)}];
    if (!made)
      made = CreateFontW(-static_cast<int>(std::lround(face.points * dpi / 72)), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                         OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY, DEFAULT_PITCH | FF_DONTCARE, face.family);
    return made;
  }

 private:
  std::map<std::pair<const Face*, int>, HFONT> fonts_;
};

int run_width(HDC dc, const wchar_t* text, size_t length) {
  SIZE size{};
  GetTextExtentPoint32W(dc, text, static_cast<int>(length), &size);
  return size.cx;
}

std::vector<std::wstring> wrapped(HDC dc, const std::wstring& s, int room) {
  std::vector<std::wstring> lines;
  size_t at = 0;
  while (at < s.size()) {
    int fits = 0;
    SIZE size{};
    const size_t left = s.size() - at;
    GetTextExtentExPointW(dc, s.c_str() + at, static_cast<int>(left), room, &fits, nullptr, &size);
    size_t end = at + static_cast<size_t>(std::max(fits, 1));
    if (end < s.size() && s[end] != L' ') {
      const size_t space = s.rfind(L' ', end);
      if (space != std::wstring::npos && space > at) end = space;
    }
    lines.push_back(s.substr(at, end - at));
    while (end < s.size() && s[end] == L' ') ++end;
    at = end;
  }
  if (lines.empty()) lines.emplace_back();
  return lines;
}

class GdiDrawing final : public Drawing {
 public:
  std::unique_ptr<Painter> window(HWND hwnd, float dpi) override;
  std::unique_ptr<Painter> picture(UINT width, UINT height, float dpi) override;
  void measure_at(float dpi) override { dpi_ = dpi; }
  float text_width(const std::wstring& s, Font font) override {
    SelectObject(screen(), fonts.get(font, dpi_));
    return static_cast<float>(run_width(screen(), s.c_str(), s.size())) * 96 / dpi_;
  }
  size_t text_lines(const std::wstring& s, Font font, float width) override {
    SelectObject(screen(), fonts.get(font, dpi_));
    return wrapped(screen(), s, static_cast<int>(width * dpi_ / 96)).size();
  }

  GdiFonts fonts;

 private:
  static HDC screen() {
    static const HDC dc = CreateCompatibleDC(nullptr);
    return dc;
  }
  float dpi_ = static_cast<float>(GetDeviceCaps(screen(), LOGPIXELSX));
};

GdiDrawing& gdi() {
  static GdiDrawing drawing;
  return drawing;
}

class GdiPainter final : public Painter {
 public:
  GdiPainter(HWND hwnd, UINT width, UINT height, float dpi) : hwnd_(hwnd), dpi_(dpi) { resize(width, height); }
  ~GdiPainter() override { drop(); }

  bool frame(void (*scene)()) override {
    if (!pixels_) return false;
    clips_.assign(1, D2D1::RectF(0, 0, static_cast<float>(width_), static_cast<float>(height_)));
    set_transform(D2D1::Matrix3x2F::Identity());
    scene();
    if (HDC to = hwnd_ ? GetDC(hwnd_) : nullptr) {
      SelectClipRgn(dc_, nullptr);
      BitBlt(to, 0, 0, width_, height_, dc_, 0, 0, SRCCOPY);
      ReleaseDC(hwnd_, to);
    }
    return true;
  }
  void resize(UINT width, UINT height) override;
  void set_dpi(float dpi) override { dpi_ = dpi; }
  bool save(const std::wstring& file) override {
    GdiFlush();
    return pixels_ && write_png(file, pixels_, width_, height_, false);
  }

  void fill_rect(const D2D1_RECT_F& r, const Ink& ink) override;
  void fill_round(const D2D1_RECT_F& r, float radius, const Ink& ink) override { fill({round_rect(r, radius)}, ink); }
  void fill_ellipse(Point center, float rx, float ry, const Ink& ink) override { fill({ellipse(center, rx, ry)}, ink); }
  void fill_path(Points points, const Ink& ink) override { fill({Loop(points)}, ink); }
  void fill_shape(Shape shape, const Ink& ink) override { fill(outline_of(shape), ink); }
  void stroke_rect(const D2D1_RECT_F& r, const Ink& ink) override {
    fill({round_rect(grown(r, 0.5f), 0), backwards(round_rect(grown(r, -0.5f), 0))}, ink);
  }
  void stroke_round(const D2D1_RECT_F& r, float radius, const Ink& ink) override {
    fill({round_rect(grown(r, 0.5f), radius + 0.5f), backwards(round_rect(grown(r, -0.5f), radius - 0.5f))}, ink);
  }
  void stroke_ellipse(Point center, float radius, const Ink& ink) override {
    fill({ellipse(center, radius + 0.5f, radius + 0.5f), backwards(ellipse(center, radius - 0.5f, radius - 0.5f))}, ink);
  }
  void stroke_path(Points points, const Ink& ink, float width, bool closed) override { stroke({Loop(points)}, ink, width, closed); }
  void stroke_shape(Shape shape, const Ink& ink, float width) override { stroke(outline_of(shape), ink, width, true); }
  void line(Point from, Point to, const Ink& ink) override {
    const bool level = from.y == to.y;
    fill_rect(level ? D2D1::RectF(from.x, from.y - 0.5f, to.x, from.y + 0.5f) : D2D1::RectF(from.x - 0.5f, from.y, from.x + 0.5f, to.y), ink);
  }
  void text(const std::wstring& s, Font font, const D2D1_RECT_F& area, uint32_t color) override;
  void text_line(const std::wstring& s, Font font, Point at, float height, uint32_t color) override {
    text(s, font, D2D1::RectF(at.x, at.y, at.x + 2000, at.y + height), color);
  }

  void clip(const D2D1_RECT_F& r, bool smooth) override {
    const float scale = dpi_ / 96;
    const auto edge = [&](float v) { return smooth ? v * scale : std::ceil(v * scale - 0.5f); };
    const D2D1_RECT_F& now = clips_.back();
    clips_.push_back(D2D1::RectF(std::max(now.left, edge(r.left)), std::max(now.top, edge(r.top)), std::min(now.right, edge(r.right)),
                                 std::min(now.bottom, edge(r.bottom))));
  }
  void unclip() override { clips_.pop_back(); }
  D2D1_MATRIX_3X2_F transform() override { return transform_; }
  void set_transform(const D2D1_MATRIX_3X2_F& m) override {
    transform_ = m;
    to_pixels_ = m * D2D1::Matrix3x2F::Scale(dpi_ / 96, dpi_ / 96);
  }

 private:
  Point pixel(Point p) const { return D2D1::Matrix3x2F::ReinterpretBaseType(&to_pixels_)->TransformPoint(p); }
  RECT clip_pixels() const {
    const D2D1_RECT_F& now = clips_.back();
    const auto edge = [](float v) { return static_cast<LONG>(std::ceil(v - 0.5f)); };
    return {edge(now.left), edge(now.top), edge(now.right), edge(now.bottom)};
  }
  uint32_t* row(int y) const { return pixels_ + static_cast<size_t>(y) * static_cast<size_t>(width_); }
  void ready() {
    if (text_waits_) GdiFlush();
    text_waits_ = false;
  }
  void fill(const Outline& outline, const Ink& ink);
  void stroke(const Outline& outline, const Ink& ink, float width, bool closed);
  template <class Cover>
  void paint(RECT area, const Ink& ink, Cover cover);
  void drop();

  HWND hwnd_;
  float dpi_;
  int width_ = 0, height_ = 0;
  HDC dc_ = nullptr;
  HBITMAP bitmap_ = nullptr;
  HGDIOBJ before_ = nullptr;
  uint32_t* pixels_ = nullptr;
  bool text_waits_ = false;
  std::vector<D2D1_RECT_F> clips_;
  D2D1_MATRIX_3X2_F transform_{}, to_pixels_{};
};

void GdiPainter::drop() {
  if (dc_) SelectObject(dc_, before_);
  if (bitmap_) DeleteObject(bitmap_);
  if (dc_) DeleteDC(dc_);
  dc_ = nullptr;
  bitmap_ = nullptr;
  pixels_ = nullptr;
}

void GdiPainter::resize(UINT width, UINT height) {
  if (pixels_ && width_ == static_cast<int>(width) && height_ == static_cast<int>(height)) return;
  drop();
  width_ = static_cast<int>(width);
  height_ = static_cast<int>(height);
  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof info.bmiHeader;
  info.bmiHeader.biWidth = width_;
  info.bmiHeader.biHeight = -height_;
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  void* bits = nullptr;
  dc_ = CreateCompatibleDC(nullptr);
  bitmap_ = dc_ && width && height ? CreateDIBSection(dc_, &info, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
  if (!bitmap_) return;
  before_ = SelectObject(dc_, bitmap_);
  SetBkMode(dc_, TRANSPARENT);
  SetTextAlign(dc_, TA_BASELINE | TA_LEFT);
  pixels_ = static_cast<uint32_t*>(bits);
}

template <class Cover>
void GdiPainter::paint(RECT area, const Ink& ink, Cover cover) {
  const RECT bounds = clip_pixels();
  if (!IntersectRect(&area, &area, &bounds)) return;
  ready();
  const Shade shade(ink, to_pixels_);
  const bool by_row = shade.by_row();
  for (int y = area.top; y < area.bottom; ++y) {
    uint32_t* const line = row(y);
    Tone tone = shade.at(area.left, y);
    for (int x = area.left; x < area.right; ++x) {
      const float part = cover(x, y);
      if (part <= 0) continue;
      if (!by_row) tone = shade.at(x, y);
      blend(line + x, tone, std::min(part, 1.0f));
    }
  }
}

void GdiPainter::fill_rect(const D2D1_RECT_F& r, const Ink& ink) {
  if (to_pixels_._12 != 0 || to_pixels_._21 != 0) {
    fill({round_rect(r, 0)}, ink);
    return;
  }
  const Point from = pixel({r.left, r.top}), to = pixel({r.right, r.bottom});
  const D2D1_RECT_F& now = clips_.back();
  const float x1 = std::max(from.x, now.left), y1 = std::max(from.y, now.top), x2 = std::min(to.x, now.right), y2 = std::min(to.y, now.bottom);
  if (x1 >= x2 || y1 >= y2) return;
  ready();
  const Shade shade(ink, to_pixels_);
  const bool by_row = shade.by_row();
  const auto shared = [](int cell, float low, float high) {
    return std::min(high, static_cast<float>(cell + 1)) - std::max(low, static_cast<float>(cell));
  };
  const int first = static_cast<int>(x1), last = std::min(width_, static_cast<int>(std::ceil(x2)));
  const int full_from = static_cast<int>(std::ceil(x1)), full_to = std::max(full_from, static_cast<int>(x2));
  for (int y = static_cast<int>(y1); y < std::min(height_, static_cast<int>(std::ceil(y2))); ++y) {
    const float tall = shared(y, y1, y2);
    uint32_t* const line = row(y);
    Tone tone = shade.at(first, y);
    int x = first;
    if (by_row && tall >= 1 && tone.a >= 1 && full_to <= last) {
      for (; x < full_from; ++x) blend(line + x, tone, shared(x, x1, x2));
      const uint32_t whole = static_cast<uint32_t>(tone.r + 0.5f) << 16 | static_cast<uint32_t>(tone.g + 0.5f) << 8 | static_cast<uint32_t>(tone.b + 0.5f);
      for (; x < full_to; ++x) line[x] = whole;
    }
    for (; x < last; ++x) {
      if (!by_row) tone = shade.at(x, y);
      blend(line + x, tone, tall * shared(x, x1, x2));
    }
  }
}

void GdiPainter::fill(const Outline& outline, const Ink& ink) {
  Outline moved = outline;
  for (Loop& loop : moved)
    for (Point& p : loop) p = pixel(p);
  const Coverage coverage(moved);
  float sum = 0;
  int last_y = coverage.top - 1, next_x = 0;
  paint({coverage.left, coverage.top, coverage.left + coverage.width, coverage.top + coverage.height}, ink, [&](int x, int y) {
    const float* line = &coverage.cells[static_cast<size_t>(y - coverage.top) * static_cast<size_t>(coverage.width)];
    if (y != last_y) {
      last_y = y;
      next_x = coverage.left;
      sum = 0;
    }
    for (; next_x <= x; ++next_x) sum += line[next_x - coverage.left];
    const float part = std::fabs(sum);
    return part < 1.0f / 512 ? 0.0f : part;
  });
}

void GdiPainter::stroke(const Outline& outline, const Ink& ink, float width, bool closed) {
  const float scale = std::sqrt(std::fabs(to_pixels_._11 * to_pixels_._22 - to_pixels_._12 * to_pixels_._21));
  const float reach = width * scale / 2 + 0.5f;
  struct Piece {
    Point from, way;
    float length;
  };
  std::vector<Piece> pieces;
  float x1 = 1e9f, y1 = 1e9f, x2 = -1e9f, y2 = -1e9f;
  for (const Loop& loop : outline)
    for (size_t i = 0; i + (closed ? 0 : 1) < loop.size(); ++i) {
      const Point a = pixel(loop[i]), b = pixel(loop[(i + 1) % loop.size()]);
      pieces.push_back({a, b - a, dot(b - a, b - a)});
      x1 = std::min({x1, a.x, b.x});
      y1 = std::min({y1, a.y, b.y});
      x2 = std::max({x2, a.x, b.x});
      y2 = std::max({y2, a.y, b.y});
    }
  if (pieces.empty()) return;
  paint({static_cast<LONG>(std::floor(x1 - reach)), static_cast<LONG>(std::floor(y1 - reach)), static_cast<LONG>(std::ceil(x2 + reach)),
         static_cast<LONG>(std::ceil(y2 + reach))},
        ink, [&](int x, int y) {
          const Point p{static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f};
          float nearest = 1e9f;
          for (const Piece& piece : pieces) {
            const float t = piece.length > 0 ? std::clamp(dot(p - piece.from, piece.way) / piece.length, 0.0f, 1.0f) : 0;
            const Point off = p - piece.from - piece.way * t;
            nearest = std::min(nearest, dot(off, off));
          }
          return reach - std::sqrt(nearest);
        });
}

void GdiPainter::text(const std::wstring& s, Font font, const D2D1_RECT_F& area, uint32_t color) {
  const float scale = dpi_ / 96;
  const Face& face = face_of(font);
  SelectObject(dc_, gdi().fonts.get(font, dpi_));
  SetTextColor(dc_, RGB(color >> 16 & 0xFF, color >> 8 & 0xFF, color & 0xFF));
  const RECT bounds = clip_pixels();
  SelectClipRgn(dc_, nullptr);
  IntersectClipRect(dc_, bounds.left, bounds.top, bounds.right, bounds.bottom);
  const bool middle = font == Font::Centered || font == Font::Field;
  const float top = middle ? area.top + (area.bottom - area.top - face.line) / 2 : area.top;
  const auto put = [&](const std::wstring& line, int index) {
    const int y = static_cast<int>(std::lround((top + face.baseline + face.line * static_cast<float>(index)) * scale));
    float x = area.left * scale;
    if (font == Font::Centered) x += ((area.right - area.left) * scale - static_cast<float>(run_width(dc_, line.c_str(), line.size()))) / 2;
    ExtTextOutW(dc_, static_cast<int>(std::lround(x)), y, 0, nullptr, line.c_str(), static_cast<UINT>(line.size()), nullptr);
  };
  if (font == Font::Paragraph) {
    int index = 0;
    for (const std::wstring& line : wrapped(dc_, s, static_cast<int>((area.right - area.left) * scale))) put(line, index++);
  } else {
    put(s, 0);
  }
  text_waits_ = true;
}

std::unique_ptr<Painter> GdiDrawing::window(HWND hwnd, float dpi) {
  RECT client;
  GetClientRect(hwnd, &client);
  return std::make_unique<GdiPainter>(hwnd, static_cast<UINT>(client.right), static_cast<UINT>(client.bottom), dpi);
}

std::unique_ptr<Painter> GdiDrawing::picture(UINT width, UINT height, float dpi) {
  return std::make_unique<GdiPainter>(nullptr, width, height, dpi);
}

}  // namespace

Drawing* gdi_drawing() { return &gdi(); }

}  // namespace blox7
