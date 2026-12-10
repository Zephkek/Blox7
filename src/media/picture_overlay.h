#ifndef BLOX7_MEDIA_PICTURE_OVERLAY_H_
#define BLOX7_MEDIA_PICTURE_OVERLAY_H_

#include <cstdint>

#include "media/encoding.h"

namespace blox7::media {

struct OverlayImage {
  const std::uint8_t* rgba = nullptr;
  std::int32_t width = 0;
  std::int32_t height = 0;
};

struct OverlayPlace {
  double left = 0;
  double top = 0;
  double width = 0;
  double height = 0;
};

void BlendOverPicture(const OverlayImage& image, const OverlayPlace& place,
                      const PictureLayout& layout, std::uint8_t* picture);

}  // namespace blox7::media

#endif  // BLOX7_MEDIA_PICTURE_OVERLAY_H_
