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
#include <sstream>
#include <string>
#include <vector>

#include "runtime/roblox_texture_filter.h"

namespace {

using blox7::runtime::FindAnisotropyCheck;
using blox7::runtime::IsAnisotropyCheck;
using blox7::runtime::LetGlUseAnisotropy;

const std::uint8_t kSite750[] = {
    0x7d, 0x00, 0x00, 0x75, 0x10, 0xe8, 0x08, 0xe2, 0x9e, 0x03, 0x3d, 0x05,
    0x05, 0x00, 0x00, 0x0f, 0x84, 0xd2, 0x00, 0x00, 0x00, 0x48, 0x8b, 0x45,
    0xd0, 0x80, 0xb8, 0x23, 0x02, 0x00, 0x00, 0x00, 0x74, 0x3b, 0x80, 0x3b,
    0x02, 0x74, 0x0a, 0xf3, 0x0f, 0x10, 0x05, 0xfb, 0x79, 0x22, 0xfd, 0xeb,
    0x08, 0x0f, 0x57, 0xc0, 0xf3, 0x0f, 0x2a, 0x43, 0x04, 0x44, 0x89, 0xf7,
    0xbe, 0xfe, 0x84, 0x00, 0x00, 0xe8, 0xac, 0xe4, 0x9e, 0x03, 0x41, 0x80,
    0x7d, 0x00, 0x00, 0x75, 0x10, 0xe8, 0xc0, 0xe1, 0x9e, 0x03, 0x3d, 0x05,
    0x05, 0x00, 0x00, 0x0f, 0x84, 0xa5, 0x00, 0x00, 0x00, 0xf3, 0x0f, 0x10,
    0x43, 0x08, 0xbf, 0xe1,
};
constexpr std::size_t kCheck750 = 32;

const std::uint8_t kSite727[] = {
    0x28, 0x00, 0x00, 0xe8, 0xae, 0x6e, 0x33, 0x04, 0xe8, 0xc9, 0x6a, 0x33,
    0x04, 0x3d, 0x05, 0x05, 0x00, 0x00, 0x0f, 0x84, 0xba, 0x00, 0x00, 0x00,
    0x41, 0x80, 0xbf, 0x33, 0x02, 0x00, 0x00, 0x00, 0x74, 0x34, 0x80, 0x3b,
    0x02, 0x74, 0x0a, 0xf3, 0x0f, 0x10, 0x05, 0x93, 0x95, 0x10, 0xfe, 0xeb,
    0x08, 0x0f, 0x57, 0xc0, 0xf3, 0x0f, 0x2a, 0x43, 0x04, 0x44, 0x89, 0xf7,
    0xbe, 0xfe, 0x84, 0x00, 0x00, 0xe8, 0x80, 0x6e, 0x33, 0x04, 0xe8, 0x8b,
    0x6a, 0x33, 0x04, 0x3d, 0x05, 0x05, 0x00, 0x00, 0x0f, 0x84, 0x97, 0x00,
    0x00, 0x00, 0xf3, 0x0f, 0x10, 0x43, 0x08, 0xbf, 0xe1, 0x0d, 0x00, 0x00,
    0xbe, 0x3a, 0x81, 0x00,
};
constexpr std::size_t kCheck727 = 32;

const std::uint8_t kSite702[] = {
    0x05, 0x00, 0x00, 0x75, 0x13, 0x48, 0x8d, 0x3d, 0xcb, 0xcc, 0x25, 0xfe,
    0x48, 0x8d, 0x35, 0x27, 0xe0, 0x41, 0xfe, 0xe8, 0x66, 0xbe, 0xa4, 0x03,
    0x41, 0x80, 0xbf, 0x3b, 0x02, 0x00, 0x00, 0x00, 0x74, 0x43, 0x80, 0x3b,
    0x02, 0x74, 0x0a, 0xf3, 0x0f, 0x10, 0x05, 0x15, 0xb9, 0x4a, 0xfe, 0xeb,
    0x08, 0x0f, 0x57, 0xc0, 0xf3, 0x0f, 0x2a, 0x43, 0x04, 0x44, 0x89, 0xf7,
    0xbe, 0xfe, 0x84, 0x00, 0x00, 0xe8, 0xe2, 0x7b, 0xa7, 0x03, 0xe8, 0xed,
    0x77, 0xa7, 0x03, 0x3d, 0x05, 0x05, 0x00, 0x00, 0x75, 0x13, 0x48, 0x8d,
    0x3d, 0x7e, 0xcc, 0x25, 0xfe, 0x48, 0x8d, 0x35, 0x44, 0x08, 0x3f, 0xfe,
    0xe8, 0x19, 0xbe, 0xa4,
};
constexpr std::size_t kCheck702 = 32;

constexpr std::size_t kCall = 60;
constexpr std::size_t kSize = 0x10000;
constexpr std::size_t kAt = 0x1000;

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

template <std::size_t N>
std::vector<std::uint8_t> WithSite(const std::uint8_t (&site)[N], std::size_t at) {
  std::vector<std::uint8_t> bytes = Noise(kSize);
  std::memcpy(bytes.data() + at, site, N);
  return bytes;
}

std::optional<std::size_t> Find(const std::vector<std::uint8_t>& bytes) {
  return FindAnisotropyCheck(bytes.data(), bytes.size());
}

void Mutated(std::size_t offset, std::uint8_t value, const char* what) {
  std::vector<std::uint8_t> bytes = WithSite(kSite750, kAt);
  bytes[kAt + offset] = value;
  Expect(!Find(bytes), what);
}

void RealBytes() {
  const auto now = Find(WithSite(kSite750, kAt)), middle = Find(WithSite(kSite727, kAt)), old = Find(WithSite(kSite702, kAt));
  Expect(now && *now == kAt + kCheck750, "2.750 bytes: finds the check in noise");
  Expect(middle && *middle == kAt + kCheck727, "2.727 bytes: finds the check");
  Expect(old && *old == kAt + kCheck702, "2.702 bytes: finds the check");
  Expect(!Find(Noise(kSize)), "nothing in plain noise");
  std::vector<std::uint8_t> twice = WithSite(kSite750, kAt);
  std::memcpy(twice.data() + 0x8000, kSite702, sizeof kSite702);
  Expect(!Find(twice), "two calls are not trusted");
  Mutated(kCheck750, 0x90, "already patched code is left alone");
  Mutated(kCheck750, 0x75, "another branch");
  Mutated(kCheck750 + 1, 0x10, "a branch that doesn't skip the call");
  Mutated(kCheck750 - 1, 0x01, "a compare with something else than 0");
  Mutated(kCheck750 - 3, 0x12, "a flag too far away");
  Mutated(kCheck750 - 7, 0x83, "no byte compare before it");
  Mutated(kCall + 1, 0xff, "another GL parameter");
  bool tiny = true;
  for (std::size_t size : {0, 1, 6, 8, 33, 34, 60, 65}) tiny = tiny && !FindAnisotropyCheck(kSite750, size);
  Expect(tiny, "tiny code");
  const std::size_t tail = kSize - sizeof kSite750;
  const auto at_end = Find(WithSite(kSite750, tail));
  Expect(at_end && *at_end == tail + kCheck750, "check at the end of the code");
}

template <std::size_t N>
void Runs(const std::uint8_t (&site)[N], std::size_t check, const char* version) {
  static const std::uint8_t enter[] = {0x53, 0x41, 0x56, 0x50, 0x48, 0x89, 0xf8, 0x49, 0x89, 0xff, 0x48, 0x89, 0xf3};
  static const std::uint8_t leave[] = {0x59, 0x41, 0x5e, 0x5b, 0xc3};
  static const std::uint8_t skipped[] = {0x0f, 0x57, 0xc0, 0x59, 0x41, 0x5e, 0x5b, 0xc3};
  void* p = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED) return Expect(false, "memory");
  auto* code = static_cast<std::uint8_t*>(p);
  std::memset(code, 0xcc, 4096);
  const std::size_t from = check - 7 - (version[2] == '7' && version[3] == '5' ? 0 : 1), start = sizeof enter - from;
  std::memcpy(code, enter, sizeof enter);
  std::memcpy(code + sizeof enter, site + from, kCall + 10 - from);
  std::memcpy(code + start + kCall + 10, leave, sizeof leave);
  std::memcpy(code + start + check + 2 + site[check + 1], skipped, sizeof skipped);
  const std::size_t stub = 2048, one = 2064;
  code[stub] = 0xc3;
  const float value = 1.0f;
  std::memcpy(code + one, &value, sizeof value);
  const auto point = [&](std::size_t field, std::size_t to) {
    const std::int32_t distance = static_cast<std::int32_t>(to) - static_cast<std::int32_t>(field + 4);
    std::memcpy(code + field, &distance, sizeof distance);
  };
  point(start + kCall + 6, stub);
  const void* load = memmem(code, start + kCall, "\xf3\x0f\x10\x05", 4);
  point(static_cast<std::size_t>(static_cast<const std::uint8_t*>(load) - code) + 4, one);
  struct {
    std::uint8_t filter = 2, rest[3] = {};
    std::int32_t anisotropy = 8;
  } sampler;
  const std::vector<std::uint8_t> device(0x400, 0);
  const auto set = [&](std::uint8_t filter, std::int32_t anisotropy) {
    sampler.filter = filter;
    sampler.anisotropy = anisotropy;
    return reinterpret_cast<float (*)(const void*, const void*)>(code)(device.data(), &sampler);
  };
  mprotect(p, 4096, PROT_READ | PROT_EXEC);
  Expect(set(2, 8) == 0.0f && set(1, 8) == 0.0f, std::string(version) + " Roblox's code: the call is skipped");
  mprotect(p, 4096, PROT_READ | PROT_WRITE);
  code[start + check] = code[start + check + 1] = 0x90;
  mprotect(p, 4096, PROT_READ | PROT_EXEC);
  Expect(set(2, 8) == 8.0f && set(2, 4) == 4.0f && set(2, 1) == 1.0f && set(1, 8) == 1.0f && set(0, 8) == 1.0f,
         std::string(version) + " patched: filter 2 sets the sampler's value, the others 1");
  munmap(p, 4096);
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

void RealFile(const std::string& arg, const std::string& dir) {
  const std::size_t equals = arg.rfind('=');
  const std::string path = arg.substr(0, equals);
  const std::uintptr_t rva = std::strtoull(arg.c_str() + equals + 1, nullptr, 16);
  const std::string cache = dir + "/anisotropy";
  std::error_code ignored;
  std::filesystem::remove(cache, ignored);
  for (const char* run : {"first start", "cached start"}) {
    Mapped image;
    if (!Map(path, &image)) return Expect(false, "map " + path);
    const bool check_before = image.base[rva] == 0x74;
    const bool done = LetGlUseAnisotropy(reinterpret_cast<std::uintptr_t>(image.base), cache);
    Expect(check_before && done && image.base[rva] == 0x90 && image.base[rva + 1] == 0x90 &&
               ReadText(cache).find(" " + Hex(rva) + "\n") != std::string::npos,
           std::string(run) + ": +0x" + Hex(rva) + " in " + path.substr(path.size() > 60 ? path.size() - 60 : 0));
  }
  std::istringstream line(ReadText(cache));
  std::string version, build;
  line >> version >> build;
  for (const bool ours : {false, true}) {
    std::ofstream(cache, std::ios::trunc) << version << ' ' << build << (ours ? " none-unknown\n" : " none\n");
    Mapped image;
    if (!Map(path, &image)) return Expect(false, "map " + path);
    const bool done = LetGlUseAnisotropy(reinterpret_cast<std::uintptr_t>(image.base), cache);
    Expect(done != ours && image.base[rva] == (ours ? 0x74 : 0x90),
           ours ? "a miss this Blox7 noted itself isn't looked for again" : "a miss an older Blox7 noted is looked for again");
  }
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  RealBytes();
  Runs(kSite750, kCheck750, "2.750");
  Runs(kSite727, kCheck727, "2.727");
  Runs(kSite702, kCheck702, "2.702");
  if (argc > 2) {
    std::filesystem::create_directories(argv[1]);
    for (int i = 2; i < argc; ++i) RealFile(argv[i], argv[1]);
  }
  std::printf("%s\n", g_failures == 0 ? "all passed" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
