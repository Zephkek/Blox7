#include "blox7/graphics/etc2_decoder.h"

#include <cpuid.h>
#include <immintrin.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <pthread.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <limits>
#include <mutex>
#include <thread>
#include <vector>

namespace blox7::graphics {
namespace {

constexpr std::array<int, 8> kDistance = {3, 6, 11, 16, 23, 32, 41, 64};

constexpr int kEtc1Modifiers[8][4] = {
    {2, 8, -2, -8},     {5, 17, -5, -17},   {9, 29, -9, -29},
    {13, 42, -13, -42}, {18, 60, -18, -60}, {24, 80, -24, -80},
    {33, 106, -33, -106}, {47, 183, -47, -183},
};

constexpr int kEacModifiers[16][8] = {
    {-3, -6, -9, -15, 2, 5, 8, 14},  {-3, -7, -10, -13, 2, 6, 9, 12},
    {-2, -5, -8, -13, 1, 4, 7, 12},  {-2, -4, -6, -13, 1, 3, 5, 12},
    {-3, -6, -8, -12, 2, 5, 7, 11},  {-3, -7, -9, -11, 2, 6, 8, 10},
    {-4, -7, -8, -11, 3, 6, 7, 10},  {-3, -5, -8, -11, 2, 4, 7, 10},
    {-2, -6, -8, -10, 1, 5, 7, 9},   {-2, -5, -8, -10, 1, 4, 7, 9},
    {-2, -4, -8, -10, 1, 3, 7, 9},   {-2, -5, -7, -10, 1, 4, 6, 9},
    {-3, -4, -7, -10, 2, 3, 6, 9},   {-1, -2, -3, -10, 0, 1, 2, 9},
    {-4, -6, -8, -9, 3, 5, 7, 8},    {-3, -5, -7, -9, 2, 4, 6, 8},
};

std::uint8_t Clamp255(int value) {
  return static_cast<std::uint8_t>(std::clamp(value, 0, 255));
}

constexpr int Expand4(int value) { return (value << 4) | value; }
constexpr int Expand5(int value) { return (value << 3) | (value >> 2); }
constexpr int Expand6(int value) { return (value << 2) | (value >> 4); }
constexpr int Expand7(int value) { return (value << 1) | (value >> 6); }

constexpr int kDelta[8] = {0, 1, 2, 3, -4, -3, -2, -1};

constexpr std::uint8_t kRowMajor[16] = {0, 4, 8,  12, 1, 5, 9,  13,
                                        2, 6, 10, 14, 3, 7, 11, 15};

std::uint32_t Opaque(int r, int g, int b) {
  return static_cast<std::uint32_t>(Clamp255(r)) |
         static_cast<std::uint32_t>(Clamp255(g)) << 8 |
         static_cast<std::uint32_t>(Clamp255(b)) << 16 | 0xFF000000U;
}

void DecodeRgbBlock(const std::uint8_t* b, bool punchthrough,
                    std::uint32_t* out) {
  const bool diff_or_opaque = (b[3] & 2) != 0;
  const bool opaque = !punchthrough || diff_or_opaque;
  const std::uint32_t msb = (static_cast<std::uint32_t>(b[4]) << 8) | b[5];
  const std::uint32_t lsb = (static_cast<std::uint32_t>(b[6]) << 8) | b[7];

  const int r_sum = (b[0] >> 3) + kDelta[b[0] & 7];
  const int g_sum = (b[1] >> 3) + kDelta[b[1] & 7];
  const int b_sum = (b[2] >> 3) + kDelta[b[2] & 7];
  const bool individual = !punchthrough && !diff_or_opaque;

  if (!individual && (r_sum < 0 || r_sum > 31 || g_sum < 0 || g_sum > 31)) {
    std::uint32_t paint[4];
    if (r_sum < 0 || r_sum > 31) {
      const int c1[3] = {Expand4((((b[0] >> 3) & 3) << 2) | (b[0] & 3)),
                         Expand4(b[1] >> 4), Expand4(b[1] & 15)};
      const int c2[3] = {Expand4(b[2] >> 4), Expand4(b[2] & 15),
                         Expand4(b[3] >> 4)};
      const int d = kDistance[(((b[3] >> 2) & 3) << 1) | (b[3] & 1)];
      paint[0] = Opaque(c1[0], c1[1], c1[2]);
      paint[1] = Opaque(c2[0] + d, c2[1] + d, c2[2] + d);
      paint[2] = Opaque(c2[0], c2[1], c2[2]);
      paint[3] = Opaque(c2[0] - d, c2[1] - d, c2[2] - d);
    } else {
      const int c1[3] = {
          Expand4((b[0] >> 3) & 15),
          Expand4(((b[0] & 7) << 1) | ((b[1] >> 4) & 1)),
          Expand4((b[1] & 8) | ((b[1] & 3) << 1) | (b[2] >> 7))};
      const int c2[3] = {Expand4((b[2] >> 3) & 15),
                         Expand4(((b[2] & 7) << 1) | (b[3] >> 7)),
                         Expand4((b[3] >> 3) & 15)};
      const int v1 = (c1[0] << 16) | (c1[1] << 8) | c1[2];
      const int v2 = (c2[0] << 16) | (c2[1] << 8) | c2[2];
      const int d =
          kDistance[(b[3] & 4) | ((b[3] & 1) << 1) | (v1 >= v2 ? 1 : 0)];
      paint[0] = Opaque(c1[0] + d, c1[1] + d, c1[2] + d);
      paint[1] = Opaque(c1[0] - d, c1[1] - d, c1[2] - d);
      paint[2] = Opaque(c2[0] + d, c2[1] + d, c2[2] + d);
      paint[3] = Opaque(c2[0] - d, c2[1] - d, c2[2] - d);
    }
    if (!opaque) {
      paint[2] = 0;
    }
    for (int texel = 0; texel < 16; ++texel) {
      out[kRowMajor[texel]] =
          paint[(((msb >> texel) & 1) << 1) | ((lsb >> texel) & 1)];
    }
    return;
  }

  if (!individual && (b_sum < 0 || b_sum > 31)) {
    const int ro = Expand6((b[0] >> 1) & 63);
    const int go = Expand7(((b[0] & 1) << 6) | ((b[1] >> 1) & 63));
    const int bo = Expand6(((b[1] & 1) << 5) | (b[2] & 0x18) |
                           ((b[2] & 3) << 1) | (b[3] >> 7));
    const int rh = Expand6(((b[3] & 0x7c) >> 1) | (b[3] & 1));
    const int gh = Expand7(b[4] >> 1);
    const int bh = Expand6(((b[4] & 1) << 5) | (b[5] >> 3));
    const int rv = Expand6(((b[5] & 7) << 3) | (b[6] >> 5));
    const int gv = Expand7(((b[6] & 31) << 2) | (b[7] >> 6));
    const int bv = Expand6(b[7] & 63);
    for (int y = 0; y < 4; ++y) {
      for (int x = 0; x < 4; ++x) {
        out[y * 4 + x] =
            Opaque((x * (rh - ro) + y * (rv - ro) + 4 * ro + 2) >> 2,
                   (x * (gh - go) + y * (gv - go) + 4 * go + 2) >> 2,
                   (x * (bh - bo) + y * (bv - bo) + 4 * bo + 2) >> 2);
      }
    }
    return;
  }

  const int tables[2] = {b[3] >> 5, (b[3] >> 2) & 7};
  std::uint32_t colors[2][4];
  for (int sub = 0; sub < 2; ++sub) {
    int base[3];
    for (int c = 0; c < 3; ++c) {
      if (individual) {
        base[c] = Expand4(sub == 0 ? b[c] >> 4 : b[c] & 15);
      } else {
        base[c] =
            Expand5((b[c] >> 3) + (sub == 0 ? 0 : kDelta[b[c] & 7]));
      }
    }
    for (int index = 0; index < 4; ++index) {
      const int modifier =
          (!opaque && index == 0) ? 0 : kEtc1Modifiers[tables[sub]][index];
      colors[sub][index] =
          Opaque(base[0] + modifier, base[1] + modifier, base[2] + modifier);
    }
    if (!opaque) {
      colors[sub][2] = 0;
    }
  }
  const int sub_shift = (b[3] & 1) != 0 ? 1 : 3;
  for (int texel = 0; texel < 16; ++texel) {
    out[kRowMajor[texel]] =
        colors[(texel >> sub_shift) & 1]
              [(((msb >> texel) & 1) << 1) | ((lsb >> texel) & 1)];
  }
}

std::uint64_t EacIndices(const std::uint8_t* b) {
  std::uint64_t bits = 0;
  for (int i = 2; i < 8; ++i) {
    bits = (bits << 8) | b[i];
  }
  return bits;
}

void DecodeAlphaBlock(const std::uint8_t* b, std::uint32_t* out) {
  const int* modifiers = kEacModifiers[b[1] & 15];
  const int multiplier = b[1] >> 4;
  std::uint32_t alpha[8];
  for (int index = 0; index < 8; ++index) {
    alpha[index] = static_cast<std::uint32_t>(
                       Clamp255(b[0] + modifiers[index] * multiplier))
                   << 24;
  }
  const std::uint64_t bits = EacIndices(b);
  for (int texel = 0; texel < 16; ++texel) {
    std::uint32_t& pixel = out[kRowMajor[texel]];
    pixel = (pixel & 0x00FFFFFFU) | alpha[(bits >> (45 - texel * 3)) & 7];
  }
}

void DecodeR11Block(const std::uint8_t* b, bool is_signed,
                    std::uint16_t* out) {
  const int* modifiers = kEacModifiers[b[1] & 15];
  const int multiplier = b[1] >> 4;
  std::uint16_t values[8];
  for (int index = 0; index < 8; ++index) {
    const int scaled = multiplier != 0 ? modifiers[index] * multiplier * 8
                                       : modifiers[index];
    if (!is_signed) {
      const int value = std::clamp(b[0] * 8 + 4 + scaled, 0, 2047);
      values[index] = static_cast<std::uint16_t>((value << 5) | (value >> 6));
      continue;
    }
    const int base =
        std::max(-127, static_cast<int>(static_cast<std::int8_t>(b[0])));
    const int value = std::clamp(base * 8 + scaled, -1023, 1023);
    const int magnitude = value < 0 ? -value : value;
    const int expanded = (magnitude << 5) | (magnitude >> 5);
    values[index] = static_cast<std::uint16_t>(
        static_cast<std::int16_t>(value < 0 ? -expanded : expanded));
  }
  const std::uint64_t bits = EacIndices(b);
  for (int texel = 0; texel < 16; ++texel) {
    out[kRowMajor[texel]] = values[(bits >> (45 - texel * 3)) & 7];
  }
}

template <typename Texel>
void StoreBlock(const Texel* texels, std::uint8_t* target, std::size_t stride,
                std::uint32_t columns, std::uint32_t rows) {
  if (columns == 4) {
    for (std::uint32_t y = 0; y < rows; ++y) {
      std::memcpy(target + y * stride, texels + y * 4, 4 * sizeof(Texel));
    }
    return;
  }
  for (std::uint32_t y = 0; y < rows; ++y) {
    std::memcpy(target + y * stride, texels + y * 4, columns * sizeof(Texel));
  }
}

void SwapRedBlue(std::uint32_t* texels) {
  for (int i = 0; i < 16; ++i) {
    const std::uint32_t texel = texels[i];
    texels[i] = (texel & 0xFF00FF00u) | ((texel >> 16) & 0xFFu) | ((texel & 0xFFu) << 16);
  }
}

struct alignas(16) Bytes16 {
  std::uint8_t at[16];
};

struct alignas(16) Words8 {
  std::int16_t at[8];
};

struct alignas(32) Bytes32 {
  std::uint8_t at[32];
};

template <typename Value>
constexpr Bytes16 Bytes(Value value) {
  Bytes16 result{};
  for (int i = 0; i < 16; ++i) {
    result.at[i] = static_cast<std::uint8_t>(value(i));
  }
  return result;
}

template <typename Value>
constexpr Bytes32 LaneBytes(Value value) {
  Bytes32 result{};
  for (int i = 0; i < 32; ++i) {
    result.at[i] = static_cast<std::uint8_t>(value(i & 15, i >> 4));
  }
  return result;
}

template <typename Value>
constexpr Words8 Words(Value value) {
  Words8 result{};
  for (int i = 0; i < 8; ++i) {
    result.at[i] = static_cast<std::int16_t>(value(i));
  }
  return result;
}

constexpr int kNone = 0x80;

constexpr int ColumnTexel(int position) {
  return (position & 3) * 4 + (position >> 2);
}

constexpr int MsbByte(int position) { return (position & 3) < 2 ? 5 : 4; }

constexpr int LsbByte(int position) { return (position & 3) < 2 ? 7 : 6; }

constexpr int EacBottomBit(int position) {
  return 45 - 3 * ColumnTexel(position);
}

constexpr int EacWindowByte(int position, int byte) {
  return 7 - (EacBottomBit(position) >> 3) - byte;
}

constexpr int EacLowWindow(int p) { return EacWindowByte(p >> 1, p & 1); }

constexpr int EacHighWindow(int p) {
  return EacWindowByte(8 + (p >> 1), p & 1);
}

constexpr int LowByteOnly(int p) { return (p & 1) != 0 ? kNone : 0; }

constexpr int HighByteOnly(int p) { return (p & 1) != 0 ? 0 : kNone; }

constexpr int Shifted(int value, int offset) {
  return value == kNone ? kNone : value + offset;
}

constexpr Bytes16 kMsbGather = Bytes([](int p) { return MsbByte(p); });
constexpr Bytes16 kLsbGather = Bytes([](int p) { return LsbByte(p); });
constexpr Bytes16 kSelectorBit =
    Bytes([](int p) { return 1 << (ColumnTexel(p) & 7); });
constexpr Bytes16 kSubBlocks[2] = {
    Bytes([](int p) { return (ColumnTexel(p) >> 3) != 0 ? 4 : 0; }),
    Bytes([](int p) { return ((ColumnTexel(p) >> 1) & 1) != 0 ? 4 : 0; })};
constexpr Bytes16 kOnes = Bytes([](int) { return 1; });
constexpr Bytes16 kTwos = Bytes([](int) { return 2; });
constexpr Bytes16 kEights = Bytes([](int) { return 8; });
constexpr Bytes16 kAlphaPlane = Bytes([](int p) { return p < 8 ? 0 : 0xFF; });
constexpr Bytes16 kKeptEntries[2] = {
    Bytes([](int p) { return (p & 3) == 2 ? 0 : 0xFF; }),
    Bytes([](int) { return 0xFF; })};

struct Shape {
  Bytes16 base_x;
  Bytes16 base_y;
  Bytes16 raise_x;
  Bytes16 raise_y;
  Bytes16 lower_x;
  Bytes16 lower_y;
};

template <typename Base, typename Raise, typename Lower>
constexpr Shape MakeShape(Base base, Raise raise, Lower lower) {
  return {Bytes([base](int p) { return base(p & 7, p < 8 ? 0 : 1); }),
          Bytes([base](int p) { return p < 8 ? base(p, 2) : kNone; }),
          Bytes([raise](int p) { return raise(p & 7); }),
          Bytes([raise](int p) { return p < 8 ? raise(p) : kNone; }),
          Bytes([lower](int p) { return lower(p & 7); }),
          Bytes([lower](int p) { return p < 8 ? lower(p) : kNone; })};
}

constexpr Shape kTShape = MakeShape(
    [](int entry, int channel) { return ((entry & 3) != 0) * 3 + channel; },
    [](int entry) { return (entry & 3) == 1 ? 0 : kNone; },
    [](int entry) { return (entry & 3) == 3 ? 0 : kNone; });

constexpr Shape kHShape = MakeShape(
    [](int entry, int channel) { return ((entry & 3) >= 2) * 3 + channel; },
    [](int entry) { return (entry & 1) == 0 ? 0 : kNone; },
    [](int entry) { return (entry & 1) == 1 ? 0 : kNone; });

constexpr bool OutsideByte(int value) {
  const int sum = (value >> 3) + kDelta[value & 7];
  return sum < 0 || sum > 31;
}

struct ColorLanes {
  Words8 base[2][256];
  Words8 modifier[128];
  std::uint8_t outside[256];
};

constexpr ColorLanes MakeColorLanes() {
  ColorLanes lanes{};
  for (int value = 0; value < 256; ++value) {
    const int sum = (value >> 3) + kDelta[value & 7];
    for (int i = 0; i < 8; ++i) {
      lanes.base[0][value].at[i] = static_cast<std::int16_t>(
          Expand4(i < 4 ? value >> 4 : value & 15));
      lanes.base[1][value].at[i] = static_cast<std::int16_t>(
          Expand5(i < 4 ? value >> 3 : sum & 31));
    }
    lanes.outside[value] = OutsideByte(value) ? 1 : 0;
  }
  for (int index = 0; index < 128; ++index) {
    for (int i = 0; i < 8; ++i) {
      const int table = i < 4 ? index >> 4 : (index >> 1) & 7;
      lanes.modifier[index].at[i] = static_cast<std::int16_t>(
          (index & 1) == 0 && (i & 3) == 0 ? 0 : kEtc1Modifiers[table][i & 3]);
    }
  }
  return lanes;
}

constexpr ColorLanes kColorLanes = MakeColorLanes();
constexpr Words8 kOpaqueAlpha = Words([](int) { return 255; });

struct PlanarField {
  int high;
  int low;
  int shift;
  int mask;
};

struct PlanarGather {
  Bytes16 windows;
  Words8 shift;
  Words8 mask;
};

constexpr PlanarGather MakePlanarGather(const PlanarField (&fields)[8]) {
  PlanarGather gather{};
  for (int lane = 0; lane < 8; ++lane) {
    const PlanarField& field = fields[lane];
    gather.windows.at[2 * lane] =
        static_cast<std::uint8_t>(field.low < 0 ? kNone : field.low);
    gather.windows.at[2 * lane + 1] =
        static_cast<std::uint8_t>(field.high < 0 ? kNone : field.high);
    gather.shift.at[lane] = static_cast<std::int16_t>(
        field.mask == 0 ? 0 : 1 << (16 - field.shift));
    gather.mask.at[lane] = static_cast<std::int16_t>(field.mask);
  }
  return gather;
}

constexpr PlanarField kNoField = {-1, -1, 16, 0};

constexpr PlanarGather kPlanarFirst = MakePlanarGather(
    {{0, -1, 9, 0x3F}, {1, -1, 9, 0x3F}, {2, 3, 7, 0x07}, kNoField,
     {3, -1, 9, 0x3E}, {4, -1, 9, 0x7F}, {4, 5, 3, 0x3F}, kNoField});
constexpr PlanarGather kPlanarSecond = MakePlanarGather(
    {kNoField, {0, -1, 2, 0x40}, {2, -1, 8, 0x18}, kNoField,
     {3, -1, 8, 0x01}, kNoField, kNoField, kNoField});
constexpr PlanarGather kPlanarThird = MakePlanarGather(
    {kNoField, kNoField, {1, -1, 3, 0x20}, kNoField, kNoField, kNoField,
     kNoField, kNoField});
constexpr PlanarGather kPlanarDown = MakePlanarGather(
    {{5, 6, 5, 0x3F}, {6, 7, 6, 0x7F}, {7, -1, 8, 0x3F}, kNoField, kNoField,
     kNoField, kNoField, kNoField});

constexpr Words8 kPlanarHighBits = Words([](int i) {
  return (i & 3) == 3 ? 0 : (i & 3) == 1 ? 2 : 4;
});
constexpr Words8 kPlanarLowBits = Words([](int i) {
  return (i & 3) == 3 ? 0 : (i & 3) == 1 ? 1 << 10 : 1 << 12;
});
constexpr Words8 kPlanarRound[2] = {
    Words([](int i) { return (i & 3) == 3 ? 4 * 255 + 2 : 2; }),
    Words([](int) { return 2; })};
constexpr Bytes16 kAlphaToRow[4] = {
    Bytes([](int p) { return (p & 3) == 3 ? p >> 2 : kNone; }),
    Bytes([](int p) { return (p & 3) == 3 ? 4 + (p >> 2) : kNone; }),
    Bytes([](int p) { return (p & 3) == 3 ? 8 + (p >> 2) : kNone; }),
    Bytes([](int p) { return (p & 3) == 3 ? 12 + (p >> 2) : kNone; })};
constexpr Bytes16 kRedBlueSwap = Bytes([](int p) { return (p & 1) != 0 ? p : p ^ 2; });

constexpr Bytes16 kEacLowWindows = Bytes(EacLowWindow);
constexpr Bytes16 kEacHighWindows = Bytes(EacHighWindow);
constexpr Words8 kEacLowShifts =
    Words([](int i) { return 1 << (13 - (EacBottomBit(i) & 7)); });
constexpr Words8 kEacHighShifts =
    Words([](int i) { return 1 << (13 - (EacBottomBit(8 + i) & 7)); });
constexpr Bytes16 kSpreadLowByte = Bytes(LowByteOnly);
constexpr Bytes16 kSpreadHighByte = Bytes(HighByteOnly);
constexpr Words8 kMaximum11 = Words([](int) { return 2047; });
constexpr Words8 kMaximum10 = Words([](int) { return 1023; });
constexpr Words8 kMinimum10 = Words([](int) { return -1023; });
constexpr Words8 kMinimumBase = Words([](int) { return -127; });

struct EacGather {
  Bytes32 low_windows;
  Bytes32 high_windows;
  Bytes32 low_byte;
  Bytes32 high_byte;
};

template <typename Offset>
constexpr EacGather MakeEacGather(Offset offset) {
  return {
      LaneBytes([offset](int p, int lane) {
        return EacLowWindow(p) + offset(lane);
      }),
      LaneBytes([offset](int p, int lane) {
        return EacHighWindow(p) + offset(lane);
      }),
      LaneBytes([offset](int p, int lane) {
        return Shifted(LowByteOnly(p), offset(lane));
      }),
      LaneBytes([offset](int p, int lane) {
        return Shifted(HighByteOnly(p), offset(lane));
      })};
}

constexpr EacGather kEacSideBySide =
    MakeEacGather([](int lane) { return 8 * lane; });
constexpr EacGather kEacLowerHalves = MakeEacGather([](int) { return 0; });
constexpr EacGather kEacUpperHalves = MakeEacGather([](int) { return 8; });

struct EacLanes {
  Words8 alpha[256];
  Words8 eleven[256];
  Words8 signed_eleven[256];
};

constexpr EacLanes MakeEacLanes() {
  EacLanes lanes{};
  for (int control = 0; control < 256; ++control) {
    const int multiplier = control >> 4;
    for (int index = 0; index < 8; ++index) {
      const int modifier = kEacModifiers[control & 15][index];
      const int scaled = modifier * (multiplier != 0 ? multiplier * 8 : 1);
      lanes.alpha[control].at[index] =
          static_cast<std::int16_t>(modifier * multiplier);
      lanes.eleven[control].at[index] = static_cast<std::int16_t>(scaled + 4);
      lanes.signed_eleven[control].at[index] =
          static_cast<std::int16_t>(scaled);
    }
  }
  return lanes;
}

constexpr EacLanes kEacLanes = MakeEacLanes();

struct NibbleTables {
  Bytes16 high;
  Bytes16 low;
};

constexpr NibbleTables MakeOutsideNibbles() {
  NibbleTables tables{};
  int bit = 1;
  for (int high = 0; high < 16; ++high) {
    bool any = false;
    for (int low = 0; low < 16; ++low) {
      any = any || OutsideByte(high * 16 + low);
    }
    if (any) {
      tables.high.at[high] = static_cast<std::uint8_t>(bit);
      bit <<= 1;
    }
  }
  for (int low = 0; low < 16; ++low) {
    int bits = 0;
    for (int high = 0; high < 16; ++high) {
      if (OutsideByte(high * 16 + low)) {
        bits |= tables.high.at[high];
      }
    }
    tables.low.at[low] = static_cast<std::uint8_t>(bits);
  }
  return tables;
}

constexpr NibbleTables kOutsideNibbles = MakeOutsideNibbles();

constexpr bool OutsideNibblesMatch() {
  for (int value = 0; value < 256; ++value) {
    const bool split = (kOutsideNibbles.high.at[value >> 4] &
                        kOutsideNibbles.low.at[value & 15]) != 0;
    if (split != OutsideByte(value)) {
      return false;
    }
  }
  return true;
}

static_assert(OutsideNibblesMatch());

constexpr Bytes16 kLowNibble = Bytes([](int) { return 0x0F; });
constexpr Bytes16 kFirstByte = Bytes([](int p) { return p == 0 ? 0xFF : 0; });
constexpr Bytes16 kTRedHigh = Bytes([](int high) { return (high & 1) << 3; });
constexpr Bytes16 kTRedLow =
    Bytes([](int low) { return ((low >> 1) & 4) | (low & 3); });
constexpr Bytes16 kTNibbles =
    Bytes([](int p) { return p >= 1 && p <= 5 ? p + 1 : kNone; });
constexpr Bytes16 kTDistance =
    Bytes([](int low) { return kDistance[((low >> 1) & 6) | (low & 1)]; });
constexpr Bytes16 kGatherFirst =
    Bytes([](int p) { return (p & 3) < 2 ? (p >> 2) + 8 * (p & 1) : kNone; });
constexpr Bytes16 kGatherSecond =
    Bytes([](int p) { return (p & 3) >= 2 ? (p >> 2) + 8 * (p & 1) : kNone; });
constexpr Bytes16 kDifferentialBits =
    Bytes([](int p) { return p >= 12 ? 2 : 0; });

constexpr int kUsual = 0;
constexpr int kT = 1;
constexpr int kH = 2;
constexpr int kPlanar = 3;

struct Kinds {
  std::uint64_t usual;
  std::uint64_t t;
  std::uint64_t h;
  std::uint64_t planar;
};

constexpr Kinds MakeKinds(std::size_t count, std::uint64_t t, std::uint64_t h,
                          std::uint64_t planar) {
  const std::uint64_t all = count == 64 ? ~std::uint64_t{0}
                                        : (std::uint64_t{1} << count) - 1;
  return {all & ~(t | h | planar), t, h, planar};
}

#pragma clang attribute push(__attribute__((target("ssse3"))), \
                             apply_to = function)

inline __m128i Load(const Bytes16& value) {
  return _mm_load_si128(reinterpret_cast<const __m128i*>(value.at));
}

inline __m128i Load(const Words8& value) {
  return _mm_load_si128(reinterpret_cast<const __m128i*>(value.at));
}

inline __m128i LoadBlock(const std::uint8_t* b) {
  return _mm_loadl_epi64(reinterpret_cast<const __m128i*>(b));
}

inline __m128i LoadBytes(const std::uint8_t* b) {
  return _mm_loadu_si128(reinterpret_cast<const __m128i*>(b));
}

struct Color {
  __m128i r;
  __m128i g;
  __m128i b;
  __m128i a;
};

struct Planes {
  __m128i x;
  __m128i y;
};

struct Halves {
  __m128i low;
  __m128i high;
};

inline std::uint64_t Expand4Packed(std::uint64_t nibbles) {
  return nibbles | nibbles << 4;
}

inline __m128i ColorIndices(const std::uint8_t* b, std::uint32_t flip) {
  const __m128i block = LoadBlock(b);
  const __m128i bit = Load(kSelectorBit);
  const __m128i msb = _mm_cmpeq_epi8(
      _mm_and_si128(_mm_shuffle_epi8(block, Load(kMsbGather)), bit), bit);
  const __m128i lsb = _mm_cmpeq_epi8(
      _mm_and_si128(_mm_shuffle_epi8(block, Load(kLsbGather)), bit), bit);
  return _mm_sub_epi8(
      _mm_add_epi8(Load(kSubBlocks[flip]), _mm_and_si128(msb, Load(kTwos))),
      lsb);
}

template <bool kPunchthrough>
__attribute__((always_inline)) inline Color LookUpColor(const std::uint8_t* b,
                                                        Planes planes,
                                                        std::uint32_t control) {
  if (kPunchthrough) {
    const __m128i keep = Load(kKeptEntries[(control >> 1) & 1]);
    planes.x = _mm_and_si128(planes.x, keep);
    planes.y = _mm_and_si128(planes.y, keep);
  }
  const __m128i index = ColorIndices(b, control & 1);
  const __m128i upper = _mm_or_si128(index, Load(kEights));
  Color color;
  color.r = _mm_shuffle_epi8(planes.x, index);
  color.g = _mm_shuffle_epi8(planes.x, upper);
  color.b = _mm_shuffle_epi8(planes.y, index);
  color.a = kPunchthrough ? _mm_shuffle_epi8(planes.y, upper)
                          : _mm_set1_epi8(-1);
  return color;
}

template <bool kPunchthrough>
__attribute__((always_inline)) inline const Words8* BaseLanes(
    std::uint32_t control) {
  return kColorLanes.base[kPunchthrough ? 1 : (control >> 1) & 1];
}

template <bool kPunchthrough>
__attribute__((always_inline)) inline const Words8& ModifierLanes(
    std::uint32_t control) {
  return kColorLanes.modifier[kPunchthrough ? control >> 1
                                            : (control >> 1) | 1];
}

template <bool kPunchthrough>
__attribute__((always_inline)) inline Color UsualColor(const std::uint8_t* b) {
  const std::uint32_t control = b[3];
  const Words8* bases = BaseLanes<kPunchthrough>(control);
  const __m128i modifier = Load(ModifierLanes<kPunchthrough>(control));
  Planes planes;
  planes.x =
      _mm_packus_epi16(_mm_add_epi16(Load(bases[b[0]]), modifier),
                       _mm_add_epi16(Load(bases[b[1]]), modifier));
  planes.y = _mm_packus_epi16(_mm_add_epi16(Load(bases[b[2]]), modifier),
                              Load(kOpaqueAlpha));
  return LookUpColor<kPunchthrough>(b, planes, control);
}

struct Paint {
  __m128i colors;
  __m128i distance;
};

inline Paint TPaint(const std::uint8_t* b) {
  const std::uint32_t b0 = b[0];
  const std::uint32_t b1 = b[1];
  const std::uint32_t b2 = b[2];
  const std::uint32_t control = b[3];
  return {_mm_cvtsi64_si128(static_cast<long long>(
              Expand4Packed((((b0 >> 1) & 0xC) | (b0 & 3)) | (b1 >> 4) << 8 |
                            (b1 & 15) << 16 |
                            static_cast<std::uint64_t>(b2 >> 4) << 24 |
                            static_cast<std::uint64_t>(b2 & 15) << 32 |
                            static_cast<std::uint64_t>(control >> 4) << 40))),
          _mm_cvtsi32_si128(kDistance[((control >> 1) & 6) | (control & 1)])};
}

inline Paint HPaint(const std::uint8_t* b) {
  const std::uint32_t b0 = b[0];
  const std::uint32_t b1 = b[1];
  const std::uint32_t b2 = b[2];
  const std::uint32_t control = b[3];
  const std::uint32_t r1 = (b0 >> 3) & 15;
  const std::uint32_t g1 = ((b0 & 7) << 1) | ((b1 >> 4) & 1);
  const std::uint32_t c1 = (b1 & 8) | ((b1 & 3) << 1) | (b2 >> 7);
  const std::uint32_t r2 = (b2 >> 3) & 15;
  const std::uint32_t g2 = ((b2 & 7) << 1) | (control >> 7);
  const std::uint32_t c2 = (control >> 3) & 15;
  const bool first = (r1 << 8 | g1 << 4 | c1) >= (r2 << 8 | g2 << 4 | c2);
  return {_mm_cvtsi64_si128(static_cast<long long>(
              Expand4Packed(r1 | g1 << 8 | c1 << 16 |
                            static_cast<std::uint64_t>(r2) << 24 |
                            static_cast<std::uint64_t>(g2) << 32 |
                            static_cast<std::uint64_t>(c2) << 40))),
          _mm_cvtsi32_si128(kDistance[(control & 4) | ((control & 1) << 1) |
                                      (first ? 1 : 0)])};
}

inline Planes PaintPlanes(const Shape& shape, const Paint& paint) {
  Planes planes;
  planes.x = _mm_subs_epu8(
      _mm_adds_epu8(_mm_shuffle_epi8(paint.colors, Load(shape.base_x)),
                    _mm_shuffle_epi8(paint.distance, Load(shape.raise_x))),
      _mm_shuffle_epi8(paint.distance, Load(shape.lower_x)));
  planes.y = _mm_subs_epu8(
      _mm_adds_epu8(
          _mm_or_si128(_mm_shuffle_epi8(paint.colors, Load(shape.base_y)),
                       Load(kAlphaPlane)),
          _mm_shuffle_epi8(paint.distance, Load(shape.raise_y))),
      _mm_shuffle_epi8(paint.distance, Load(shape.lower_y)));
  return planes;
}

template <bool kPunchthrough>
Color TColor(const std::uint8_t* b) {
  return LookUpColor<kPunchthrough>(b, PaintPlanes(kTShape, TPaint(b)), b[3]);
}

template <bool kPunchthrough>
Color HColor(const std::uint8_t* b) {
  return LookUpColor<kPunchthrough>(b, PaintPlanes(kHShape, HPaint(b)), b[3]);
}

inline __m128i PlanarField(__m128i block, const PlanarGather& gather) {
  return _mm_and_si128(
      _mm_mulhi_epu16(_mm_shuffle_epi8(block, Load(gather.windows)),
                      Load(gather.shift)),
      Load(gather.mask));
}

inline __m128i ExpandPlanar(__m128i fields) {
  return _mm_or_si128(_mm_mullo_epi16(fields, Load(kPlanarHighBits)),
                      _mm_mulhi_epu16(fields, Load(kPlanarLowBits)));
}

template <bool kAlpha, bool kBgra>
void StorePlanar(const std::uint8_t* b, __m128i alpha, std::uint8_t* out,
                 std::size_t stride) {
  const __m128i block = LoadBlock(b);
  const __m128i expanded = ExpandPlanar(_mm_or_si128(
      _mm_or_si128(PlanarField(block, kPlanarFirst),
                   PlanarField(block, kPlanarSecond)),
      PlanarField(block, kPlanarThird)));
  const __m128i step_x = _mm_sub_epi16(_mm_srli_si128(expanded, 8), expanded);
  const __m128i step_y =
      _mm_sub_epi16(ExpandPlanar(PlanarField(block, kPlanarDown)), expanded);
  const __m128i start = _mm_add_epi16(_mm_slli_epi16(expanded, 2),
                                      Load(kPlanarRound[kAlpha ? 1 : 0]));
  const __m128i down2 = _mm_unpacklo_epi64(step_y, step_y);
  __m128i left = _mm_add_epi16(_mm_unpacklo_epi64(start, start),
                               _mm_slli_si128(step_x, 8));
  const __m128i across2 = _mm_unpacklo_epi64(step_x, step_x);
  __m128i right = _mm_add_epi16(left, _mm_add_epi16(across2, across2));
  for (std::size_t y = 0; y < 4; ++y) {
    __m128i row =
        _mm_packus_epi16(_mm_srai_epi16(left, 2), _mm_srai_epi16(right, 2));
    if (kAlpha) {
      row = _mm_or_si128(row, _mm_shuffle_epi8(alpha, Load(kAlphaToRow[y])));
    }
    if (kBgra) {
      row = _mm_shuffle_epi8(row, Load(kRedBlueSwap));
    }
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out + y * stride), row);
    left = _mm_add_epi16(left, down2);
    right = _mm_add_epi16(right, down2);
  }
}

