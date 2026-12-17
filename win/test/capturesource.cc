#include <elf.h>
#include <sys/mman.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "runtime/roblox_capture_source.h"

namespace {

using blox7::runtime::CaptureBufferFilter;
using blox7::runtime::CaptureSourceStateOffset;
using blox7::runtime::FindVtableByTypeName;
using blox7::runtime::ReadRobloxImage;
using blox7::runtime::RobloxImage;

constexpr char kType[] = "N3RBX6RVideo26AndroidGraphicBufferSourceE";
constexpr std::size_t kImageSize = 0x8000;
constexpr std::uintptr_t kText = 0x1000;
constexpr std::uintptr_t kRodata = 0x2000;
constexpr std::uintptr_t kData = 0x4000;

const std::uint8_t kRenderBuffer24086[] = {
    0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xec, 0x58,
    0x4c, 0x8b, 0x2d, 0x38, 0x90, 0x3e, 0x01, 0x49, 0x8b, 0x45, 0x00, 0x48, 0x89, 0x45, 0xd0, 0x8b, 0x47,
    0x0c, 0x85, 0xc0, 0x0f, 0x84, 0x05, 0x02, 0x00, 0x00, 0x49, 0x89, 0xd6, 0x83, 0xf8};
const std::uint8_t kPoll24086[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x48, 0x83, 0xec, 0x18, 0x4c,
                                   0x8b, 0x35, 0x0a, 0x95, 0x3e, 0x01, 0x49, 0x8b, 0x06, 0x48, 0x89, 0x45, 0xe0, 0x44,
                                   0x8b, 0x7f, 0x0c, 0x41, 0x83, 0xff, 0x03, 0x75, 0x41, 0x0f, 0x57, 0xc0};
const std::uint8_t kWindowBufferCall[] = {0x48, 0x8b, 0x07, 0x4c, 0x89, 0xff, 0xff, 0x50, 0x30};

int g_failures = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

std::vector<std::uint8_t> RenderBufferCode(std::uint8_t state_offset, bool calls_window_buffer) {
  std::vector<std::uint8_t> code(kRenderBuffer24086, kRenderBuffer24086 + sizeof kRenderBuffer24086);
  code[34] = state_offset;
  code.resize(340, 0x90);
  if (calls_window_buffer) code.insert(code.end(), kWindowBufferCall, kWindowBufferCall + sizeof kWindowBufferCall);
  code.resize(0x400, 0xcc);
  return code;
}

std::vector<std::uint8_t> PollCode(std::uint8_t state_offset, std::uint8_t compared) {
  std::vector<std::uint8_t> code(kPoll24086, kPoll24086 + sizeof kPoll24086);
  code[30] = state_offset;
  code[34] = compared;
  code.resize(0x100, 0xcc);
  return code;
}

class Image {
 public:
  Image() {
    void* memory = mmap(nullptr, kImageSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    bytes_ = memory == MAP_FAILED ? nullptr : static_cast<std::uint8_t*>(memory);
    if (bytes_ == nullptr) return;
    Elf64_Ehdr header{};
    std::memcpy(header.e_ident, ELFMAG, SELFMAG);
    header.e_ident[EI_CLASS] = ELFCLASS64;
    header.e_machine = EM_X86_64;
    header.e_phoff = sizeof header;
    header.e_phentsize = sizeof(Elf64_Phdr);
    header.e_phnum = 3;
    std::memcpy(bytes_, &header, sizeof header);
    const Elf64_Phdr loads[3] = {
        {PT_LOAD, PF_R | PF_X, kText, kText, kText, 0x1000, 0x1000, 0x1000},
        {PT_LOAD, PF_R, kRodata, kRodata, kRodata, 0x2000, 0x2000, 0x1000},
        {PT_LOAD, PF_R | PF_W, kData, kData, kData, 0x4000, 0x4000, 0x1000},
    };
    std::memcpy(bytes_ + header.e_phoff, loads, sizeof loads);
  }
  ~Image() {
    if (bytes_ != nullptr) munmap(bytes_, kImageSize);
  }
  std::uintptr_t base() const { return reinterpret_cast<std::uintptr_t>(bytes_); }
  void Text(std::uintptr_t at, const char* text) { std::memcpy(bytes_ + at, text, std::strlen(text) + 1); }
  void Word(std::uintptr_t at, std::uint64_t value) { std::memcpy(bytes_ + at, &value, sizeof value); }
  void Vtable(std::uintptr_t at, std::int64_t offset_to_top, std::uintptr_t info) {
    Word(at, static_cast<std::uint64_t>(offset_to_top));
    Word(at + 8, base() + info);
    for (int slot = 0; slot < 8; ++slot) Word(at + 16 + slot * 8, base() + kText + 0x100 * slot);
  }
  bool ok() const { return bytes_ != nullptr; }

 private:
  std::uint8_t* bytes_ = nullptr;
};

std::optional<std::uintptr_t> FindIn(Image& image) {
  const std::optional<RobloxImage> parsed = ReadRobloxImage(image.base());
  if (!parsed) return std::nullopt;
  return FindVtableByTypeName(*parsed, kType);
}

int g_released = 0;

std::shared_ptr<void> Buffer(bool empty) {
  static int framebuffer = 0;
  return std::shared_ptr<void>(empty ? nullptr : &framebuffer, [](void*) { ++g_released; });
}

bool g_give = true;
bool g_empty = true;

bool OriginalRenderBuffer(void*, void*, std::shared_ptr<void>* buffer, std::uintptr_t, std::uintptr_t,
                          std::uintptr_t) {
  if (g_give) *buffer = Buffer(g_empty);
  return g_give;
}

struct FakeSource {
  std::uint8_t before[12] = {};
  int state = 0;
};

using Filter = bool (*)(void*, void*, std::shared_ptr<void>*, std::uintptr_t, std::uintptr_t, std::uintptr_t);

}  // namespace

int main() {
  Image image;
  Expect(image.ok(), "the test image is mapped");
  image.Text(kRodata + 0x10,
             "NSt6__ndk120__shared_ptr_emplaceIN3RBX6RVideo26AndroidGraphicBufferSourceENS_9allocatorE");
  image.Text(kRodata + 0x100, "zzN3RBX6RVideo26AndroidGraphicBufferSourceE");
  image.Word(kData + 0x100, 0x1234);
  image.Word(kData + 0x108, image.base() + kRodata + 0x102);
  image.Vtable(kData + 0x200, 0, 0x4100);
  image.Vtable(kData + 0x400, -16, 0x4100);
  const std::optional<std::uintptr_t> found = FindIn(image);
  Expect(found && *found == kData + 0x210, "the capture source vtable is found through a tail-merged type name");

  image.Vtable(kData + 0x600, 0, 0x4100);
  Expect(!FindIn(image), "two primary vtables for the type are refused");
  image.Word(kData + 0x600, 0);
  image.Word(kData + 0x608, 0);
  image.Word(kData + 0x108, image.base() + kRodata + 0x10);
  Expect(!FindIn(image), "a type name inside a longer string is not taken for the type");

  const std::vector<std::uint8_t> render_buffer = RenderBufferCode(0x0c, true);
  const std::vector<std::uint8_t> poll = PollCode(0x0c, 3);
  const std::optional<std::size_t> state =
      CaptureSourceStateOffset(render_buffer.data(), render_buffer.size(), poll.data(), poll.size());
  Expect(state && *state == 0x0c, "the 2.749 capture source code gives the state at +0x0c");
  const std::vector<std::uint8_t> no_window = RenderBufferCode(0x0c, false);
  Expect(!CaptureSourceStateOffset(no_window.data(), no_window.size(), poll.data(), poll.size()),
         "a render buffer call that never asks the device for a window buffer is refused");
  const std::vector<std::uint8_t> other_compare = PollCode(0x0c, 2);
  Expect(!CaptureSourceStateOffset(render_buffer.data(), render_buffer.size(), other_compare.data(),
                                   other_compare.size()),
         "a poll that does not compare the state with Stopped is refused");
  const std::vector<std::uint8_t> moved = RenderBufferCode(0x10, true);
  Expect(!CaptureSourceStateOffset(moved.data(), moved.size(), poll.data(), poll.size()),
         "the state must sit at the same place in both functions");

  const auto filter = reinterpret_cast<Filter>(CaptureBufferFilter(reinterpret_cast<void*>(&OriginalRenderBuffer), 12));
  FakeSource source;
  std::shared_ptr<void> buffer;

  source.state = 1;
  g_give = true;
  g_empty = true;
  g_released = 0;
  bool given = filter(&source, nullptr, &buffer, 0, 0, 0);
  Expect(!given && buffer.use_count() == 0 && g_released == 1,
         "while rendering, an empty buffer is handed back through its own deleter and reported as none");

  source.state = 2;
  g_released = 0;
  given = filter(&source, nullptr, &buffer, 0, 0, 0);
  Expect(given && buffer.get() == nullptr && buffer.use_count() == 1 && g_released == 0,
         "while stopping, the empty buffer still reaches Roblox as the end of the capture");
  buffer.reset();

  source.state = 1;
  g_empty = false;
  g_released = 0;
  given = filter(&source, nullptr, &buffer, 0, 0, 0);
  Expect(given && buffer.get() != nullptr && g_released == 0, "a real buffer passes through untouched");
  buffer.reset();

  g_give = false;
  given = filter(&source, nullptr, &buffer, 0, 0, 0);
  Expect(!given && buffer.use_count() == 0, "no buffer stays no buffer");

  std::printf("%s\n", g_failures == 0 ? "ALL PASS" : "FAILURES");
  return g_failures == 0 ? 0 : 1;
}
