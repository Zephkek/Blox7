#include <elf.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

#include "runtime/roblox_code_site.h"
#include "runtime/roblox_hardware_cursor.h"
#include "window/hardware_cursor.h"

namespace {

using blox7::runtime::CursorFrame;
using blox7::runtime::FindCursorFrame;
using blox7::runtime::HandCursorToWindows;
using blox7::runtime::ReadRobloxImage;
using blox7::runtime::RobloxImage;

constexpr char kAnchor[] = "[FLog::CursorCache] Invalid asset ID: %s";
constexpr std::size_t kImageSize = 0x40000;
constexpr std::size_t kHeaderAt = 0x200;
constexpr std::size_t kStringAt = 0x1000;
constexpr std::size_t kFramesAt = 0x2000;
constexpr std::size_t kFunctionAt = 0x4000;
constexpr std::size_t kNextAt = 0x4400;
constexpr std::size_t kSetterAt = 0x5000;
constexpr std::uint32_t kFlags = 0x1e8;
constexpr std::uint32_t kCursor = 0x1c8;
constexpr std::uint8_t kId[20] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09,
                                  0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10, 0x11, 0x12, 0x13};
const std::string kIdText = "000102030405060708090a0b0c0d0e0f10111213";

int g_failures = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

std::string Hex(std::uintptr_t value) {
  char text[32];
  std::snprintf(text, sizeof text, "%zx", static_cast<std::size_t>(value));
  return text;
}

double Now() {
  timespec t{};
  clock_gettime(CLOCK_MONOTONIC, &t);
  return static_cast<double>(t.tv_sec) * 1e3 + static_cast<double>(t.tv_nsec) / 1e6;
}

struct Region {
  std::uint8_t* base = nullptr;
  std::size_t size = 0;
  Region() = default;
  Region(const Region&) = delete;
  Region& operator=(const Region&) = delete;
  ~Region() {
    if (base != nullptr) munmap(base, size);
  }
};

bool Load(const std::string& path, Region* out) {
  std::ifstream input(path, std::ios::binary);
  const std::string file((std::istreambuf_iterator<char>(input)), {});
  if (file.size() < sizeof(Elf64_Ehdr)) return false;
  Elf64_Ehdr header;
  std::memcpy(&header, file.data(), sizeof header);
  std::size_t end = 0;
  for (std::size_t i = 0; i < header.e_phnum; ++i) {
    Elf64_Phdr segment;
    std::memcpy(&segment, file.data() + header.e_phoff + i * sizeof segment, sizeof segment);
    if (segment.p_type == PT_LOAD && segment.p_vaddr + segment.p_memsz > end) {
      end = segment.p_vaddr + segment.p_memsz;
    }
  }
  const std::size_t size = (end + 0xfff) & ~std::size_t{0xfff};
  void* p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED) return false;
  out->base = static_cast<std::uint8_t*>(p);
  out->size = size;
  for (std::size_t i = 0; i < header.e_phnum; ++i) {
    Elf64_Phdr segment;
    std::memcpy(&segment, file.data() + header.e_phoff + i * sizeof segment, sizeof segment);
    if (segment.p_type == PT_LOAD && segment.p_offset + segment.p_filesz <= file.size()) {
      std::memcpy(out->base + segment.p_vaddr, file.data() + segment.p_offset, segment.p_filesz);
    }
  }
  return mprotect(out->base, out->size, PROT_READ | PROT_EXEC) == 0;
}

void RealFile(const std::string& arg) {
  const std::size_t equals = arg.find('=');
  const std::string path = equals == std::string::npos ? arg : arg.substr(0, equals);
  Region region;
  if (!Load(path, &region)) {
    Expect(false, "load " + path);
    return;
  }
  const std::optional<RobloxImage> image = ReadRobloxImage(reinterpret_cast<std::uintptr_t>(region.base));
  if (!image) {
    Expect(false, "elf image " + path);
    return;
  }
  const double start = Now();
  const std::optional<CursorFrame> frame = FindCursorFrame(*image, std::nullopt);
  const double took = Now() - start;
  std::string found = "none";
  if (frame) {
    found = "+0x" + Hex(frame->entry) + " prologue " + std::to_string(frame->prologue) + " flags 0x" +
            Hex(frame->flags) + "&" + std::to_string(frame->hardware_bit) + " cursor 0x" + Hex(frame->cursor);
  }
  std::printf("      %s: %s, %.1f ms\n", path.c_str(), found.c_str(), took);
  if (equals != std::string::npos) {
    Expect(frame && "+0x" + Hex(frame->entry) + ":" + Hex(frame->flags) + ":" + Hex(frame->cursor) ==
                        "+0x" + arg.substr(equals + 1),
           "cursor frame of " + path + " is +0x" + arg.substr(equals + 1));
  } else {
    Expect(frame.has_value() && frame->prologue == 12 && frame->hardware_bit == 2 &&
               frame->cursor + 0x20 == frame->flags,
           "cursor frame of " + path);
  }
  if (!frame) return;
  const std::optional<CursorFrame> cached = FindCursorFrame(*image, frame->entry);
  Expect(cached && cached->flags == frame->flags && cached->cursor == frame->cursor &&
             cached->prologue == frame->prologue,
         "cached entry reads the same frame");
  Expect(!FindCursorFrame(*image, frame->entry + 1), "an entry one byte off is refused");
  Expect(!FindCursorFrame(*image, frame->entry - 0x40), "an entry before the function is refused");
}