template <bool kBgra>
inline void StoreColor(const Color& color, std::uint8_t* target,
                       std::size_t stride) {
  const __m128i first = kBgra ? color.b : color.r;
  const __m128i third = kBgra ? color.r : color.b;
  const __m128i rg_low = _mm_unpacklo_epi8(first, color.g);
  const __m128i rg_high = _mm_unpackhi_epi8(first, color.g);
  const __m128i ba_low = _mm_unpacklo_epi8(third, color.a);
  const __m128i ba_high = _mm_unpackhi_epi8(third, color.a);
  _mm_storeu_si128(reinterpret_cast<__m128i*>(target),
                   _mm_unpacklo_epi16(rg_low, ba_low));
  _mm_storeu_si128(reinterpret_cast<__m128i*>(target + stride),
                   _mm_unpackhi_epi16(rg_low, ba_low));
  _mm_storeu_si128(reinterpret_cast<__m128i*>(target + 2 * stride),
                   _mm_unpacklo_epi16(rg_high, ba_high));
  _mm_storeu_si128(reinterpret_cast<__m128i*>(target + 3 * stride),
                   _mm_unpackhi_epi16(rg_high, ba_high));
}

inline __m128i EacIndices(__m128i block) {
  const __m128i low = _mm_srli_epi16(
      _mm_mullo_epi16(_mm_shuffle_epi8(block, Load(kEacLowWindows)),
                      Load(kEacLowShifts)),
      13);
  const __m128i high = _mm_srli_epi16(
      _mm_mullo_epi16(_mm_shuffle_epi8(block, Load(kEacHighWindows)),
                      Load(kEacHighShifts)),
      13);
  return _mm_packus_epi16(low, high);
}

