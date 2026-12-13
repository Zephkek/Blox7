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

#include "runtime/client_settings_patch.h"
#include "runtime/roblox_preview_buffers.h"

namespace {

using blox7::runtime::FindPreviewBufferChoice;
using blox7::runtime::IsPreviewBufferChoice;
using blox7::runtime::KeepPreviewBuffersApart;
using blox7::runtime::LimitForcedSamples;

const std::uint8_t kSite749[] = {
    0x3d, 0x81, 0x00, 0x00, 0x00, 0x0f, 0x93, 0xc1, 0x3d, 0x01, 0x01, 0x00,
    0x00, 0xba, 0x02, 0x00, 0x00, 0x00, 0x0f, 0x42, 0xd1, 0x3d, 0x01, 0x02,
    0x00, 0x00, 0xbb, 0x03, 0x00, 0x00, 0x00, 0x0f, 0x42, 0xda, 0x8d, 0x43,
    0x08, 0x89, 0x85, 0x34, 0xff, 0xff, 0xff, 0x8d, 0x43, 0x04, 0x89, 0x85,
    0x1c, 0xff, 0xff, 0xff, 0x49, 0x8b, 0x06, 0x4c, 0x8b, 0xa8, 0xd0, 0x00,
    0x00, 0x00, 0x44, 0x8a, 0x25, 0xa1, 0x94, 0xb0, 0x01, 0x49, 0x8b, 0x45,
    0x00, 0x4c, 0x89, 0xef, 0xff, 0x90, 0xe8, 0x00, 0x00, 0x00, 0x45, 0x84,
    0xe4, 0x74, 0x42, 0x41, 0x83, 0xff, 0x01, 0x41, 0x83, 0xd7, 0x00, 0x8b,
    0x48, 0x44, 0x41, 0x39, 0xcf, 0x72, 0x03, 0x41, 0x89, 0xcf, 0x8b, 0x40,
    0x48, 0x85, 0xc0, 0x74, 0x36, 0x44, 0x0f, 0xa3, 0xf8, 0xb8, 0x01, 0x00,
    0x00, 0x00, 0x48, 0x89, 0x85, 0x38, 0xff, 0xff, 0xff, 0xb8, 0x01, 0x00,
    0x00, 0x00, 0x73, 0x03, 0x44, 0x89, 0xf8, 0x41, 0x89, 0xdc, 0x41, 0x83,
    0xff, 0x20, 0x41, 0x89, 0xc7, 0x72, 0x10, 0xeb, 0x4a, 0x8b, 0x40, 0x44,
    0x44, 0x39, 0xf8, 0x72, 0x03, 0x44, 0x89, 0xf8, 0x41, 0x89, 0xc7, 0x41,
    0x83, 0xff, 0x04, 0x74, 0x19, 0x44, 0x89, 0xf8, 0x41, 0x83, 0xff, 0x02,
    0x75, 0x23, 0x48, 0x89, 0x85, 0x38, 0xff, 0xff, 0xff, 0x44, 0x8b, 0xa5,
    0x1c, 0xff, 0xff, 0xff, 0xeb, 0x1d, 0x44, 0x89, 0xf8, 0x48, 0x89, 0x85,
    0x38, 0xff, 0xff, 0xff, 0x44, 0x8b, 0xa5, 0x34, 0xff, 0xff, 0xff, 0xeb,
    0x0a, 0x48, 0x89, 0x85, 0x38, 0xff, 0xff, 0xff, 0x41, 0x89, 0xdc,
};
constexpr std::size_t kChoice749 = 0xa7;

const std::uint8_t kSite702[] = {
    0x3d, 0x81, 0x00, 0x00, 0x00, 0x0f, 0x93, 0xc1, 0x3d, 0x01, 0x01, 0x00,
    0x00, 0xba, 0x02, 0x00, 0x00, 0x00, 0x0f, 0x42, 0xd1, 0x3d, 0x01, 0x02,
    0x00, 0x00, 0x41, 0xbf, 0x03, 0x00, 0x00, 0x00, 0x44, 0x0f, 0x42, 0xfa,
    0x41, 0x8d, 0x47, 0x08, 0x89, 0x85, 0x3c, 0xff, 0xff, 0xff, 0x41, 0x8d,
    0x47, 0x04, 0x89, 0x85, 0x1c, 0xff, 0xff, 0xff, 0x48, 0x89, 0xb5, 0x30,
    0xff, 0xff, 0xff, 0x48, 0x8b, 0x06, 0x4c, 0x8b, 0xa8, 0x88, 0x00, 0x00,
    0x00, 0x49, 0x8b, 0x45, 0x00, 0x4c, 0x89, 0xef, 0xff, 0x90, 0xc0, 0x00,
    0x00, 0x00, 0x8b, 0x40, 0x3c, 0x39, 0xd8, 0x41, 0x89, 0xdc, 0x44, 0x0f,
    0x42, 0xe0, 0x41, 0x83, 0xfc, 0x04, 0x74, 0x12, 0x45, 0x89, 0xfe, 0x41,
    0x83, 0xfc, 0x02, 0x75, 0x10, 0x44, 0x8b, 0xb5, 0x1c, 0xff, 0xff, 0xff,
    0xeb, 0x07, 0x44, 0x8b, 0xb5, 0x3c, 0xff, 0xff, 0xff, 0x48, 0x8b, 0x85,
    0x30, 0xff, 0xff, 0xff, 0x48, 0x8b, 0x80, 0xc8, 0x06, 0x00, 0x00, 0x44,
    0x89, 0xf1,
};
constexpr std::size_t kChoice702 = 0x62;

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
  return FindPreviewBufferChoice(bytes.data(), bytes.size());
}