void Put(std::vector<std::uint8_t>* code, std::initializer_list<std::uint8_t> bytes) {
  code->insert(code->end(), bytes);
}

void Put32(std::vector<std::uint8_t>* code, std::uint32_t value) {
  for (int i = 0; i < 4; ++i) code->push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}

void PutRel32(std::vector<std::uint8_t>* code, std::size_t function, std::size_t target) {
  const auto next = static_cast<std::int64_t>(function + code->size() + 4);
  Put32(code, static_cast<std::uint32_t>(static_cast<std::int64_t>(target) - next));
}

enum class Damage {
  kNone,
  kNoPushes,
  kOneTest,
  kTestsDisagree,
  kTestWithoutJump,
  kNoSetter,
  kTwoSetters,
  kTwoAnchors,
  kNoAnchorUse,
  kNoFrameTable,
  kWideFrameTable,
};

struct Fake {
  Region region;
  std::uintptr_t function = 0;
};

std::vector<std::uint8_t> FakeFunction(Damage damage) {
  std::vector<std::uint8_t> code;
  if (damage == Damage::kNoPushes) {
    Put(&code, {0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x30, 0x90, 0x90, 0x90, 0x90});
  } else {
    Put(&code, {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53});
  }
  Put(&code, {0x48, 0x83, 0xec, 0x08});
  Put(&code, {0x49, 0x89, 0xfe});
  Put(&code, {0x41, 0xf6, 0x86});
  Put32(&code, kFlags);
  Put(&code, {0x02});
  if (damage == Damage::kTestWithoutJump) {
    Put(&code, {0x90, 0x90});
  } else {
    Put(&code, {0x74, 0x00});
  }
  if (damage != Damage::kOneTest) {
    Put(&code, {0x41, 0xf6, 0x86});
    Put32(&code, damage == Damage::kTestsDisagree ? kFlags + 8 : kFlags);
    Put(&code, {0x02, 0x0f, 0x85, 0x00, 0x00, 0x00, 0x00});
  }
  Put(&code, {0x41, 0x0f, 0xb6, 0x86});
  Put32(&code, kFlags);
  Put(&code, {0x48, 0x83, 0xc4, 0x08, 0x5b, 0x41, 0x5c, 0x41, 0x5d, 0x41, 0x5e, 0x41, 0x5f, 0x5d, 0xc3});
  if (damage != Damage::kNoAnchorUse) {
    Put(&code, {0x48, 0x8d, 0x15});
    PutRel32(&code, kFunctionAt, kStringAt);
  }
  if (damage != Damage::kNoSetter) {
    Put(&code, {0xe8});
    PutRel32(&code, kFunctionAt, kSetterAt);
    Put(&code, {0xe8});
    PutRel32(&code, kFunctionAt, damage == Damage::kTwoSetters ? kSetterAt + 0x40 : kSetterAt);
  }
  Put(&code, {0xcc, 0xcc, 0xcc, 0xcc});
  return code;
}