inline __m128i AlphaTexels(const std::uint8_t* b) {
  const __m128i block = LoadBlock(b);
  const __m128i values =
      _mm_add_epi16(_mm_shuffle_epi8(block, Load(kSpreadLowByte)),
                    Load(kEacLanes.alpha[b[1]]));
  return _mm_shuffle_epi8(_mm_packus_epi16(values, values), EacIndices(block));
}

template <bool kSigned>
inline __m128i ElevenTable(__m128i block, std::uint32_t control) {
  if (!kSigned) {
    const __m128i value = _mm_min_epi16(
        _mm_max_epi16(
            _mm_add_epi16(
                _mm_slli_epi16(_mm_shuffle_epi8(block, Load(kSpreadLowByte)),
                               3),
                Load(kEacLanes.eleven[control])),
            _mm_setzero_si128()),
        Load(kMaximum11));
    return _mm_or_si128(_mm_slli_epi16(value, 5), _mm_srli_epi16(value, 6));
  }
  const __m128i base = _mm_slli_epi16(
      _mm_max_epi16(
          _mm_srai_epi16(_mm_shuffle_epi8(block, Load(kSpreadHighByte)), 8),
          Load(kMinimumBase)),
      3);
  const __m128i value = _mm_max_epi16(
      _mm_min_epi16(_mm_add_epi16(base, Load(kEacLanes.signed_eleven[control])),
                    Load(kMaximum10)),
      Load(kMinimum10));
  const __m128i magnitude = _mm_abs_epi16(value);
  return _mm_sign_epi16(
      _mm_or_si128(_mm_slli_epi16(magnitude, 5), _mm_srli_epi16(magnitude, 5)),
      value);
}

