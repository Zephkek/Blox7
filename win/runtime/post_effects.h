#ifndef BLOX7_WIN_RUNTIME_POST_EFFECTS_H_
#define BLOX7_WIN_RUNTIME_POST_EFFECTS_H_

#include <sys/stat.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <string>

namespace blox7 {
namespace graphics {

struct Effects {
  float sharpen = 0, vibrance = 0, contrast = 1, brightness = 0;
  bool fxaa = false;
  bool on() const {
    return sharpen > 0 || vibrance != 0 || contrast != 1 || brightness != 0 || fxaa;
  }
};

inline Effects ReadEffects() {
  Effects fx;
  const char* value = std::getenv("BLOX7_POST_FX");
  if (value == nullptr) return fx;
  const std::string text = value;
  for (size_t at = 0; at < text.size();) {
    size_t end = text.find(',', at);
    if (end == std::string::npos) end = text.size();
    const std::string item = text.substr(at, end - at);
    const size_t eq = item.find('=');
    if (eq != std::string::npos) {
      const std::string key = item.substr(0, eq);
      const float number = std::strtof(item.c_str() + eq + 1, nullptr);
      if (key == "sharpen") fx.sharpen = std::clamp(number, 0.0f, 1.0f);
      else if (key == "vibrance") fx.vibrance = std::clamp(number, -1.0f, 1.0f);
      else if (key == "contrast") fx.contrast = std::clamp(number, 0.5f, 1.5f);
      else if (key == "brightness") fx.brightness = std::clamp(number, -0.25f, 0.25f);
      else if (key == "fxaa") fx.fxaa = number > 0.5f;
    }
    at = end + 1;
  }
  return fx;
}

inline std::string CustomShaderPath() {
  const char* path = std::getenv("BLOX7_POST_SHADER");
  return path == nullptr ? std::string() : std::string(path);
}

inline std::int64_t FileStamp(const std::string& path) {
  struct stat info {};
  if (path.empty() || stat(path.c_str(), &info) != 0) return 0;
  return static_cast<std::int64_t>(info.st_mtim.tv_sec) * 1000000000 + info.st_mtim.tv_nsec + info.st_size;
}

}  // namespace graphics
}  // namespace blox7

#endif