bool MakeFake(Damage damage, Fake* fake) {
  void* p = mmap(nullptr, kImageSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED) return false;
  fake->region.base = static_cast<std::uint8_t*>(p);
  fake->region.size = kImageSize;
  std::uint8_t* base = fake->region.base;
  std::memset(base + 0x800, 0xcc, kImageSize - 0x800);
  auto* header = reinterpret_cast<Elf64_Ehdr*>(base);
  std::memcpy(header->e_ident, ELFMAG, SELFMAG);
  header->e_ident[EI_CLASS] = ELFCLASS64;
  header->e_ident[EI_DATA] = ELFDATA2LSB;
  header->e_ident[EI_VERSION] = EV_CURRENT;
  header->e_type = ET_DYN;
  header->e_machine = EM_X86_64;
  header->e_phoff = sizeof(Elf64_Ehdr);
  header->e_phentsize = sizeof(Elf64_Phdr);
  header->e_phnum = damage == Damage::kNoFrameTable ? 2 : 3;
  auto* segments = reinterpret_cast<Elf64_Phdr*>(base + header->e_phoff);
  segments[0].p_type = PT_LOAD;
  segments[0].p_flags = PF_R | PF_X;
  segments[0].p_filesz = segments[0].p_memsz = kImageSize;
  segments[1].p_type = PT_NOTE;
  segments[1].p_flags = PF_R;
  segments[1].p_vaddr = kHeaderAt;
  segments[1].p_filesz = sizeof(Elf64_Nhdr) + 4 + sizeof kId;
  const Elf64_Nhdr note{4, sizeof kId, NT_GNU_BUILD_ID};
  std::memcpy(base + kHeaderAt, &note, sizeof note);
  std::memcpy(base + kHeaderAt + sizeof note, "GNU", 4);
  std::memcpy(base + kHeaderAt + sizeof note + 4, kId, sizeof kId);
  segments[2].p_type = PT_GNU_EH_FRAME;
  segments[2].p_flags = PF_R;
  segments[2].p_vaddr = kFramesAt;
  segments[2].p_filesz = 12 + 3 * 8;
  std::uint8_t* frames = base + kFramesAt;
  frames[0] = 1;
  frames[1] = 0x1b;
  frames[2] = 0x03;
  frames[3] = damage == Damage::kWideFrameTable ? 0x3c : 0x3b;
  const std::uint32_t count = 3;
  std::memcpy(frames + 8, &count, sizeof count);
  const std::int32_t starts[3] = {static_cast<std::int32_t>(kFunctionAt - kFramesAt),
                                  static_cast<std::int32_t>(kNextAt - kFramesAt),
                                  static_cast<std::int32_t>(kSetterAt - kFramesAt)};
  for (int i = 0; i < 3; ++i) std::memcpy(frames + 12 + i * 8, &starts[i], sizeof starts[i]);
  base[kStringAt - 1] = 0;
  std::memcpy(base + kStringAt, kAnchor, sizeof kAnchor);
  if (damage == Damage::kTwoAnchors) {
    base[kStringAt + 0x100 - 1] = 0;
    std::memcpy(base + kStringAt + 0x100, kAnchor, sizeof kAnchor);
  }
  const std::vector<std::uint8_t> code = FakeFunction(damage);
  std::memcpy(base + kFunctionAt, code.data(), code.size());
  const std::uint8_t setter[] = {0x48, 0x8b, 0x87, 0xc8, 0x01, 0x00, 0x00, 0x48, 0x3b, 0x06, 0xc3};
  std::memcpy(base + kSetterAt, setter, sizeof setter);
  std::memcpy(base + kSetterAt + 0x40, setter, sizeof setter);
  fake->function = kFunctionAt;
  return mprotect(base, kImageSize, PROT_READ | PROT_EXEC) == 0;
}

void Synthetic() {
  struct Case {
    Damage damage;
    bool found;
    const char* what;
  };
  const Case cases[] = {
      {Damage::kNone, true, "fake frame: found from its message"},
      {Damage::kNoPushes, false, "prologue without pushes to move: refused"},
      {Damage::kOneTest, false, "one hardware flag test: refused"},
      {Damage::kTestsDisagree, false, "flag tests on two fields: refused"},
      {Damage::kTestWithoutJump, false, "flag test without a branch after it: not counted"},
      {Damage::kNoSetter, false, "no cursor setter call: refused"},
      {Damage::kTwoSetters, false, "two different setters: refused"},
      {Damage::kTwoAnchors, false, "message twice: refused"},
      {Damage::kNoAnchorUse, false, "message never loaded: refused"},
      {Damage::kNoFrameTable, false, "no eh_frame_hdr: refused"},
      {Damage::kWideFrameTable, false, "eh_frame_hdr table in another encoding: refused"},
  };
  for (const Case& c : cases) {
    Fake fake;
    if (!MakeFake(c.damage, &fake)) {
      Expect(false, std::string("map ") + c.what);
      continue;
    }
    const std::optional<RobloxImage> image = ReadRobloxImage(reinterpret_cast<std::uintptr_t>(fake.region.base));
    const std::optional<CursorFrame> frame = image ? FindCursorFrame(*image, std::nullopt) : std::nullopt;
    const bool right = frame && frame->entry == kFunctionAt && frame->prologue == 12 && frame->flags == kFlags &&
                       frame->hardware_bit == 2 && frame->cursor == kCursor;
    Expect(c.found ? right : !frame, c.what);
  }
}