template <bool kSigned>
inline Halves ElevenTexels(const std::uint8_t* b) {
  const __m128i block = LoadBlock(b);
  const __m128i table = ElevenTable<kSigned>(block, b[1]);
  const __m128i index = EacIndices(block);
  const __m128i doubled = _mm_add_epi8(index, index);
  const __m128i next = _mm_add_epi8(doubled, Load(kOnes));
  return {_mm_shuffle_epi8(table, _mm_unpacklo_epi8(doubled, next)),
          _mm_shuffle_epi8(table, _mm_unpackhi_epi8(doubled, next))};
}

inline void StoreNarrow(const Halves& texels, std::uint8_t* target,
                        std::size_t stride) {
  _mm_storel_epi64(reinterpret_cast<__m128i*>(target), texels.low);
  _mm_storeh_pd(reinterpret_cast<double*>(target + stride),
                _mm_castsi128_pd(texels.low));
  _mm_storel_epi64(reinterpret_cast<__m128i*>(target + 2 * stride),
                   texels.high);
  _mm_storeh_pd(reinterpret_cast<double*>(target + 3 * stride),
                _mm_castsi128_pd(texels.high));
}

inline void StoreWide(const Halves& red, const Halves& green,
                      std::uint8_t* target, std::size_t stride) {
  _mm_storeu_si128(reinterpret_cast<__m128i*>(target),
                   _mm_unpacklo_epi16(red.low, green.low));
  _mm_storeu_si128(reinterpret_cast<__m128i*>(target + stride),
                   _mm_unpackhi_epi16(red.low, green.low));
  _mm_storeu_si128(reinterpret_cast<__m128i*>(target + 2 * stride),
                   _mm_unpacklo_epi16(red.high, green.high));
  _mm_storeu_si128(reinterpret_cast<__m128i*>(target + 3 * stride),
                   _mm_unpackhi_epi16(red.high, green.high));
}

template <bool kIsPunchthrough, bool kHasAlpha, bool kIsBgra = false>
struct ColorBlock {
  static constexpr bool kColor = true;
  static constexpr bool kPunchthrough = kIsPunchthrough;
  static constexpr bool kAlpha = kHasAlpha;
  static constexpr bool kBgra = kIsBgra;
  static constexpr std::size_t kBlockBytes = kAlpha ? 16 : 8;
  static constexpr std::size_t kTexelBytes = 4;
  static constexpr std::size_t kColorOffset = kAlpha ? 8 : 0;
  static __m128i Alpha(const std::uint8_t* in) {
    return kAlpha ? AlphaTexels(in) : _mm_set1_epi8(-1);
  }
  template <int kKind>
  static void Decode(const std::uint8_t* in, std::uint8_t* out,
                     std::size_t stride) {
    const std::uint8_t* b = in + kColorOffset;
    if constexpr (kKind == kPlanar) {
      StorePlanar<kAlpha, kBgra>(b, Alpha(in), out, stride);
    } else {
      Color color;
      if constexpr (kKind == kUsual) {
        color = UsualColor<kPunchthrough>(b);
      } else if constexpr (kKind == kT) {
        color = TColor<kPunchthrough>(b);
      } else {
        color = HColor<kPunchthrough>(b);
      }
      if (!kPunchthrough) {
        color.a = Alpha(in);
      }
      StoreColor<kBgra>(color, out, stride);
    }
  }
};

using Rgb8Block = ColorBlock<false, false>;
using Rgb8A1Block = ColorBlock<true, false>;
using Rgba8Block = ColorBlock<false, true>;
using Rgb8BgraBlock = ColorBlock<false, false, true>;
using Rgb8A1BgraBlock = ColorBlock<true, false, true>;
using Rgba8BgraBlock = ColorBlock<false, true, true>;

template <bool kSigned>
struct R11Block {
  static constexpr bool kColor = false;
  static constexpr std::size_t kBlockBytes = 8;
  static constexpr std::size_t kTexelBytes = 2;
  static void Decode(const std::uint8_t* in, std::uint8_t* out,
                     std::size_t stride) {
    StoreNarrow(ElevenTexels<kSigned>(in), out, stride);
  }
};

template <bool kSigned>
struct Rg11Block {
  static constexpr bool kColor = false;
  static constexpr std::size_t kBlockBytes = 16;
  static constexpr std::size_t kTexelBytes = 4;
  static void Decode(const std::uint8_t* in, std::uint8_t* out,
                     std::size_t stride) {
    StoreWide(ElevenTexels<kSigned>(in), ElevenTexels<kSigned>(in + 8), out,
              stride);
  }
};

template <typename Block>
void ClassifyEach(const std::uint8_t* in, std::size_t first, std::size_t end,
                  std::uint64_t* t, std::uint64_t* h, std::uint64_t* planar) {
  for (std::size_t i = first; i < end; ++i) {
    const std::uint8_t* b = in + i * Block::kBlockBytes + Block::kColorOffset;
    const std::uint64_t differential =
        Block::kPunchthrough ? 1 : (b[3] >> 1) & 1;
    const std::uint64_t red = kColorLanes.outside[b[0]];
    const std::uint64_t green = kColorLanes.outside[b[1]];
    const std::uint64_t blue = kColorLanes.outside[b[2]];
    *t |= (differential & red) << i;
    *h |= (differential & green & ~red) << i;
    *planar |= (differential & blue & ~(red | green)) << i;
  }
}

template <typename Block>
inline __m128i ControlFields(const std::uint8_t* in) {
  if constexpr (Block::kAlpha) {
    return _mm_or_si128(
        _mm_shuffle_epi8(_mm_unpackhi_epi64(LoadBytes(in), LoadBytes(in + 16)),
                         Load(kGatherFirst)),
        _mm_shuffle_epi8(
            _mm_unpackhi_epi64(LoadBytes(in + 32), LoadBytes(in + 48)),
            Load(kGatherSecond)));
  } else {
    return _mm_or_si128(_mm_shuffle_epi8(LoadBytes(in), Load(kGatherFirst)),
                        _mm_shuffle_epi8(LoadBytes(in + 16), Load(kGatherSecond)));
  }
}

struct KindLanes {
  __m128i t;
  __m128i h;
  __m128i planar;
};

template <bool kPunchthrough>
inline KindLanes KindsOfFields(__m128i fields) {
  const __m128i inside = _mm_cmpeq_epi8(
      _mm_and_si128(
          _mm_shuffle_epi8(
              Load(kOutsideNibbles.high),
              _mm_and_si128(_mm_srli_epi16(fields, 4), Load(kLowNibble))),
          _mm_shuffle_epi8(Load(kOutsideNibbles.low),
                           _mm_and_si128(fields, Load(kLowNibble)))),
      _mm_setzero_si128());
  const __m128i differential =
      kPunchthrough
          ? _mm_set1_epi8(-1)
          : _mm_srli_si128(_mm_cmpeq_epi8(_mm_and_si128(fields,
                                                        Load(kDifferentialBits)),
                                          Load(kDifferentialBits)),
                           12);
  const __m128i green_inside = _mm_srli_si128(inside, 4);
  const __m128i red_inside = _mm_and_si128(differential, inside);
  KindLanes kinds;
  kinds.t = _mm_andnot_si128(inside, differential);
  kinds.h = _mm_andnot_si128(green_inside, red_inside);
  kinds.planar = _mm_andnot_si128(_mm_srli_si128(inside, 8),
                                  _mm_and_si128(red_inside, green_inside));
  return kinds;
}

