#include "media/picture_overlay.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace blox7::media {
namespace {

constexpr float kRed = 0.2126f;
constexpr float kGreen = 0.7152f;
constexpr float kBlue = 0.0722f;

struct Sample {
  float alpha = 0.0f;
  float red = 0.0f;
  float green = 0.0f;
  float blue = 0.0f;

  void Add(const Sample& other) {
    alpha += other.alpha;
    red += other.red;
    green += other.green;
    blue += other.blue;
  }
  float Luminance() const { return kRed * red + kGreen * green + kBlue * blue; }
};

Sample At(const OverlayImage& image, const OverlayPlace& place, double x, double y) {
  const double u = (x - place.left) * image.width / place.width - 0.5;
  const double v = (y - place.top) * image.height / place.height - 0.5;
  const double first_u = std::floor(u);
  const double first_v = std::floor(v);
  const float across = static_cast<float>(u - first_u);
  const float down = static_cast<float>(v - first_v);
  Sample sample;
  for (int row = 0; row < 2; ++row) {
    for (int column = 0; column < 2; ++column) {
      const double source_x = first_u + column;
      const double source_y = first_v + row;
      if (source_x < 0 || source_y < 0 || source_x >= image.width || source_y >= image.height) {
        continue;
      }
      const float weight = (column != 0 ? across : 1.0f - across) * (row != 0 ? down : 1.0f - down);
      const std::uint8_t* pixel =
          image.rgba + (static_cast<std::size_t>(source_y) * static_cast<std::size_t>(image.width) +
                        static_cast<std::size_t>(source_x)) *
                           4;
      const float alpha = pixel[3] / 255.0f * weight;
      sample.alpha += alpha;
      sample.red += pixel[0] / 255.0f * alpha;
      sample.green += pixel[1] / 255.0f * alpha;
      sample.blue += pixel[2] / 255.0f * alpha;
    }
  }
  return sample;
}

std::uint8_t Mix(std::uint8_t below, float alpha, float above) {
  return static_cast<std::uint8_t>(std::clamp(below * (1.0f - alpha) + above + 0.5f, 0.0f, 255.0f));
}

}  // namespace

void BlendOverPicture(const OverlayImage& image, const OverlayPlace& place,
                      const PictureLayout& layout, std::uint8_t* picture) {
  if (image.rgba == nullptr || image.width <= 0 || image.height <= 0 || !(place.width > 0) ||
      !(place.height > 0) || picture == nullptr || layout.width <= 0 || layout.height <= 0) {
    return;
  }
  const double right_edge = std::min<double>(layout.width, std::ceil(place.left + place.width));
  const double bottom_edge = std::min<double>(layout.height, std::ceil(place.top + place.height));
  if (right_edge <= 0 || bottom_edge <= 0) {
    return;
  }
  const int first_column = static_cast<int>(std::max(0.0, std::floor(place.left))) / 2;
  const int first_row = static_cast<int>(std::max(0.0, std::floor(place.top))) / 2;
  const int columns = (static_cast<int>(right_edge) + 1) / 2;
  const int rows = (static_cast<int>(bottom_edge) + 1) / 2;
  std::uint8_t* const chroma = picture + layout.LumaSize();
  for (int row = first_row; row < rows; ++row) {
    for (int column = first_column; column < columns; ++column) {
      Sample block;
      for (int down = 0; down < 2; ++down) {
        for (int across = 0; across < 2; ++across) {
          const int x = column * 2 + across;
          const int y = row * 2 + down;
          const Sample sample = At(image, place, x + 0.5, y + 0.5);
          if (sample.alpha > 0.0f) {
            std::uint8_t& luma =
                picture[static_cast<std::size_t>(y) * static_cast<std::size_t>(layout.luma_stride) +
                        static_cast<std::size_t>(x)];
            luma = Mix(luma, sample.alpha, 255.0f * (16.0f / 255.0f * sample.alpha +
                                                     219.0f / 255.0f * sample.Luminance()));
          }
          block.Add(sample);
        }
      }
      if (!(block.alpha > 0.0f)) {
        continue;
      }
      const float alpha = block.alpha / 4.0f;
      const float luminance = block.Luminance() / 4.0f;
      const float blue = 128.0f * alpha + 224.0f * (block.blue / 4.0f - luminance) / 1.8556f;
      const float red = 128.0f * alpha + 224.0f * (block.red / 4.0f - luminance) / 1.5748f;
      const std::size_t line = static_cast<std::size_t>(row) * static_cast<std::size_t>(layout.chroma_stride);
      std::uint8_t* u = layout.interleaved ? chroma + line + static_cast<std::size_t>(column) * 2
                                           : chroma + line + static_cast<std::size_t>(column);
      std::uint8_t* v = layout.interleaved ? u + 1 : u + layout.ChromaSize();
      *u = Mix(*u, alpha, blue);
      *v = Mix(*v, alpha, red);
    }
  }
}

}  // namespace blox7::media