std::string ReadText(const std::string& path) {
  std::ifstream input(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(input), {});
}

void Hooked(const std::string& dir) {
  Fake fake;
  if (!MakeFake(Damage::kNone, &fake)) {
    Expect(false, "map the fake frame for the hook");
    return;
  }
  const std::string cache = dir + "/hardware-cursor";
  std::error_code ignored;
  std::filesystem::remove(cache, ignored);
  const auto base = reinterpret_cast<std::uintptr_t>(fake.region.base);
  HandCursorToWindows(base, cache);
  Expect(blox7::window::HardwareCursorHooked(), "hook installed on the fake frame");
  Expect(fake.region.base[kFunctionAt] == 0x48 && fake.region.base[kFunctionAt + 1] == 0xb8 &&
             fake.region.base[kFunctionAt + 10] == 0xff && fake.region.base[kFunctionAt + 11] == 0xe0 &&
             fake.region.base[kFunctionAt + 12] == 0x53 && fake.region.base[kFunctionAt + 13] == 0x48,
         "entry is a 12-byte absolute jump, push rbx and the rest untouched");
  Expect(ReadText(cache) == "1 " + kIdText + " " + Hex(kFunctionAt) + "\n", "entry cached under the build id");

  struct Picture {
    std::int32_t channels;
    std::vector<std::uint8_t> pixels;
    std::vector<std::uint8_t> cursor;
  };
  const auto make = [](std::int32_t channels) {
    Picture p{channels, std::vector<std::uint8_t>(16 * 8 * static_cast<std::size_t>(channels)),
              std::vector<std::uint8_t>(0x40, 0)};
    for (std::size_t i = 0; i < p.pixels.size(); ++i) p.pixels[i] = static_cast<std::uint8_t>(i * 7 + channels);
    const std::uint8_t* data = p.pixels.data();
    const std::int32_t fields[4] = {channels, 16, 8, 1};
    std::memcpy(p.cursor.data() + 0x28, &data, sizeof data);
    std::memcpy(p.cursor.data() + 0x30, fields, sizeof fields);
    return p;
  };
  const auto rgba = [](const Picture& p) {
    std::vector<std::uint8_t> out;
    for (std::size_t i = 0; i < 16 * 8; ++i) {
      const std::uint8_t* in = p.pixels.data() + i * static_cast<std::size_t>(p.channels);
      const bool gray = p.channels < 3;
      out.push_back(in[0]);
      out.push_back(gray ? in[0] : in[1]);
      out.push_back(gray ? in[0] : in[2]);
      out.push_back(p.channels == 2 ? in[1] : p.channels == 4 ? in[3] : 0xff);
    }
    return out;
  };
  Picture color = make(4);
  Picture gray_alpha = make(2);
  Picture gray = make(1);
  Picture rgb = make(3);
  Picture odd = make(4);
  const std::int32_t five = 5;
  std::memcpy(odd.cursor.data() + 0x30, &five, sizeof five);

  std::vector<std::uint8_t> service(0x400, 0);
  const auto point = [&](Picture* p) {
    void* at = p != nullptr ? p->cursor.data() : nullptr;
    std::memcpy(service.data() + kCursor, &at, sizeof at);
  };
  point(&color);
  service[kFlags] = 0x41;

  using Frame = int (*)(void*, void*);
  const auto frame = reinterpret_cast<Frame>(base + kFunctionAt);
  std::uint64_t seen = 0;
  blox7::window::HardwareCursorPicture picture;
  blox7::window::TakeHardwareCursor(&seen, &picture);

  blox7::window::AllowHardwareCursor(true);
  const int flags = frame(service.data(), nullptr);
  Expect(flags == 0x43, "allowed: the frame sees the hardware bit set and the other bits kept");
  Expect(blox7::window::TakeHardwareCursor(&seen, &picture) && picture.width == 16 && picture.height == 8 &&
             picture.rgba == color.pixels,
         "allowed: Roblox's rgba cursor picture reaches the window as it is");
  frame(service.data(), nullptr);
  Expect(!blox7::window::TakeHardwareCursor(&seen, &picture), "same cursor next frame: nothing new posted");

  blox7::window::AllowHardwareCursor(false);
  Expect(frame(service.data(), nullptr) == 0x41, "captured: the frame sees the hardware bit cleared");
  Expect(blox7::window::TakeHardwareCursor(&seen, &picture) && picture.rgba.empty(),
         "captured: the window is told there is no Windows cursor");

  blox7::window::AllowHardwareCursor(true);
  frame(service.data(), nullptr);
  Expect(blox7::window::TakeHardwareCursor(&seen, &picture) && picture.width == 16,
         "released: the picture comes back");

  const struct {
    Picture* picture;
    const char* what;
  } converted[] = {{&gray_alpha, "gray and alpha picture (the stock cursors) becomes rgba"},
                   {&gray, "gray picture becomes opaque rgba"},
                   {&rgb, "rgb picture becomes opaque rgba"}};
  for (const auto& c : converted) {
    point(c.picture);
    frame(service.data(), nullptr);
    Expect(blox7::window::TakeHardwareCursor(&seen, &picture) && picture.rgba == rgba(*c.picture), c.what);
  }

  point(nullptr);
  frame(service.data(), nullptr);
  Expect(blox7::window::TakeHardwareCursor(&seen, &picture) && picture.rgba.empty(),
         "Roblox hides its cursor: no Windows cursor");

  point(&odd);
  Expect(frame(service.data(), nullptr) == 0x41, "picture in an unknown layout: Roblox draws this frame already");
  Expect(blox7::window::TakeHardwareCursor(&seen, &picture) && picture.rgba.empty(),
         "picture in an unknown layout: no Windows cursor");
  point(&color);
  Expect(frame(service.data(), nullptr) == 0x41, "after an unknown layout Roblox draws the cursor for good");

  blox7::window::AllowHardwareCursor(true);
  Expect(blox7::window::HardwareCursorAllowed(), "allowed before the window refuses");
  blox7::window::RefuseHardwareCursor();
  blox7::window::AllowHardwareCursor(true);
  Expect(!blox7::window::HardwareCursorAllowed(), "a window that cannot make the cursor keeps Roblox drawing it");
}