inline std::uint64_t FirstDwordBits(__m128i a, __m128i b, __m128i c,
                                    __m128i d) {
  return static_cast<std::uint32_t>(_mm_movemask_epi8(_mm_unpacklo_epi64(
      _mm_unpacklo_epi32(a, b), _mm_unpacklo_epi32(c, d))));
}

template <typename Block>
inline void ClassifySixteen(const std::uint8_t* in, std::size_t first,
                            std::uint64_t* t, std::uint64_t* h,
                            std::uint64_t* planar) {
  const std::uint8_t* at = in + first * Block::kBlockBytes;
  KindLanes lanes[4];
  for (std::size_t step = 0; step < 4; ++step) {
    lanes[step] = KindsOfFields<Block::kPunchthrough>(
        ControlFields<Block>(at + 4 * step * Block::kBlockBytes));
  }
  *t |= FirstDwordBits(lanes[0].t, lanes[1].t, lanes[2].t, lanes[3].t)
        << first;
  *h |= FirstDwordBits(lanes[0].h, lanes[1].h, lanes[2].h, lanes[3].h)
        << first;
  *planar |= FirstDwordBits(lanes[0].planar, lanes[1].planar,
                            lanes[2].planar, lanes[3].planar)
             << first;
}

template <typename Block>
Kinds Classify(const std::uint8_t* in, std::size_t count) {
  std::uint64_t t = 0;
  std::uint64_t h = 0;
  std::uint64_t planar = 0;
  std::size_t i = 0;
  for (; i + 16 <= count; i += 16) {
    ClassifySixteen<Block>(in, i, &t, &h, &planar);
  }
  ClassifyEach<Block>(in, i, count, &t, &h, &planar);
  return MakeKinds(count, t, h, planar);
}

template <typename Block, int kKind>
void DecodeEach(const std::uint8_t* in, std::uint8_t* out, std::size_t stride,
                std::uint64_t blocks) {
  constexpr std::size_t kStep = 4 * Block::kTexelBytes;
  for (; blocks != 0; blocks &= blocks - 1) {
    const auto i = static_cast<std::size_t>(__builtin_ctzll(blocks));
    Block::template Decode<kKind>(in + i * Block::kBlockBytes, out + i * kStep,
                                  stride);
  }
}

template <typename Block>
void DecodeEdgeBlock(const std::uint8_t* in, std::uint8_t* out,
                     std::size_t stride, std::size_t columns,
                     std::uint32_t rows) {
  constexpr std::size_t kStep = 4 * Block::kTexelBytes;
  alignas(16) std::uint8_t staged[4 * kStep];
  if constexpr (Block::kColor) {
    std::uint64_t t = 0;
    std::uint64_t h = 0;
    std::uint64_t planar = 0;
    ClassifyEach<Block>(in, 0, 1, &t, &h, &planar);
    if (t != 0) {
      Block::template Decode<kT>(in, staged, kStep);
    } else if (h != 0) {
      Block::template Decode<kH>(in, staged, kStep);
    } else if (planar != 0) {
      Block::template Decode<kPlanar>(in, staged, kStep);
    } else {
      Block::template Decode<kUsual>(in, staged, kStep);
    }
  } else {
    Block::Decode(in, staged, kStep);
  }
  for (std::uint32_t y = 0; y < rows; ++y) {
    if (columns == 4) {
      std::memcpy(out + y * stride, staged + y * kStep, kStep);
      continue;
    }
    for (std::size_t x = 0; x < columns; ++x) {
      std::memcpy(out + y * stride + x * Block::kTexelBytes,
                  staged + y * kStep + x * Block::kTexelBytes,
                  Block::kTexelBytes);
    }
  }
}

template <typename Block>
struct SingleSteps {
  static void Color(const std::uint8_t* in, std::uint8_t* out,
                    std::size_t stride, std::size_t count) {
    const Kinds kinds = Classify<Block>(in, count);
    DecodeEach<Block, kUsual>(in, out, stride, kinds.usual);
    DecodeEach<Block, kPlanar>(in, out, stride, kinds.planar);
    DecodeEach<Block, kT>(in, out, stride, kinds.t);
    DecodeEach<Block, kH>(in, out, stride, kinds.h);
  }
  static void Run(const std::uint8_t* in, std::uint8_t* out,
                  std::size_t stride, std::size_t count) {
    constexpr std::size_t kStep = 4 * Block::kTexelBytes;
    for (std::size_t i = 0; i < count; ++i) {
      Block::Decode(in + i * Block::kBlockBytes, out + i * kStep, stride);
    }
  }
};

template <typename Block, typename Steps>
void DecodeBlocks(const std::uint8_t* source, std::uint8_t* destination,
                  std::uint32_t width, std::uint32_t height,
                  std::uint64_t first_block_row, std::uint64_t end_block_row) {
  constexpr std::size_t kStep = 4 * Block::kTexelBytes;
  constexpr std::uint64_t kChunk = 64;
  const std::uint64_t blocks_wide = (static_cast<std::uint64_t>(width) + 3) / 4;
  const std::uint64_t whole_blocks = width / 4;
  const std::size_t stride =
      static_cast<std::size_t>(width) * Block::kTexelBytes;
  for (std::uint64_t by = first_block_row; by < end_block_row; ++by) {
    const std::uint32_t rows =
        static_cast<std::uint32_t>(std::min<std::uint64_t>(4, height - by * 4));
    const std::uint8_t* in = source + by * blocks_wide * Block::kBlockBytes;
    std::uint8_t* out = destination + by * 4 * stride;
    std::uint64_t bx = 0;
    if (rows == 4) {
      while (bx < whole_blocks) {
        const auto count = static_cast<std::size_t>(
            std::min<std::uint64_t>(kChunk, whole_blocks - bx));
        if constexpr (Block::kColor) {
          Steps::Color(in, out, stride, count);
        } else {
          Steps::Run(in, out, stride, count);
        }
        bx += count;
        in += count * Block::kBlockBytes;
        out += count * kStep;
      }
    }
    for (; bx < blocks_wide; ++bx, in += Block::kBlockBytes, out += kStep) {
      DecodeEdgeBlock<Block>(
          in, out, stride,
          static_cast<std::size_t>(std::min<std::uint64_t>(4, width - bx * 4)),
          rows);
    }
  }
}

template <template <typename> class Steps>
void DecodeFormat(EtcFormat format, const std::uint8_t* source,
                  std::uint8_t* destination, std::uint32_t width,
                  std::uint32_t height, std::uint64_t first_block_row,
                  std::uint64_t end_block_row) {
  switch (format) {
    case EtcFormat::kEtc2Rgb8:
      DecodeBlocks<Rgb8Block, Steps<Rgb8Block>>(
          source, destination, width, height, first_block_row, end_block_row);
      break;
    case EtcFormat::kEtc2Rgb8A1:
      DecodeBlocks<Rgb8A1Block, Steps<Rgb8A1Block>>(
          source, destination, width, height, first_block_row, end_block_row);
      break;
    case EtcFormat::kEtc2Rgba8:
      DecodeBlocks<Rgba8Block, Steps<Rgba8Block>>(
          source, destination, width, height, first_block_row, end_block_row);
      break;
    case EtcFormat::kEacR11:
      DecodeBlocks<R11Block<false>, Steps<R11Block<false>>>(
          source, destination, width, height, first_block_row, end_block_row);
      break;
    case EtcFormat::kEacR11Signed:
      DecodeBlocks<R11Block<true>, Steps<R11Block<true>>>(
          source, destination, width, height, first_block_row, end_block_row);
      break;
    case EtcFormat::kEacRg11:
      DecodeBlocks<Rg11Block<false>, Steps<Rg11Block<false>>>(
          source, destination, width, height, first_block_row, end_block_row);
      break;
    case EtcFormat::kEacRg11Signed:
      DecodeBlocks<Rg11Block<true>, Steps<Rg11Block<true>>>(
          source, destination, width, height, first_block_row, end_block_row);
      break;
    case EtcFormat::kEtc2Rgb8Bgra:
      DecodeBlocks<Rgb8BgraBlock, Steps<Rgb8BgraBlock>>(
          source, destination, width, height, first_block_row, end_block_row);
      break;
    case EtcFormat::kEtc2Rgb8A1Bgra:
      DecodeBlocks<Rgb8A1BgraBlock, Steps<Rgb8A1BgraBlock>>(
          source, destination, width, height, first_block_row, end_block_row);
      break;
    case EtcFormat::kEtc2Rgba8Bgra:
      DecodeBlocks<Rgba8BgraBlock, Steps<Rgba8BgraBlock>>(
          source, destination, width, height, first_block_row, end_block_row);
      break;
  }
}

template <typename Block>
struct PairSteps;

#pragma clang attribute pop

#pragma clang attribute push(__attribute__((target("avx2"))), \
                             apply_to = function)

inline __m256i Load(const Bytes32& value) {
  return _mm256_load_si256(reinterpret_cast<const __m256i*>(value.at));
}

inline __m256i Wide(const Bytes16& value) {
  return _mm256_broadcastsi128_si256(Load(value));
}

inline __m256i Wide(const Words8& value) {
  return _mm256_broadcastsi128_si256(Load(value));
}

inline __m256i Join(__m128i low, __m128i high) {
  return _mm256_inserti128_si256(_mm256_castsi128_si256(low), high, 1);
}

inline __m256i JoinBlocks(const std::uint8_t* first,
                          const std::uint8_t* second) {
  return Join(LoadBlock(first), LoadBlock(second));
}

inline __m256i JoinBytes(const std::uint8_t* low, const std::uint8_t* high) {
  return Join(LoadBytes(low), LoadBytes(high));
}

struct ColorPair {
  __m256i r;
  __m256i g;
  __m256i b;
  __m256i a;
};

struct HalvesPair {
  __m256i low;
  __m256i high;
};

struct Targets {
  std::uint8_t* first;
  std::uint8_t* second;
  std::size_t stride;
};

inline void StoreRows(const Targets& targets, std::size_t y, __m256i row) {
  _mm_storeu_si128(
      reinterpret_cast<__m128i*>(targets.first + y * targets.stride),
      _mm256_castsi256_si128(row));
  _mm_storeu_si128(
      reinterpret_cast<__m128i*>(targets.second + y * targets.stride),
      _mm256_extracti128_si256(row, 1));
}

struct PlanesPair {
  __m256i x;
  __m256i y;
};

template <bool kPunchthrough>
__attribute__((always_inline)) inline void LookUpColorPair(
    PlanesPair planes, __m256i blocks, std::uint32_t first_control,
    std::uint32_t second_control, ColorPair* color) {
  if (kPunchthrough) {
    const __m256i keep = Join(Load(kKeptEntries[(first_control >> 1) & 1]),
                              Load(kKeptEntries[(second_control >> 1) & 1]));
    planes.x = _mm256_and_si256(planes.x, keep);
    planes.y = _mm256_and_si256(planes.y, keep);
  }
  const __m256i bit = Wide(kSelectorBit);
  const __m256i msb = _mm256_cmpeq_epi8(
      _mm256_and_si256(_mm256_shuffle_epi8(blocks, Wide(kMsbGather)), bit),
      bit);
  const __m256i lsb = _mm256_cmpeq_epi8(
      _mm256_and_si256(_mm256_shuffle_epi8(blocks, Wide(kLsbGather)), bit),
      bit);
  const __m256i index = _mm256_sub_epi8(
      _mm256_add_epi8(Join(Load(kSubBlocks[first_control & 1]),
                           Load(kSubBlocks[second_control & 1])),
                      _mm256_and_si256(msb, Wide(kTwos))),
      lsb);
  const __m256i upper = _mm256_or_si256(index, Wide(kEights));
  color->r = _mm256_shuffle_epi8(planes.x, index);
  color->g = _mm256_shuffle_epi8(planes.x, upper);
  color->b = _mm256_shuffle_epi8(planes.y, index);
  color->a = kPunchthrough ? _mm256_shuffle_epi8(planes.y, upper)
                           : _mm256_set1_epi8(-1);
}

