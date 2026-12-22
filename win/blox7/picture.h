#pragma once

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace blox7 {

struct Picture {
  int width = 0, height = 0;
  bool png = false;
  std::vector<uint32_t> pixels;
};

bool read_picture(const std::wstring& file, Picture* picture);
Picture scaled(const Picture& from, int width, int height);
bool write_png(const std::wstring& file, const uint32_t* pixels, int width, int height, bool see_through);

}  // namespace blox7