void Mutated(std::size_t offset, std::uint8_t value, const char* what) {
  std::vector<std::uint8_t> bytes = WithSite(kSite749, kAt);
  bytes[kAt + offset] = value;
  Expect(!Find(bytes), what);
}

void RealBytes() {
  const std::vector<std::uint8_t> bytes = WithSite(kSite749, kAt);
  const auto found = Find(bytes);
  Expect(found && *found == kAt + kChoice749, "2.749 bytes: finds the choice in noise");
  Expect(!IsPreviewBufferChoice(bytes.data(), bytes.size(), kAt + kChoice749 + 1), "2.749 bytes: not one byte later");
  const auto old = Find(WithSite(kSite702, kAt));
  Expect(old && *old == kAt + kChoice702, "2.702 bytes: finds the choice");
  Expect(!Find(Noise(kSize)), "nothing in plain noise");
  std::vector<std::uint8_t> twice = WithSite(kSite749, kAt);
  std::memcpy(twice.data() + 0x8000, kSite702, sizeof kSite702);
  Expect(!Find(twice), "two choices are not trusted");
  Mutated(kChoice749 + 3, 0x08, "already compares with another count");
  Mutated(kChoice749 + 4, 0x75, "another branch");
  Mutated(kChoice749 + 4, 0x73, "already patched code is left alone");
  Mutated(kChoice749 + 12, 0x03, "no compare with 2 after it");
  Mutated(1, 0x80, "no 128 pixel size before it");
  Mutated(9, 0x02, "no 256 pixel size before it");
  bool tiny = true;
  for (std::size_t size : {0, 1, 3, 4, 5, 9, 16}) tiny = tiny && !FindPreviewBufferChoice(kSite749 + kChoice749, size);
  Expect(tiny, "tiny code");
  const std::size_t tail = kSize - sizeof kSite749;
  const auto at_end = Find(WithSite(kSite749, tail));
  Expect(at_end && *at_end == tail + kChoice749, "choice at the end of the code");
}

struct Runner {
  std::uint8_t* code = nullptr;
  std::size_t branch = 0;