template <bool kPunchthrough>
__attribute__((always_inline)) inline PlanesPair UsualPlanesPair(
    const std::uint8_t* first, const std::uint8_t* second) {
  const std::uint32_t first_control = first[3];
  const std::uint32_t second_control = second[3];
  const Words8* first_bases = BaseLanes<kPunchthrough>(first_control);
  const Words8* second_bases = BaseLanes<kPunchthrough>(second_control);
  const __m256i modifier =
      Join(Load(ModifierLanes<kPunchthrough>(first_control)),
           Load(ModifierLanes<kPunchthrough>(second_control)));
  PlanesPair planes;
  planes.x = _mm256_packus_epi16(
      _mm256_add_epi16(
          Join(Load(first_bases[first[0]]), Load(second_bases[second[0]])),
          modifier),
      _mm256_add_epi16(
          Join(Load(first_bases[first[1]]), Load(second_bases[second[1]])),
          modifier));
  planes.y = _mm256_packus_epi16(
      _mm256_add_epi16(
          Join(Load(first_bases[first[2]]), Load(second_bases[second[2]])),
          modifier),
      Wide(kOpaqueAlpha));
  return planes;
}

inline PlanesPair PaintPlanesPair(const Shape& shape, __m256i colors,
                                  __m256i distance) {
  PlanesPair planes;
  planes.x = _mm256_subs_epu8(
      _mm256_adds_epu8(_mm256_shuffle_epi8(colors, Wide(shape.base_x)),
                       _mm256_shuffle_epi8(distance, Wide(shape.raise_x))),
      _mm256_shuffle_epi8(distance, Wide(shape.lower_x)));
  planes.y = _mm256_subs_epu8(
      _mm256_adds_epu8(
          _mm256_or_si256(_mm256_shuffle_epi8(colors, Wide(shape.base_y)),
                          Wide(kAlphaPlane)),
          _mm256_shuffle_epi8(distance, Wide(shape.raise_y))),
      _mm256_shuffle_epi8(distance, Wide(shape.lower_y)));
  return planes;
}

inline PlanesPair TPlanesPair(__m256i blocks) {
  const __m256i high =
      _mm256_and_si256(_mm256_srli_epi16(blocks, 4), Wide(kLowNibble));
  const __m256i low = _mm256_and_si256(blocks, Wide(kLowNibble));
  const __m256i red =
      _mm256_or_si256(_mm256_shuffle_epi8(Wide(kTRedHigh), high),
                      _mm256_shuffle_epi8(Wide(kTRedLow), low));
  const __m256i colors = _mm256_or_si256(
      _mm256_shuffle_epi8(_mm256_unpacklo_epi8(high, low), Wide(kTNibbles)),
      _mm256_and_si256(red, Wide(kFirstByte)));
  return PaintPlanesPair(
      kTShape, _mm256_or_si256(_mm256_slli_epi16(colors, 4), colors),
      _mm256_srli_si256(_mm256_shuffle_epi8(Wide(kTDistance), low), 3));
}

inline PlanesPair HPlanesPair(const std::uint8_t* first,
                              const std::uint8_t* second) {
  const Paint first_paint = HPaint(first);
  const Paint second_paint = HPaint(second);
  return PaintPlanesPair(kHShape, Join(first_paint.colors, second_paint.colors),
                         Join(first_paint.distance, second_paint.distance));
}

template <bool kBgra>
inline void StoreColorPair(const ColorPair& color, const Targets& targets) {
  const __m256i first = kBgra ? color.b : color.r;
  const __m256i third = kBgra ? color.r : color.b;
  const __m256i rg_low = _mm256_unpacklo_epi8(first, color.g);
  const __m256i rg_high = _mm256_unpackhi_epi8(first, color.g);
  const __m256i ba_low = _mm256_unpacklo_epi8(third, color.a);
  const __m256i ba_high = _mm256_unpackhi_epi8(third, color.a);
  StoreRows(targets, 0, _mm256_unpacklo_epi16(rg_low, ba_low));
  StoreRows(targets, 1, _mm256_unpackhi_epi16(rg_low, ba_low));
  StoreRows(targets, 2, _mm256_unpacklo_epi16(rg_high, ba_high));
  StoreRows(targets, 3, _mm256_unpackhi_epi16(rg_high, ba_high));
}

inline __m256i EacIndicesPair(__m256i blocks, const EacGather& gather) {
  const __m256i low = _mm256_srli_epi16(
      _mm256_mullo_epi16(_mm256_shuffle_epi8(blocks, Load(gather.low_windows)),
                         Wide(kEacLowShifts)),
      13);
  const __m256i high = _mm256_srli_epi16(
      _mm256_mullo_epi16(_mm256_shuffle_epi8(blocks, Load(gather.high_windows)),
                         Wide(kEacHighShifts)),
      13);
  return _mm256_packus_epi16(low, high);
}

inline __m256i AlphaPair(const std::uint8_t* first, const std::uint8_t* second) {
  const __m256i blocks = JoinBlocks(first, second);
  const __m256i values = _mm256_add_epi16(
      _mm256_shuffle_epi8(blocks, Load(kEacLowerHalves.low_byte)),
      Join(Load(kEacLanes.alpha[first[1]]), Load(kEacLanes.alpha[second[1]])));
  return _mm256_shuffle_epi8(_mm256_packus_epi16(values, values),
                             EacIndicesPair(blocks, kEacLowerHalves));
}

template <bool kSigned>
inline HalvesPair ElevenPair(__m256i blocks, const EacGather& gather,
                             std::uint32_t first_control,
                             std::uint32_t second_control) {
  __m256i table;
  if (!kSigned) {
    const __m256i value = _mm256_min_epi16(
        _mm256_max_epi16(
            _mm256_add_epi16(
                _mm256_slli_epi16(
                    _mm256_shuffle_epi8(blocks, Load(gather.low_byte)), 3),
                Join(Load(kEacLanes.eleven[first_control]),
                     Load(kEacLanes.eleven[second_control]))),
            _mm256_setzero_si256()),
        Wide(kMaximum11));
    table = _mm256_or_si256(_mm256_slli_epi16(value, 5),
                            _mm256_srli_epi16(value, 6));
  } else {
    const __m256i base = _mm256_slli_epi16(
        _mm256_max_epi16(
            _mm256_srai_epi16(
                _mm256_shuffle_epi8(blocks, Load(gather.high_byte)), 8),
            Wide(kMinimumBase)),
        3);
    const __m256i value = _mm256_max_epi16(
        _mm256_min_epi16(
            _mm256_add_epi16(
                base, Join(Load(kEacLanes.signed_eleven[first_control]),
                           Load(kEacLanes.signed_eleven[second_control]))),
            Wide(kMaximum10)),
        Wide(kMinimum10));
    const __m256i magnitude = _mm256_abs_epi16(value);
    table = _mm256_sign_epi16(
        _mm256_or_si256(_mm256_slli_epi16(magnitude, 5),
                        _mm256_srli_epi16(magnitude, 5)),
        value);
  }
  const __m256i index = EacIndicesPair(blocks, gather);
  const __m256i doubled = _mm256_add_epi8(index, index);
  const __m256i next = _mm256_add_epi8(doubled, Wide(kOnes));
  return {_mm256_shuffle_epi8(table, _mm256_unpacklo_epi8(doubled, next)),
          _mm256_shuffle_epi8(table, _mm256_unpackhi_epi8(doubled, next))};
}

inline __m256i PlanarFieldPair(__m256i blocks, const PlanarGather& gather) {
  return _mm256_and_si256(
      _mm256_mulhi_epu16(_mm256_shuffle_epi8(blocks, Wide(gather.windows)),
                         Wide(gather.shift)),
      Wide(gather.mask));
}

inline __m256i ExpandPlanarPair(__m256i fields) {
  return _mm256_or_si256(_mm256_mullo_epi16(fields, Wide(kPlanarHighBits)),
                         _mm256_mulhi_epu16(fields, Wide(kPlanarLowBits)));
}

template <bool kAlpha, bool kBgra>
__attribute__((always_inline)) inline void StorePlanarPair(
    const std::uint8_t* first_in, const std::uint8_t* second_in,
    const Targets& targets) {
  constexpr std::size_t kOffset = kAlpha ? 8 : 0;
  const __m256i blocks = JoinBlocks(first_in + kOffset, second_in + kOffset);
  const __m256i expanded = ExpandPlanarPair(_mm256_or_si256(
      _mm256_or_si256(PlanarFieldPair(blocks, kPlanarFirst),
                      PlanarFieldPair(blocks, kPlanarSecond)),
      PlanarFieldPair(blocks, kPlanarThird)));
  const __m256i step_x =
      _mm256_sub_epi16(_mm256_srli_si256(expanded, 8), expanded);
  const __m256i step_y = _mm256_sub_epi16(
      ExpandPlanarPair(PlanarFieldPair(blocks, kPlanarDown)), expanded);
  const __m256i start = _mm256_add_epi16(_mm256_slli_epi16(expanded, 2),
                                         Wide(kPlanarRound[kAlpha ? 1 : 0]));
  const __m256i down2 = _mm256_unpacklo_epi64(step_y, step_y);
  __m256i left = _mm256_add_epi16(_mm256_unpacklo_epi64(start, start),
                                  _mm256_slli_si256(step_x, 8));
  const __m256i across2 = _mm256_unpacklo_epi64(step_x, step_x);
  __m256i right = _mm256_add_epi16(left, _mm256_add_epi16(across2, across2));
  __m256i alpha = _mm256_setzero_si256();
  if (kAlpha) {
    alpha = AlphaPair(first_in, second_in);
  }
  for (std::size_t y = 0; y < 4; ++y) {
    __m256i row = _mm256_packus_epi16(_mm256_srai_epi16(left, 2),
                                      _mm256_srai_epi16(right, 2));
    if (kAlpha) {
      row = _mm256_or_si256(row,
                            _mm256_shuffle_epi8(alpha, Wide(kAlphaToRow[y])));
    }
    if (kBgra) {
      row = _mm256_shuffle_epi8(row, Wide(kRedBlueSwap));
    }
    StoreRows(targets, y, row);
    left = _mm256_add_epi16(left, down2);
    right = _mm256_add_epi16(right, down2);
  }
}

template <typename Block>
struct PairOf;

template <bool kSigned>
struct PairOf<R11Block<kSigned>> {
  static void Decode(const std::uint8_t* in, std::uint8_t* out,
                     std::size_t stride) {
    const HalvesPair texels = ElevenPair<kSigned>(
        _mm256_broadcastsi128_si256(LoadBytes(in)), kEacSideBySide, in[1],
        in[9]);
    const __m256i top = _mm256_permute4x64_epi64(texels.low, 0xD8);
    const __m256i bottom = _mm256_permute4x64_epi64(texels.high, 0xD8);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out),
                     _mm256_castsi256_si128(top));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out + stride),
                     _mm256_extracti128_si256(top, 1));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 2 * stride),
                     _mm256_castsi256_si128(bottom));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 3 * stride),
                     _mm256_extracti128_si256(bottom, 1));
  }
};

