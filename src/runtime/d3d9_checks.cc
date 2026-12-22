#include "runtime/d3d9_checks.h"

#include "direct3d9/card_caps.h"

namespace blox7 {
namespace runtime {
namespace {

int HexDigit(char ch) {
  if (ch >= '0' && ch <= '9') return ch - '0';
  if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
  if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
  return -1;
}

bool Hex4(std::string_view text, std::uint32_t* value) {
  std::uint32_t out = 0;
  for (const char ch : text) {
    const int digit = HexDigit(ch);
    if (digit < 0) return false;
    out = out << 4 | static_cast<std::uint32_t>(digit);
  }
  *value = out;
  return text.size() == 4;
}

}  // namespace

bool ParseDirect3D9GpuChoice(std::string_view text, std::uint32_t* vendor,
                             std::uint32_t* device) {
  std::uint32_t v = 0;
  std::uint32_t d = 0;
  if (text.size() != 9 || text[4] != ':' || !Hex4(text.substr(0, 4), &v) ||
      !Hex4(text.substr(5), &d)) {
    return false;
  }
  if (vendor != nullptr) *vendor = v;
  if (device != nullptr) *device = d;
  return true;
}

std::string Direct3D9MissingFeature(std::uint32_t features) {
  const b9::RequiredFeature* missing = b9::FirstMissing(features);
  return missing != nullptr ? missing->name : std::string();
}

std::string Direct3D9DriverText(const std::uint32_t (&driver)[4]) {
  return std::to_string(driver[0]) + "." + std::to_string(driver[1]) + "." +
         std::to_string(driver[2]) + "." + std::to_string(driver[3]);
}

}  // namespace runtime
}  // namespace blox7