  Runner() {
    static const std::uint8_t enter[] = {
        0x55, 0x53, 0x41, 0x54, 0x41, 0x57, 0x48, 0x89, 0xd5, 0x41, 0x89, 0xff, 0x89, 0xf3, 0x8d, 0x43, 0x08, 0x89,
        0x85, 0x34, 0xff, 0xff, 0xff, 0x8d, 0x43, 0x04, 0x89, 0x85, 0x1c, 0xff, 0xff, 0xff};
    static const std::uint8_t leave[] = {0x44, 0x89, 0xe0, 0x41, 0x5f, 0x41, 0x5c, 0x5b, 0x5d, 0xc3};
    void* p = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) return;
    code = static_cast<std::uint8_t*>(p);
    std::uint8_t* out = code;
    const auto put = [&out](const std::uint8_t* from, std::size_t size) {
      std::memcpy(out, from, size);
      out += size;
    };
    put(enter, sizeof enter);
    branch = static_cast<std::size_t>(out - code) + 4;
    put(kSite749 + kChoice749, sizeof kSite749 - kChoice749);
    put(leave, sizeof leave);
    mprotect(code, 4096, PROT_READ | PROT_EXEC);
  }
  int Drawer(int samples, int size) const {
    std::uint8_t frame[512] = {};
    return reinterpret_cast<int (*)(int, int, void*)>(code)(samples, size, frame + 400);
  }
  void Patch() {
    mprotect(code, 4096, PROT_READ | PROT_WRITE);
    code[branch] = 0x73;
    mprotect(code, 4096, PROT_READ | PROT_EXEC);
  }
};

void RunsRobloxsCode() {
  Runner run;
  bool before = run.code != nullptr, after = before, shared = before, apart = before;
  for (int size = 0; before && size < 4; ++size) {
    before = before && run.Drawer(1, size) == size && run.Drawer(2, size) == size + 4 && run.Drawer(4, size) == size + 8;
    shared = shared && run.Drawer(8, size) == run.Drawer(1, size);
  }
  Expect(before, "Roblox's code: 1, 2 and 4 samples have their own buffers");
  Expect(shared, "Roblox's code: 8 samples share the buffer of 1");
  run.Patch();
  for (int size = 0; after && size < 4; ++size) {
    after = after && run.Drawer(1, size) == size && run.Drawer(2, size) == size + 4 && run.Drawer(4, size) == size + 8;
    apart = apart && run.Drawer(8, size) == size + 8 && run.Drawer(16, size) == size + 8;
  }
  Expect(after, "patched: 1, 2 and 4 samples keep their buffers");
  Expect(apart, "patched: 8 samples don't share the buffer of 1");
}

void FallsBack() {
  Expect(LimitForcedSamples(R"({"A":"1","FIntDebugForceMSAASamples":"8"})", 4) == R"({"A":"1","FIntDebugForceMSAASamples":"4"})",
         "fallback: 8x becomes 4x");
  Expect(LimitForcedSamples(R"({"FIntDebugForceMSAASamples":8})", 4) == R"({"FIntDebugForceMSAASamples":"4"})",
         "fallback: a bare number too");
  for (const char* same : {R"({"FIntDebugForceMSAASamples":"4"})", R"({"FIntDebugForceMSAASamples":"0"})", R"({"FIntDebugForceMSAASamples":"x"})",
                           R"({ "B" : "8" })", "{}", "", "[8]", "{broken"})
    Expect(LimitForcedSamples(same, 4) == same, std::string("fallback leaves alone: ") + same);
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
  const std::string cache = dir + "/preview-buffers";
  std::error_code ignored;
  std::filesystem::remove(cache, ignored);
  for (const char* run : {"first start", "cached start"}) {
    Mapped image;
    if (!Map(path, &image)) {
      Expect(false, "map " + path);
      return;
    }
    const bool equal_before = image.base[rva + 4] == 0x74;
    const bool done = KeepPreviewBuffersApart(reinterpret_cast<std::uintptr_t>(image.base), cache);
    Expect(equal_before && done && image.base[rva + 4] == 0x73 && ReadText(cache).find(" " + Hex(rva) + "\n") != std::string::npos,
           std::string(run) + ": +0x" + Hex(rva) + " in " + path.substr(path.size() > 60 ? path.size() - 60 : 0));
  }
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  RealBytes();
  RunsRobloxsCode();
  FallsBack();
  if (argc > 2) {
    std::filesystem::create_directories(argv[1]);
    for (int i = 2; i < argc; ++i) RealFile(argv[i], argv[1]);
  }
  std::printf("%s\n", g_failures == 0 ? "all passed" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