template <bool kSigned>
struct PairOf<Rg11Block<kSigned>> {
  static void Decode(const std::uint8_t* in, std::uint8_t* out,
                     std::size_t stride) {
    const __m256i blocks =
        _mm256_loadu_si256(reinterpret_cast<const __m256i*>(in));
    const HalvesPair red =
        ElevenPair<kSigned>(blocks, kEacLowerHalves, in[1], in[17]);
    const HalvesPair green =
        ElevenPair<kSigned>(blocks, kEacUpperHalves, in[9], in[25]);
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(out),
                        _mm256_unpacklo_epi16(red.low, green.low));
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(out + stride),
                        _mm256_unpackhi_epi16(red.low, green.low));
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(out + 2 * stride),
                        _mm256_unpacklo_epi16(red.high, green.high));
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(out + 3 * stride),
                        _mm256_unpackhi_epi16(red.high, green.high));
  }
};

template <typename Block, typename Pair>
__attribute__((always_inline)) inline void EachPair(const std::uint8_t* in,
                                                    std::uint8_t* out,
                                                    std::size_t stride,
                                                    std::uint64_t blocks,
                                                    Pair pair) {
  constexpr std::size_t kStep = 4 * Block::kTexelBytes;
  while (blocks != 0) {
    const auto first = static_cast<std::size_t>(__builtin_ctzll(blocks));
    blocks &= blocks - 1;
    const auto second =
        blocks != 0 ? static_cast<std::size_t>(__builtin_ctzll(blocks)) : first;
    blocks &= blocks - 1;
    pair(in + first * Block::kBlockBytes, in + second * Block::kBlockBytes,
         Targets{out + first * kStep, out + second * kStep, stride});
  }
}

template <typename Block>
inline __m256i ControlFieldsPair(const std::uint8_t* low,
                                 const std::uint8_t* high) {
  if constexpr (Block::kAlpha) {
    return _mm256_or_si256(
        _mm256_shuffle_epi8(_mm256_unpackhi_epi64(JoinBytes(low, high),
                                                  JoinBytes(low + 16, high + 16)),
                            Wide(kGatherFirst)),
        _mm256_shuffle_epi8(_mm256_unpackhi_epi64(JoinBytes(low + 32, high + 32),
                                                  JoinBytes(low + 48, high + 48)),
                            Wide(kGatherSecond)));
  } else {
    return _mm256_or_si256(
        _mm256_shuffle_epi8(JoinBytes(low, high), Wide(kGatherFirst)),
        _mm256_shuffle_epi8(JoinBytes(low + 16, high + 16),
                            Wide(kGatherSecond)));
  }
}

struct KindLanesPair {
  __m256i t;
  __m256i h;
  __m256i planar;
};

template <bool kPunchthrough>
inline KindLanesPair KindsOfFieldsPair(__m256i fields) {
  const __m256i inside = _mm256_cmpeq_epi8(
      _mm256_and_si256(
          _mm256_shuffle_epi8(
              Wide(kOutsideNibbles.high),
              _mm256_and_si256(_mm256_srli_epi16(fields, 4), Wide(kLowNibble))),
          _mm256_shuffle_epi8(Wide(kOutsideNibbles.low),
                              _mm256_and_si256(fields, Wide(kLowNibble)))),
      _mm256_setzero_si256());
  const __m256i differential =
      kPunchthrough
          ? _mm256_set1_epi8(-1)
          : _mm256_srli_si256(
                _mm256_cmpeq_epi8(
                    _mm256_and_si256(fields, Wide(kDifferentialBits)),
                    Wide(kDifferentialBits)),
                12);
  const __m256i green_inside = _mm256_srli_si256(inside, 4);
  const __m256i red_inside = _mm256_and_si256(differential, inside);
  KindLanesPair kinds;
  kinds.t = _mm256_andnot_si256(inside, differential);
  kinds.h = _mm256_andnot_si256(green_inside, red_inside);
  kinds.planar = _mm256_andnot_si256(
      _mm256_srli_si256(inside, 8), _mm256_and_si256(red_inside, green_inside));
  return kinds;
}

inline std::uint64_t FirstDwordBitsPair(__m256i a, __m256i b, __m256i c,
                                        __m256i d) {
  return static_cast<std::uint32_t>(
      _mm256_movemask_epi8(_mm256_unpacklo_epi64(
          _mm256_unpacklo_epi32(a, b), _mm256_unpacklo_epi32(c, d))));
}

template <typename Block>
Kinds ClassifyPair(const std::uint8_t* in, std::size_t count) {
  std::uint64_t t = 0;
  std::uint64_t h = 0;
  std::uint64_t planar = 0;
  std::size_t i = 0;
  for (; i + 32 <= count; i += 32) {
    const std::uint8_t* at = in + i * Block::kBlockBytes;
    KindLanesPair lanes[4];
    for (std::size_t step = 0; step < 4; ++step) {
      lanes[step] = KindsOfFieldsPair<Block::kPunchthrough>(
          ControlFieldsPair<Block>(at + 4 * step * Block::kBlockBytes,
                                   at + (16 + 4 * step) * Block::kBlockBytes));
    }
    t |= FirstDwordBitsPair(lanes[0].t, lanes[1].t, lanes[2].t, lanes[3].t)
         << i;
    h |= FirstDwordBitsPair(lanes[0].h, lanes[1].h, lanes[2].h, lanes[3].h)
         << i;
    planar |= FirstDwordBitsPair(lanes[0].planar, lanes[1].planar,
                                 lanes[2].planar, lanes[3].planar)
              << i;
  }
  for (; i + 16 <= count; i += 16) {
    ClassifySixteen<Block>(in, i, &t, &h, &planar);
  }
  ClassifyEach<Block>(in, i, count, &t, &h, &planar);
  return MakeKinds(count, t, h, planar);
}

template <typename Block>
struct PairSteps {
  __attribute__((noinline)) static void Color(const std::uint8_t* in,
                                              std::uint8_t* out,
                                              std::size_t stride,
                                              std::size_t count) {
    const Kinds kinds = ClassifyPair<Block>(in, count);
    EachPair<Block>(in, out, stride, kinds.usual,
                    [](const std::uint8_t* first, const std::uint8_t* second,
                       const Targets& targets) {
                      StoreKindPair<kUsual>(first, second, targets);
                    });
    EachPair<Block>(in, out, stride, kinds.planar,
                    [](const std::uint8_t* first, const std::uint8_t* second,
                       const Targets& targets) {
                      StorePlanarPair<Block::kAlpha, Block::kBgra>(first, second, targets);
                    });
    EachPair<Block>(in, out, stride, kinds.t,
                    [](const std::uint8_t* first, const std::uint8_t* second,
                       const Targets& targets) {
                      StoreKindPair<kT>(first, second, targets);
                    });
    EachPair<Block>(in, out, stride, kinds.h,
                    [](const std::uint8_t* first, const std::uint8_t* second,
                       const Targets& targets) {
                      StoreKindPair<kH>(first, second, targets);
                    });
  }

  template <int kKind>
  __attribute__((always_inline)) static void StoreKindPair(
      const std::uint8_t* first, const std::uint8_t* second,
      const Targets& targets) {
    constexpr std::size_t kOffset = Block::kColorOffset;
    const std::uint8_t* first_color = first + kOffset;
    const std::uint8_t* second_color = second + kOffset;
    const __m256i blocks = JoinBlocks(first_color, second_color);
    PlanesPair planes;
    if constexpr (kKind == kUsual) {
      planes = UsualPlanesPair<Block::kPunchthrough>(first_color, second_color);
    } else if constexpr (kKind == kT) {
      planes = TPlanesPair(blocks);
    } else {
      planes = HPlanesPair(first_color, second_color);
    }
    ColorPair color;
    LookUpColorPair<Block::kPunchthrough>(planes, blocks, first_color[3],
                                          second_color[3], &color);
    if (Block::kAlpha) {
      color.a = AlphaPair(first, second);
    }
    StoreColorPair<Block::kBgra>(color, targets);
  }

  __attribute__((noinline)) static void Run(const std::uint8_t* in,
                                            std::uint8_t* out,
                                            std::size_t stride,
                                            std::size_t count) {
    constexpr std::size_t kStep = 4 * Block::kTexelBytes;
    std::size_t i = 0;
    for (; i + 2 <= count; i += 2) {
      PairOf<Block>::Decode(in + i * Block::kBlockBytes, out + i * kStep,
                            stride);
    }
    if (i < count) {
      Block::Decode(in + i * Block::kBlockBytes, out + i * kStep, stride);
    }
  }
};


#pragma clang attribute pop

}  // namespace

std::size_t EtcBlockBytes(EtcFormat format) {
  switch (format) {
    case EtcFormat::kEtc2Rgba8:
    case EtcFormat::kEtc2Rgba8Bgra:
    case EtcFormat::kEacRg11:
    case EtcFormat::kEacRg11Signed:
      return 16;
    default:
      return 8;
  }
}

std::size_t EtcDecodedTexelBytes(EtcFormat format) {
  switch (format) {
    case EtcFormat::kEacR11:
    case EtcFormat::kEacR11Signed:
      return 2;
    default:
      return 4;
  }
}

namespace {

constexpr std::uint64_t kBlocksPerBand = 1024;
constexpr std::uint64_t kParallelMinimumBlocks = 8192;
constexpr std::uint64_t kBlocksPerThread = 2048;
constexpr std::uint64_t kRowsJobCost = 16;

bool ImageFits(EtcFormat format, const std::uint8_t* source,
               std::size_t source_bytes, std::uint32_t width,
               std::uint32_t height, const std::uint8_t* destination,
               std::size_t destination_bytes) {
  if (source == nullptr || destination == nullptr || width == 0 ||
      height == 0) {
    return false;
  }
  const std::uint64_t blocks_wide = (static_cast<std::uint64_t>(width) + 3) / 4;
  const std::uint64_t blocks_high =
      (static_cast<std::uint64_t>(height) + 3) / 4;
  std::uint64_t source_need = 0;
  std::uint64_t destination_need = 0;
  return !__builtin_mul_overflow(blocks_wide * blocks_high,
                                 EtcBlockBytes(format), &source_need) &&
         source_need <= source_bytes &&
         !__builtin_mul_overflow(static_cast<std::uint64_t>(width) * height,
                                 EtcDecodedTexelBytes(format),
                                 &destination_need) &&
         destination_need <= destination_bytes;
}

}  // namespace

bool DecodeEtcImage(EtcFormat format, const std::uint8_t* source,
                    std::size_t source_bytes, std::uint32_t width,
                    std::uint32_t height, std::uint8_t* destination,
                    std::size_t destination_bytes) {
  return DecodeEtcImageBlockRows(format, source, source_bytes, width, height, 0,
                                 (height + 3) / 4, destination,
                                 destination_bytes);
}

namespace {

struct DecodeBand {
  EtcDecodeJob* job;
  std::uint32_t first_block_row;
  std::uint32_t block_row_count;
};

void RunBand(const DecodeBand& band) {
  const EtcDecodeJob& job = *band.job;
  if (job.rows != nullptr) {
    job.rows(job, band.first_block_row, band.block_row_count);
    return;
  }
  DecodeEtcImageBlockRows(job.format, job.source, job.source_bytes, job.width,
                          job.height, band.first_block_row,
                          band.block_row_count, job.destination,
                          job.destination_bytes);
}

struct DecodeBandQueue {
  const DecodeBand* bands = nullptr;
  std::size_t count = 0;
  std::atomic<std::size_t> next{0};
  std::atomic<std::size_t> done{0};
  std::mutex mutex;
  std::condition_variable completed;
  unsigned references = 0;

