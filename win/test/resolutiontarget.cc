#include <elf.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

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

#include "runtime/roblox_resolution_target.h"

namespace {

using blox7::runtime::FindFrameCapTarget;
using blox7::runtime::IsFrameCapTarget;
using blox7::runtime::KeepResolutionOffFrameCap;

const std::uint8_t kSite751[] = {
    0x48, 0x89, 0xdf, 0xe8, 0x40, 0xa4, 0x04, 0xfd, 0xf3, 0x44, 0x0f, 0x5a,
    0xc0, 0x48, 0x63, 0x43, 0x54, 0x48, 0x6b, 0xc0, 0x38, 0xf2, 0x44, 0x0f,
    0x10, 0x8c, 0x03, 0x08, 0x04, 0x00, 0x00, 0x45, 0x84, 0xff, 0x0f, 0x84,
    0xd6, 0x00, 0x00, 0x00, 0xf3, 0x0f, 0x11, 0x45, 0xa4, 0xf2, 0x44, 0x0f,
    0x11, 0x8d, 0x78, 0xff, 0xff, 0xff, 0xf2, 0x44, 0x0f, 0x11, 0x85, 0x70,
    0xff, 0xff, 0xff, 0xe8, 0x2d, 0xee, 0xdc, 0xfc, 0x4c, 0x8d, 0x7d, 0xb8,
    0x4c, 0x89, 0xff, 0x48, 0x89, 0xc6, 0xe8, 0x5d, 0x29, 0x98, 0x01, 0xf2,
    0x41, 0x0f, 0x10, 0x47, 0x10, 0x41, 0x8b, 0x47, 0x04, 0x85, 0xc0, 0x74,
    0x1e, 0x89, 0xc0, 0x0f, 0x57, 0xc9, 0xf2, 0x48, 0x0f, 0x2a, 0xc8, 0xf2,
    0x0f, 0x10, 0x15, 0x1d, 0x26, 0x18, 0xfb, 0xf2, 0x0f, 0x5e, 0xd1, 0xf2,
    0x0f, 0x5f, 0xd0, 0x66, 0x0f, 0x28,
};
constexpr std::size_t kLevel = 17;
constexpr std::size_t kTest = 31;
constexpr std::size_t kJump = 34;
constexpr std::size_t kLoad = 107;
constexpr std::size_t kDivide = kLoad + 8;
constexpr std::size_t kLarger = kDivide + 4;

constexpr std::size_t kSize = 0x10000;
constexpr std::size_t kAt = 0x1000;
constexpr std::size_t kConstant = 0x3000;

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

std::vector<std::uint8_t> Noise(std::size_t size) {
  std::vector<std::uint8_t> bytes(size);
  std::uint64_t state = 0x9e3779b97f4a7c15ull;
  for (auto& byte : bytes) {
    state = state * 6364136223846793005ull + 1442695040888963407ull;
    byte = static_cast<std::uint8_t>(state >> 56);
  }
  return bytes;
}

void PutSite(std::vector<std::uint8_t>* bytes, std::size_t at, std::size_t constant, double value) {
  std::memcpy(bytes->data() + at, kSite751, sizeof kSite751);
  std::memcpy(bytes->data() + constant, &value, sizeof value);
  const auto distance = static_cast<std::int32_t>(constant - (at + kDivide));
  std::memcpy(bytes->data() + at + kLoad + 4, &distance, sizeof distance);
}

std::vector<std::uint8_t> WithSite(double value = 1000.0) {
  std::vector<std::uint8_t> bytes = Noise(kSize);
  PutSite(&bytes, kAt, kConstant, value);
  return bytes;
}

std::optional<std::size_t> Find(const std::vector<std::uint8_t>& bytes) {
  return FindFrameCapTarget(bytes.data(), bytes.size());
}

void Mutated(std::size_t offset, const std::vector<std::uint8_t>& values, const char* what) {
  std::vector<std::uint8_t> bytes = WithSite();
  std::memcpy(bytes.data() + kAt + offset, values.data(), values.size());
  Expect(!Find(bytes), what);
}

void RealBytes() {
  const auto found = Find(WithSite());
  Expect(found && *found == kAt + kLevel, "2.751 bytes: finds the target in noise");
  Expect(!Find(Noise(kSize)), "nothing in plain noise");
  std::vector<std::uint8_t> twice = WithSite();
  PutSite(&twice, 0x8000, 0x9000, 1000.0);
  Expect(!Find(twice), "two places are not trusted");
  Expect(!Find(WithSite(1.0)), "another division");
  Mutated(kLevel + 3, {0x30}, "levels of another size");
  Mutated(kLevel + 6, {0x10}, "another load than the level's");
  Mutated(kTest, {0x44}, "a test of two registers");
  Mutated(kTest + 2, {0xf7}, "a test of two other registers");
  Mutated(kTest + 1, {0x30}, "no test before the jump");
  Mutated(kJump + 1, {0x85}, "the opposite jump");
  Mutated(kJump, {0x90, 0xe9}, "code that is already changed");
  Mutated(kJump + 2, {0x00, 0xff, 0xff, 0xff}, "a jump back");
  Mutated(kJump + 2, {0x20, 0x00, 0x00, 0x00}, "a jump that leaves the division in");
  Mutated(kJump + 2, {0x00, 0x20, 0x00, 0x00}, "a jump too far away");
  Mutated(kDivide + 2, {0x59}, "a product instead of the division");
  Mutated(kLarger + 2, {0x5d}, "the smaller of the two");
  bool tiny = true;
  for (std::size_t size = 0; size <= sizeof kSite751; ++size) tiny = tiny && !FindFrameCapTarget(kSite751, size);
  Expect(tiny, "code that ends in the middle");
  std::vector<std::uint8_t> short_test = WithSite();
  short_test.erase(short_test.begin() + kAt + kTest);
  short_test[kAt + kTest + 1] = 0xdb;
  const std::int32_t moved = static_cast<std::int32_t>(kConstant - kAt - kDivide);
  std::memcpy(short_test.data() + kAt + kLoad + 3, &moved, sizeof moved);
  const auto other = Find(short_test);
  Expect(other && *other == kAt + kLevel, "the same code with a register that needs no prefix");
}

struct Mapped {
  std::uint8_t* base = nullptr;
  std::size_t size = 0;
  Mapped() = default;
  Mapped(const Mapped&) = delete;
  Mapped& operator=(const Mapped&) = delete;
  ~Mapped() {
    if (base != nullptr) munmap(base, size);
  }
};

bool Map(const std::string& path, Mapped* out) {
  const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  struct stat st {};
  void* p = fstat(fd, &st) == 0
                ? mmap(nullptr, static_cast<std::size_t>(st.st_size), PROT_READ | PROT_EXEC, MAP_PRIVATE, fd, 0)
                : MAP_FAILED;
  close(fd);
  if (p == MAP_FAILED) return false;
  out->base = static_cast<std::uint8_t*>(p);
  out->size = static_cast<std::size_t>(st.st_size);
  return true;
}

std::string ReadText(const std::string& path) {
  std::ifstream input(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(input), {});
}

std::size_t Changed(const Mapped& image, const Mapped& plain) {
  std::size_t count = 0;
  for (std::size_t at = 0; at < image.size; ++at) count += image.base[at] != plain.base[at] ? 1 : 0;
  return count;
}

void RealFile(const std::string& arg, const std::string& dir) {
  const std::size_t equals = arg.rfind('=');
  const std::string path = arg.substr(0, equals);
  const std::uintptr_t rva = std::strtoull(arg.c_str() + equals + 1, nullptr, 16);
  const std::string name = path.substr(path.size() > 60 ? path.size() - 60 : 0);
  const std::string cache = dir + "/resolution-target";
  std::error_code ignored;
  std::filesystem::remove(cache, ignored);
  Mapped plain;
  if (!Map(path, &plain)) return Expect(false, "map " + path);
  for (const char* run : {"first start", "cached start"}) {
    Mapped image;
    if (!Map(path, &image)) return Expect(false, "map " + path);
    const bool done = KeepResolutionOffFrameCap(reinterpret_cast<std::uintptr_t>(image.base), cache);
    const std::size_t changed = Changed(image, plain);
    if (rva == 0) {
      Expect(!done && changed == 0, std::string(run) + ": nothing to change in " + name);
      continue;
    }
    const std::size_t jump = rva + kJump - kLevel;
    Expect(done && changed == 2 && plain.base[jump] == 0x0f && plain.base[jump + 1] == 0x84 &&
               image.base[jump] == 0x90 && image.base[jump + 1] == 0xe9 &&
               ReadText(cache).find(" " + Hex(rva) + "\n") != std::string::npos,
           std::string(run) + ": +0x" + Hex(rva) + " in " + name + ", " + std::to_string(changed) + " bytes changed");
  }
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  RealBytes();
  if (argc > 2) {
    std::filesystem::create_directories(argv[1]);
    for (int i = 2; i < argc; ++i) RealFile(argv[i], argv[1]);
  }
  std::printf("%s\n", g_failures == 0 ? "all passed" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
