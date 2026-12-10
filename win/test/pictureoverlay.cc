#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "media/encoding.h"
#include "media/picture_overlay.h"

namespace {

using blox7::media::BlendOverPicture;
using blox7::media::OverlayImage;
using blox7::media::OverlayPlace;
using blox7::media::PictureLayout;

constexpr std::uint8_t kCanary = 0xA5;
constexpr std::size_t kSpare = 64;

int g_failures = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

struct Picture {
  PictureLayout layout;
  std::vector<std::uint8_t> bytes;

  Picture(PictureLayout l, std::uint8_t luma, std::uint8_t u, std::uint8_t v) : layout(l) {
    bytes.assign(layout.Size() + kSpare, kCanary);
    for (std::size_t i = 0; i < layout.LumaSize(); ++i) bytes[i] = luma;
    for (std::size_t i = 0; i < layout.ChromaSize() * (layout.interleaved ? 1 : 2); ++i) {
      const bool second = layout.interleaved ? (i % 2 != 0) : i >= layout.ChromaSize();
      bytes[layout.LumaSize() + i] = second ? v : u;
    }
  }
  int Y(int x, int y) const { return bytes[static_cast<std::size_t>(y) * layout.luma_stride + x]; }
  int U(int x, int y) const {
    const std::size_t line = layout.LumaSize() + static_cast<std::size_t>(y / 2) * layout.chroma_stride;
    return layout.interleaved ? bytes[line + (x / 2) * 2] : bytes[line + x / 2];
  }
  int V(int x, int y) const {
    const std::size_t line = layout.LumaSize() + static_cast<std::size_t>(y / 2) * layout.chroma_stride;
    return layout.interleaved ? bytes[line + (x / 2) * 2 + 1] : bytes[layout.ChromaSize() + line + x / 2];
  }
  bool SpareUntouched() const {
    for (std::size_t i = layout.Size(); i < bytes.size(); ++i) {
      if (bytes[i] != kCanary) return false;
    }
    return true;
  }
};

std::vector<std::uint8_t> Solid(int width, int height, std::uint8_t r, std::uint8_t g, std::uint8_t b,
                                std::uint8_t a) {
  std::vector<std::uint8_t> rgba(static_cast<std::size_t>(width) * height * 4);
  for (std::size_t i = 0; i < rgba.size(); i += 4) {
    rgba[i] = r;
    rgba[i + 1] = g;
    rgba[i + 2] = b;
    rgba[i + 3] = a;
  }
  return rgba;
}

int Luma(double r, double g, double b) {
  return static_cast<int>(std::lround(16.0 + 219.0 * (0.2126 * r + 0.7152 * g + 0.0722 * b)));
}

int Cb(double r, double g, double b) {
  return static_cast<int>(std::lround(128.0 + 224.0 * (b - (0.2126 * r + 0.7152 * g + 0.0722 * b)) / 1.8556));
}

int Cr(double r, double g, double b) {
  return static_cast<int>(std::lround(128.0 + 224.0 * (r - (0.2126 * r + 0.7152 * g + 0.0722 * b)) / 1.5748));
}

bool Near(int got, int want) { return std::abs(got - want) <= 1; }

void Colours(bool interleaved) {
  const std::string kind = interleaved ? "nv12" : "i420";
  const PictureLayout layout =
      interleaved ? PictureLayout::InterleavedFor(64, 32) : PictureLayout::For(64, 32);
  {
    Picture picture(layout, 100, 120, 140);
    const std::vector<std::uint8_t> white = Solid(8, 4, 255, 255, 255, 255);
    BlendOverPicture({white.data(), 8, 4}, {10, 6, 16, 8}, layout, picture.bytes.data());
    Expect(picture.Y(14, 8) == 235 && picture.U(14, 8) == 128 && picture.V(14, 8) == 128,
           kind + ": opaque white inside is white: " + std::to_string(picture.Y(14, 8)) + " " +
               std::to_string(picture.U(14, 8)) + " " + std::to_string(picture.V(14, 8)));
    Expect(picture.Y(2, 2) == 100 && picture.U(2, 2) == 120 && picture.V(2, 2) == 140 && picture.Y(30, 20) == 100 &&
               picture.U(40, 20) == 120,
           kind + ": outside the box nothing changes");
    Expect(picture.SpareUntouched(), kind + ": nothing written past the picture");
  }
  {
    Picture picture(layout, 100, 128, 128);
    const std::vector<std::uint8_t> red = Solid(8, 4, 255, 0, 0, 255);
    BlendOverPicture({red.data(), 8, 4}, {8, 8, 16, 8}, layout, picture.bytes.data());
    Expect(Near(picture.Y(12, 10), Luma(1, 0, 0)) && Near(picture.U(12, 10), Cb(1, 0, 0)) &&
               Near(picture.V(12, 10), Cr(1, 0, 0)),
           kind + ": opaque red matches the gpu converter's bt.709: " + std::to_string(picture.Y(12, 10)) + " " +
               std::to_string(picture.U(12, 10)) + " " + std::to_string(picture.V(12, 10)));
  }
  {
    Picture picture(layout, 100, 128, 128);
    const std::vector<std::uint8_t> half = Solid(8, 4, 255, 255, 255, 128);
    BlendOverPicture({half.data(), 8, 4}, {8, 8, 16, 8}, layout, picture.bytes.data());
    const int want = static_cast<int>(std::lround(100 * (1 - 128 / 255.0) + 235 * (128 / 255.0)));
    Expect(Near(picture.Y(12, 10), want), kind + ": half transparent white is half way: " +
                                              std::to_string(picture.Y(12, 10)) + " for " + std::to_string(want));
  }
  {
    Picture picture(layout, 100, 120, 140);
    const Picture before = picture;
    const std::vector<std::uint8_t> clear = Solid(8, 4, 255, 255, 255, 0);
    BlendOverPicture({clear.data(), 8, 4}, {8, 8, 16, 8}, layout, picture.bytes.data());
    Expect(picture.bytes == before.bytes, kind + ": a clear image changes nothing");
  }
  {
    Picture picture(layout, 100, 120, 140);
    const std::vector<std::uint8_t> white = Solid(8, 4, 255, 255, 255, 255);
    BlendOverPicture({white.data(), 8, 4}, {52, 26, 24, 12}, layout, picture.bytes.data());
    BlendOverPicture({white.data(), 8, 4}, {-9, -5, 16, 8}, layout, picture.bytes.data());
    Expect(picture.Y(63, 31) == 235 && picture.Y(55, 29) == 235 && picture.Y(0, 0) == 235 && picture.Y(5, 1) == 235,
           kind + ": boxes over the edges are drawn up to the edge");
    Expect(picture.SpareUntouched(), kind + ": boxes over the edges write nothing past the picture");
    Picture other(layout, 100, 120, 140);
    BlendOverPicture({white.data(), 8, 4}, {64, 0, 16, 8}, layout, other.bytes.data());
    BlendOverPicture({white.data(), 8, 4}, {0, -40, 16, 8}, layout, other.bytes.data());
    Expect(other.bytes == Picture(layout, 100, 120, 140).bytes, kind + ": boxes outside the picture change nothing");
  }
  {
    Picture picture(layout, 100, 120, 140);
    const Picture before = picture;
    const std::vector<std::uint8_t> white = Solid(8, 4, 255, 255, 255, 255);
    BlendOverPicture({nullptr, 8, 4}, {8, 8, 16, 8}, layout, picture.bytes.data());
    BlendOverPicture({white.data(), 0, 4}, {8, 8, 16, 8}, layout, picture.bytes.data());
    BlendOverPicture({white.data(), 8, 4}, {8, 8, 0, 8}, layout, picture.bytes.data());
    BlendOverPicture({white.data(), 8, 4}, {8, 8, NAN, 8}, layout, picture.bytes.data());
    Expect(picture.bytes == before.bytes, kind + ": empty images and boxes change nothing");
  }
}

void Scaling() {
  const PictureLayout layout = PictureLayout::For(64, 32);
  Picture picture(layout, 16, 128, 128);
  std::vector<std::uint8_t> stripes(16 * 4 * 4, 0);
  for (int y = 0; y < 4; ++y) {
    for (int x = 0; x < 16; ++x) {
      std::uint8_t* p = &stripes[(static_cast<std::size_t>(y) * 16 + x) * 4];
      p[0] = p[1] = p[2] = 255;
      p[3] = x < 8 ? 255 : 0;
    }
  }
  BlendOverPicture({stripes.data(), 16, 4}, {0, 0, 32, 8}, layout, picture.bytes.data());
  Expect(picture.Y(4, 4) == 235 && picture.Y(26, 4) == 16 && picture.Y(15, 4) > 16 && picture.Y(15, 4) < 235 + 1,
         "a raster shown at twice its size keeps its opaque half opaque and its clear half clear");
  Picture small(layout, 16, 128, 128);
  BlendOverPicture({stripes.data(), 16, 4}, {0, 0, 8, 2}, layout, small.bytes.data());
  Expect(small.Y(1, 0) == 235 && small.Y(6, 0) == 16 && small.Y(10, 0) == 16,
         "a raster shown at half its size lands in its smaller box");
}

}  // namespace

int main() {
  Colours(false);
  Colours(true);
  Scaling();
  std::printf("%s\n", g_failures == 0 ? "all passed" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