  void Run() {
    for (;;) {
      const std::size_t index = next.fetch_add(1, std::memory_order_relaxed);
      if (index >= count) {
        return;
      }
      RunBand(bands[index]);
      if (done.fetch_add(1, std::memory_order_release) + 1 == count) {
        std::lock_guard<std::mutex> lock(mutex);
        completed.notify_one();
      }
    }
  }
};

class DecodeWorkerPool {
 public:
  DecodeWorkerPool() {
    const unsigned hardware = std::max(1U, std::thread::hardware_concurrency());
    const unsigned limit = std::min(7U, hardware - 1);
    while (worker_count_ < limit) {
      if (pthread_create(&workers_[worker_count_], nullptr, Entry, this) != 0) {
        break;
      }
      ++worker_count_;
    }
  }

  ~DecodeWorkerPool() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stopping_ = true;
    }
    ready_.notify_all();
    for (unsigned index = 0; index < worker_count_; ++index) {
      pthread_join(workers_[index], nullptr);
    }
  }

  void Run(const DecodeBand* bands, std::size_t count, unsigned workers) {
    const unsigned helpers = std::min(workers, worker_count_);
    if (helpers == 0) {
      for (std::size_t index = 0; index < count; ++index) {
        RunBand(bands[index]);
      }
      return;
    }
    DecodeBandQueue* queue;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (idle_.empty()) {
        queue = &queues_.emplace_back();
      } else {
        queue = idle_.back();
        idle_.pop_back();
      }
      queue->bands = bands;
      queue->count = count;
      queue->next.store(0, std::memory_order_relaxed);
      queue->done.store(0, std::memory_order_relaxed);
      queue->references = helpers + 1;
      for (unsigned index = 0; index < helpers; ++index) {
        pending_.push_back(queue);
      }
    }
    ready_.notify_all();
    queue->Run();
    // don't wait on helpers that never showed up, a busy vm can leave them asleep for ms
    {
      std::lock_guard<std::mutex> lock(mutex_);
      for (auto it = pending_.begin(); it != pending_.end();) {
        if (*it == queue) {
          it = pending_.erase(it);
          --queue->references;
        } else {
          ++it;
        }
      }
    }
    if (queue->done.load(std::memory_order_acquire) != count) {
      std::unique_lock<std::mutex> lock(queue->mutex);
      queue->completed.wait(lock, [queue, count] {
        return queue->done.load(std::memory_order_acquire) == count;
      });
    }
    Release(queue);
  }

 private:
  static void* Entry(void* context) {
    static_cast<DecodeWorkerPool*>(context)->RunWorker();
    return nullptr;
  }

  void RunWorker() {
    for (;;) {
      DecodeBandQueue* queue;
      {
        std::unique_lock<std::mutex> lock(mutex_);
        ready_.wait(lock, [this] { return stopping_ || !pending_.empty(); });
        if (pending_.empty()) {
          return;
        }
        queue = pending_.front();
        pending_.pop_front();
      }
      queue->Run();
      Release(queue);
    }
  }

  void Release(DecodeBandQueue* queue) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (--queue->references == 0) {
      idle_.push_back(queue);
    }
  }

  std::mutex mutex_;
  std::condition_variable ready_;
  std::deque<DecodeBandQueue*> pending_;
  std::deque<DecodeBandQueue> queues_;
  std::vector<DecodeBandQueue*> idle_;
  std::array<pthread_t, 7> workers_{};
  unsigned worker_count_ = 0;
  bool stopping_ = false;
};

std::uint64_t ExtendedStateMask() {
  unsigned int low = 0;
  unsigned int high = 0;
  __asm__ volatile("xgetbv" : "=a"(low), "=d"(high) : "c"(0));
  return static_cast<std::uint64_t>(high) << 32 | low;
}

EtcCpuPath DetectEtcCpuPath() {
  unsigned int eax = 0;
  unsigned int ebx = 0;
  unsigned int ecx = 0;
  unsigned int edx = 0;
  if (__get_cpuid(1, &eax, &ebx, &ecx, &edx) == 0 || (ecx & bit_SSSE3) == 0) {
    return EtcCpuPath::kScalar;
  }
  if ((ecx & bit_OSXSAVE) == 0 || (ecx & bit_AVX) == 0 ||
      (ExtendedStateMask() & 6) != 6) {
    return EtcCpuPath::kSsse3;
  }
  return __get_cpuid_count(7, 0, &eax, &ebx, &ecx, &edx) != 0 &&
                 (ebx & bit_AVX2) != 0
             ? EtcCpuPath::kAvx2
             : EtcCpuPath::kSsse3;
}

}  // namespace

void DecodeEtcJobs(EtcDecodeJob* jobs, std::size_t count,
                   unsigned worker_count) {
  if (jobs == nullptr) {
    return;
  }
  std::vector<DecodeBand> bands;
  std::uint64_t work = 0;
  for (std::size_t index = 0; index < count; ++index) {
    EtcDecodeJob& job = jobs[index];
    job.ok =
        job.rows != nullptr
            ? job.source != nullptr && job.destination != nullptr &&
                  job.width != 0 && job.height != 0
            : ImageFits(job.format, job.source, job.source_bytes, job.width,
                        job.height, job.destination, job.destination_bytes);
    if (!job.ok) {
      continue;
    }
    const std::uint32_t blocks_wide =
        (static_cast<std::uint64_t>(job.width) + 3) / 4;
    const std::uint32_t blocks_high =
        (static_cast<std::uint64_t>(job.height) + 3) / 4;
    const std::uint64_t cost = job.rows != nullptr ? kRowsJobCost : 1;
    const std::uint32_t rows_per_band = static_cast<std::uint32_t>(
        std::max<std::uint64_t>(1, kBlocksPerBand / cost / blocks_wide));
    for (std::uint32_t row = 0; row < blocks_high; row += rows_per_band) {
      bands.push_back(
          {&job, row, std::min(rows_per_band, blocks_high - row)});
    }
    work += cost * blocks_wide * blocks_high;
  }

  const std::size_t threads =
      work < kParallelMinimumBlocks
          ? 1
          : std::min<std::size_t>(
                {std::max(worker_count, 1U), bands.size(),
                 static_cast<std::size_t>(work / kBlocksPerThread)});
  if (threads <= 1) {
    for (const DecodeBand& band : bands) {
      RunBand(band);
    }
  } else {
    static DecodeWorkerPool& pool = *new DecodeWorkerPool;
    pool.Run(bands.data(), bands.size(), static_cast<unsigned>(threads - 1));
  }
}

EtcCpuPath BestEtcCpuPath() {
  static const EtcCpuPath path = DetectEtcCpuPath();
  return path;
}

bool DecodeEtcImageBlockRows(EtcFormat format, const std::uint8_t* source,
                             std::size_t source_bytes, std::uint32_t width,
                             std::uint32_t height,
                             std::uint32_t first_block_row,
                             std::uint32_t block_row_count,
                             std::uint8_t* destination,
                             std::size_t destination_bytes) {
  return DecodeEtcImageBlockRows(BestEtcCpuPath(), format, source,
                                 source_bytes, width, height, first_block_row,
                                 block_row_count, destination,
                                 destination_bytes);
}

bool DecodeEtcImageBlockRows(EtcCpuPath path, EtcFormat format,
                             const std::uint8_t* source,
                             std::size_t source_bytes, std::uint32_t width,
                             std::uint32_t height,
                             std::uint32_t first_block_row,
                             std::uint32_t block_row_count,
                             std::uint8_t* destination,
                             std::size_t destination_bytes) {
  if (!ImageFits(format, source, source_bytes, width, height, destination,
                 destination_bytes)) {
    return false;
  }
  const std::uint64_t blocks_wide = (static_cast<std::uint64_t>(width) + 3) / 4;
  const std::uint64_t blocks_high =
      (static_cast<std::uint64_t>(height) + 3) / 4;
  const std::uint64_t end_block_row =
      static_cast<std::uint64_t>(first_block_row) + block_row_count;
  if (end_block_row > blocks_high) {
    return false;
  }
  const EtcCpuPath best = BestEtcCpuPath();
  if (path >= EtcCpuPath::kAvx2 && best == EtcCpuPath::kAvx2) {
    DecodeFormat<PairSteps>(format, source, destination, width, height,
                            first_block_row, end_block_row);
    return true;
  }
  if (path >= EtcCpuPath::kSsse3 && best >= EtcCpuPath::kSsse3) {
    DecodeFormat<SingleSteps>(format, source, destination, width, height,
                              first_block_row, end_block_row);
    return true;
  }
  const std::size_t texel_bytes = EtcDecodedTexelBytes(format);
  const std::size_t block_bytes = EtcBlockBytes(format);

  const bool is_signed = format == EtcFormat::kEacR11Signed ||
                         format == EtcFormat::kEacRg11Signed;
  const std::size_t stride = static_cast<std::size_t>(width) * texel_bytes;
  for (std::uint64_t by = first_block_row; by < end_block_row; ++by) {
    const std::uint32_t rows = static_cast<std::uint32_t>(
        std::min<std::uint64_t>(4, height - by * 4));
    const std::uint8_t* block = source + by * blocks_wide * block_bytes;
    std::uint8_t* target = destination + by * 4 * stride;
    for (std::uint64_t bx = 0; bx < blocks_wide;
         ++bx, block += block_bytes, target += 4 * texel_bytes) {
      const std::uint32_t columns = static_cast<std::uint32_t>(
          std::min<std::uint64_t>(4, width - bx * 4));
      std::uint32_t wide[16];
      std::uint16_t narrow[16];
      std::uint16_t second[16];
      switch (format) {
        case EtcFormat::kEtc2Rgb8:
          DecodeRgbBlock(block, false, wide);
          StoreBlock(wide, target, stride, columns, rows);
          break;
        case EtcFormat::kEtc2Rgb8A1:
          DecodeRgbBlock(block, true, wide);
          StoreBlock(wide, target, stride, columns, rows);
          break;
        case EtcFormat::kEtc2Rgba8:
          DecodeRgbBlock(block + 8, false, wide);
          DecodeAlphaBlock(block, wide);
          StoreBlock(wide, target, stride, columns, rows);
          break;
        case EtcFormat::kEtc2Rgb8Bgra:
        case EtcFormat::kEtc2Rgb8A1Bgra:
          DecodeRgbBlock(block, format == EtcFormat::kEtc2Rgb8A1Bgra, wide);
          SwapRedBlue(wide);
          StoreBlock(wide, target, stride, columns, rows);
          break;
        case EtcFormat::kEtc2Rgba8Bgra:
          DecodeRgbBlock(block + 8, false, wide);
          DecodeAlphaBlock(block, wide);
          SwapRedBlue(wide);
          StoreBlock(wide, target, stride, columns, rows);
          break;
        case EtcFormat::kEacR11:
        case EtcFormat::kEacR11Signed:
          DecodeR11Block(block, is_signed, narrow);
          StoreBlock(narrow, target, stride, columns, rows);
          break;
        case EtcFormat::kEacRg11:
        case EtcFormat::kEacRg11Signed:
          DecodeR11Block(block, is_signed, narrow);
          DecodeR11Block(block + 8, is_signed, second);
          for (int texel = 0; texel < 16; ++texel) {
            wide[texel] = narrow[texel] |
                          static_cast<std::uint32_t>(second[texel]) << 16;
          }
          StoreBlock(wide, target, stride, columns, rows);
          break;
      }
    }
  }
  return true;
}

}  // namespace blox7::graphics
