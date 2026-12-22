#pragma once

#include <d2d1.h>

#include <array>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <memory>
#include <string>

namespace blox7 {

struct Stop {
  float at;
  uint32_t color;
  float alpha = 1;
};

struct Ink {
  uint32_t color = 0;
  float alpha = 1;
  std::array<Stop, 8> stops{};
  size_t count = 0;
  D2D1_POINT_2F from{}, to{};
};

enum class Font { Body, Centered, Field, Instruction, Paragraph, Mono };
enum class Shape { LogoTopLeft, LogoTopRight, LogoBottomLeft, LogoBottomRight, Discord };

using Points = std::initializer_list<D2D1_POINT_2F>;

class Painter {
 public:
  virtual ~Painter() = default;
  virtual bool frame(void (*scene)()) = 0;
  virtual void resize(UINT width, UINT height) = 0;
  virtual void set_dpi(float dpi) = 0;
  virtual bool save(const std::wstring& file) = 0;

  virtual void fill_rect(const D2D1_RECT_F& r, const Ink& ink) = 0;
  virtual void fill_round(const D2D1_RECT_F& r, float radius, const Ink& ink) = 0;
  virtual void fill_ellipse(D2D1_POINT_2F center, float rx, float ry, const Ink& ink) = 0;
  virtual void fill_path(Points points, const Ink& ink) = 0;
  virtual void fill_shape(Shape shape, const Ink& ink) = 0;
  virtual void stroke_rect(const D2D1_RECT_F& r, const Ink& ink) = 0;
  virtual void stroke_round(const D2D1_RECT_F& r, float radius, const Ink& ink) = 0;
  virtual void stroke_ellipse(D2D1_POINT_2F center, float radius, const Ink& ink) = 0;
  virtual void stroke_path(Points points, const Ink& ink, float width, bool closed) = 0;
  virtual void stroke_shape(Shape shape, const Ink& ink, float width) = 0;
  virtual void line(D2D1_POINT_2F from, D2D1_POINT_2F to, const Ink& ink) = 0;
  virtual void text(const std::wstring& s, Font font, const D2D1_RECT_F& area, uint32_t color) = 0;
  virtual void text_line(const std::wstring& s, Font font, D2D1_POINT_2F at, float height, uint32_t color) = 0;

  virtual void clip(const D2D1_RECT_F& r, bool smooth) = 0;
  virtual void unclip() = 0;
  virtual D2D1_MATRIX_3X2_F transform() = 0;
  virtual void set_transform(const D2D1_MATRIX_3X2_F& m) = 0;
};

class Drawing {
 public:
  virtual std::unique_ptr<Painter> window(HWND hwnd, float dpi) = 0;
  virtual std::unique_ptr<Painter> picture(UINT width, UINT height, float dpi) = 0;
  virtual void measure_at(float dpi) = 0;
  virtual float text_width(const std::wstring& s, Font font) = 0;
  virtual size_t text_lines(const std::wstring& s, Font font, float width) = 0;

 protected:
  ~Drawing() = default;
};

Drawing* direct2d_drawing();
Drawing* gdi_drawing();

inline constexpr float kLogoHalf = 50, kLogoGap = 3.4f, kLogoCounter = 14, kLogoCorner = 7;
inline constexpr char kDiscordMark[] =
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

template <class Sink>
void read_svg_path(const char* d, Sink& sink) {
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
  D2D1_POINT_2F at = D2D1::Point2F(0, 0), start = at;
  char op = 0;
  for (skip(); *d; skip()) {
    if ((*d | 32) >= 'a' && (*d | 32) <= 'z') op = *d++;
    const auto to = [&, rel = op >= 'a'](float x, float y) { return rel ? D2D1::Point2F(at.x + x, at.y + y) : D2D1::Point2F(x, y); };
    switch (op | 32) {
      case 'm': {
        const float x = number(), y = number();
        at = start = to(x, y);
        sink.begin(at);
        break;
      }
      case 'c': {
        const float x1 = number(), y1 = number(), x2 = number(), y2 = number(), x = number(), y = number();
        const D2D1_POINT_2F end = to(x, y);
        sink.bezier(to(x1, y1), to(x2, y2), end);
        at = end;
        break;
      }
      case 'a': {
        const float rx = number(), ry = number(), angle = number();
        const bool large = flag(), sweep = flag();
        const float x = number(), y = number();
        at = to(x, y);
        sink.arc(at, rx, ry, angle, large, sweep);
        break;
      }
      case 'z':
        sink.close();
        at = start;
        break;
      default: d = "";
    }
  }
}

}  // namespace blox7