void Scaling() {
  blox7::window::HardwareCursorPicture picture;
  picture.width = 64;
  picture.height = 64;
  picture.rgba.assign(64 * 64 * 4, 0);
  for (int y = 20; y < 44; ++y) {
    for (int x = 20; x < 44; ++x) {
      std::uint8_t* p = picture.rgba.data() + (y * 64 + x) * 4;
      p[0] = p[1] = p[2] = p[3] = 255;
    }
  }
  const auto same = blox7::window::ScaleHardwareCursor(picture, 1.0f);
  Expect(same.width == 64 && same.rgba == picture.rgba, "scale 1: picture unchanged");
  const float bad[] = {0.0f, -1.0f, std::nanf("")};
  bool untouched = true;
  for (float scale : bad) untouched = untouched && blox7::window::ScaleHardwareCursor(picture, scale).width == 64;
  Expect(untouched, "zero, negative or nan scale: picture unchanged");
  const auto big = blox7::window::ScaleHardwareCursor(picture, 1.5f);
  Expect(big.width == 96 && big.height == 96 && big.rgba.size() == 96u * 96 * 4, "scale 1.5: 64x64 becomes 96x96");
  bool white = true;
  bool clear = true;
  bool soft = false;
  for (int i = 0; i < 96 * 96; ++i) {
    const std::uint8_t* p = big.rgba.data() + i * 4;
    if (p[3] > 0) white = white && p[0] == 255 && p[1] == 255 && p[2] == 255;
    const int x = i % 96;
    const int y = i / 96;
    if (x < 20 || x > 76 || y < 20 || y > 76) clear = clear && p[3] == 0;
    soft = soft || (p[3] > 0 && p[3] < 255);
  }
  Expect(white, "scale 1.5: edges keep their color, no dark fringe");
  Expect(clear, "scale 1.5: transparent stays transparent");
  Expect(soft, "scale 1.5: edges are blended");
  const std::uint8_t* middle = big.rgba.data() + (48 * 96 + 48) * 4;
  Expect(middle[3] == 255, "scale 1.5: the middle stays opaque");
  const auto twice = blox7::window::ScaleHardwareCursor(picture, 2.0f);
  Expect(twice.width == 128 && twice.height == 128, "scale 2: 128x128");
  blox7::window::HardwareCursorPicture none;
  Expect(blox7::window::ScaleHardwareCursor(none, 1.5f).rgba.empty(), "no picture stays no picture");
}
}  // namespace

int main(int argc, char** argv) {
  Synthetic();
  Scaling();
  std::string cache_dir;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg.rfind("--cache=", 0) == 0) {
      cache_dir = arg.substr(8);
      continue;
    }
    RealFile(arg);
  }
  if (!cache_dir.empty()) Hooked(cache_dir);
  std::printf("%s\n", g_failures == 0 ? "all passed" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
