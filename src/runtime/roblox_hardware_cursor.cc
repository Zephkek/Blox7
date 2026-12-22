#include "runtime/roblox_hardware_cursor.h"

#include <sys/mman.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "window/hardware_cursor.h"

extern "C" {
__attribute__((visibility("hidden"))) void* blox7_cursor_frame_original =
    nullptr;
__attribute__((visibility("hidden"))) void blox7_cursor_frame_seen(
    std::uint8_t* mouse_service);

__attribute__((naked, visibility("hidden"))) void blox7_cursor_frame_entry() {
  __asm__ volatile(
      "push %rdi\n\t"
      "push %rsi\n\t"
      "push %rdx\n\t"
      "push %rcx\n\t"
      "push %r8\n\t"
      "push %r9\n\t"
      "push %rax\n\t"
      "sub $0x80, %rsp\n\t"
      "movdqu %xmm0, 0x00(%rsp)\n\t"
      "movdqu %xmm1, 0x10(%rsp)\n\t"
      "movdqu %xmm2, 0x20(%rsp)\n\t"
      "movdqu %xmm3, 0x30(%rsp)\n\t"
      "movdqu %xmm4, 0x40(%rsp)\n\t"
      "movdqu %xmm5, 0x50(%rsp)\n\t"
      "movdqu %xmm6, 0x60(%rsp)\n\t"
      "movdqu %xmm7, 0x70(%rsp)\n\t"
      "call blox7_cursor_frame_seen\n\t"
      "movdqu 0x00(%rsp), %xmm0\n\t"
      "movdqu 0x10(%rsp), %xmm1\n\t"
      "movdqu 0x20(%rsp), %xmm2\n\t"
      "movdqu 0x30(%rsp), %xmm3\n\t"
      "movdqu 0x40(%rsp), %xmm4\n\t"
      "movdqu 0x50(%rsp), %xmm5\n\t"
      "movdqu 0x60(%rsp), %xmm6\n\t"
      "movdqu 0x70(%rsp), %xmm7\n\t"
      "add $0x80, %rsp\n\t"
      "pop %rax\n\t"
      "pop %r9\n\t"
      "pop %r8\n\t"
      "pop %rcx\n\t"
      "pop %rdx\n\t"
      "pop %rsi\n\t"
      "pop %rdi\n\t"
      "jmp *blox7_cursor_frame_original(%rip)\n\t");
}
}

namespace blox7 {
namespace runtime {
namespace {

constexpr char kAnchor[] = "[FLog::CursorCache] Invalid asset ID: %s";
constexpr std::size_t kJumpSize = 12;
constexpr std::size_t kLongestPrologue = 16;
constexpr std::uint32_t kPicture = 0x20;
constexpr std::uint32_t kPixels = 0x08;
constexpr std::uint32_t kChannels = 0x10;
constexpr std::uint32_t kWidth = 0x14;
constexpr std::uint32_t kHeight = 0x18;
constexpr std::uint32_t kDepth = 0x1C;
constexpr int kLargestPicture = 1024;

bool UsesAnchor(const RobloxImage& image, const CodeRange& function) {
  const std::uint8_t* code = At(image, function.start);
  const std::size_t size = function.end - function.start;
  for (std::size_t at = 1; at < size; ++at) {
    const std::optional<std::uintptr_t> target =
        RipTarget(code, size, at, function.start);
    if (target && IsLoaded(image, *target, sizeof kAnchor) &&
        std::memcmp(At(image, *target), kAnchor, sizeof kAnchor) == 0) {
      return true;
    }
  }
  return false;
}

std::size_t PrologueSize(const std::uint8_t* code, std::size_t size) {
  static const std::uint8_t kFrame[] = {0x55, 0x48, 0x89, 0xE5};
  if (size < kLongestPrologue ||
      std::memcmp(code, kFrame, sizeof kFrame) != 0) {
    return 0;
  }
  std::size_t at = sizeof kFrame;
  while (at < kJumpSize) {
    if (code[at] >= 0x50 && code[at] <= 0x57) {
      at += 1;
    } else if (code[at] == 0x41 && code[at + 1] >= 0x50 &&
               code[at + 1] <= 0x57) {
      at += 2;
    } else {
      return 0;
    }
  }
  return at;
}

bool FindHardwareFlag(const std::uint8_t* code, std::size_t size,
                      CursorFrame* frame) {
  std::size_t uses = 0;
  for (std::size_t at = 0; size - at >= 9; ++at) {
    if (code[at] != 0xF6 || (code[at + 1] & 0xF8) != 0x80 ||
        (code[at + 1] & 7) == 4) {
      continue;
    }
    std::uint32_t field = 0;
    std::memcpy(&field, code + at + 2, sizeof field);
    const std::uint8_t bit = code[at + 6];
    const bool jump = code[at + 7] == 0x74 || code[at + 7] == 0x75 ||
                      (code[at + 7] == 0x0F &&
                       (code[at + 8] == 0x84 || code[at + 8] == 0x85));
    if (bit < 2 || (bit & (bit - 1)) != 0 || field < 0x100 ||
        field > 0x10000 || !jump) {
      continue;
    }
    if (uses != 0 && (frame->flags != field || frame->hardware_bit != bit)) {
      return false;
    }
    frame->flags = field;
    frame->hardware_bit = bit;
    ++uses;
  }
  return uses >= 2;
}

bool FindCursorField(const RobloxImage& image, const CodeRange& function,
                     CursorFrame* frame) {
  static const std::uint8_t kLoad[] = {0x48, 0x8B, 0x87};
  static const std::uint8_t kCompare[] = {0x48, 0x3B, 0x06};
  const std::uint8_t* code = At(image, function.start);
  const std::size_t size = function.end - function.start;
  std::optional<std::uintptr_t> setter;
  for (std::size_t at = 0; size - at >= 5; ++at) {
    if (code[at] != 0xE8) {
      continue;
    }
    std::int32_t relative = 0;
    std::memcpy(&relative, code + at + 1, sizeof relative);
    const std::int64_t target =
        static_cast<std::int64_t>(function.start + at + 5) + relative;
    if (target < 0 || !InText(image, static_cast<std::uintptr_t>(target), 10)) {
      continue;
    }
    const std::uint8_t* head = At(image, static_cast<std::uintptr_t>(target));
    if (std::memcmp(head, kLoad, sizeof kLoad) != 0 ||
        std::memcmp(head + 7, kCompare, sizeof kCompare) != 0) {
      continue;
    }
    if (setter && *setter != static_cast<std::uintptr_t>(target)) {
      return false;
    }
    setter = static_cast<std::uintptr_t>(target);
    std::memcpy(&frame->cursor, head + 3, sizeof frame->cursor);
  }
  return setter.has_value() && frame->cursor < 0x10000;
}

std::optional<CursorFrame> ReadCursorFrame(const RobloxImage& image,
                                           const CodeRange& function) {
  if (function.end <= function.start ||
      !InText(image, function.start, function.end - function.start)) {
    return std::nullopt;
  }
  CursorFrame frame;
  frame.entry = function.start;
  frame.prologue =
      PrologueSize(At(image, function.start), function.end - function.start);
  if (frame.prologue == 0 ||
      !FindHardwareFlag(At(image, function.start),
                        function.end - function.start, &frame) ||
      !FindCursorField(image, function, &frame)) {
    return std::nullopt;
  }
  return frame;
}

void WriteJump(std::uint8_t* at, const void* target) {
  at[0] = 0x48;
  at[1] = 0xB8;
  std::memcpy(at + 2, &target, sizeof target);
  at[10] = 0xFF;
  at[11] = 0xE0;
}

CursorFrame g_frame;
const std::uint8_t* g_last_service = nullptr;
const void* g_last_cursor = nullptr;
bool g_last_allowed = false;
bool g_unreadable = false;
bool g_too_large = false;

bool ReadPicture(const void* cursor, window::HardwareCursorPicture* picture) {
  const auto* image = static_cast<const std::uint8_t*>(cursor) + kPicture;
  const std::uint8_t* pixels = nullptr;
  std::int32_t channels = 0;
  std::int32_t width = 0;
  std::int32_t height = 0;
  std::int32_t depth = 0;
  std::memcpy(&pixels, image + kPixels, sizeof pixels);
  std::memcpy(&channels, image + kChannels, sizeof channels);
  std::memcpy(&width, image + kWidth, sizeof width);
  std::memcpy(&height, image + kHeight, sizeof height);
  std::memcpy(&depth, image + kDepth, sizeof depth);
  if (pixels == nullptr || channels < 1 || channels > 4 || depth != 1 ||
      width < 1 || height < 1 || width > kLargestPicture ||
      height > kLargestPicture) {
    std::fprintf(stderr,
                 "  [input] Roblox's cursor picture reads as %dx%d, %d "
                 "channels, depth %d; Roblox draws the cursor\n",
                 width, height, channels, depth);
    return false;
  }
  const std::size_t count = static_cast<std::size_t>(width) * height;
  picture->width = width;
  picture->height = height;
  picture->rgba.resize(count * 4);
  std::uint8_t* out = picture->rgba.data();
  for (std::size_t i = 0; i < count; ++i, out += 4) {
    const std::uint8_t* in = pixels + i * static_cast<std::size_t>(channels);
    const bool gray = channels < 3;
    out[0] = in[0];
    out[1] = gray ? in[0] : in[1];
    out[2] = gray ? in[0] : in[2];
    out[3] = channels == 2 ? in[1] : channels == 4 ? in[3] : 0xFF;
  }
  return true;
}

bool Install(const RobloxImage& image, const CursorFrame& frame) {
  auto* entry = reinterpret_cast<std::uint8_t*>(image.base + frame.entry);
  const auto page_size = static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
  void* memory = mmap(nullptr, page_size, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (memory == MAP_FAILED) {
    return false;
  }
  auto* original = static_cast<std::uint8_t*>(memory);
  std::memcpy(original, entry, frame.prologue);
  WriteJump(original + frame.prologue, entry + frame.prologue);
  if (mprotect(memory, page_size, PROT_READ | PROT_EXEC) != 0) {
    munmap(memory, page_size);
    return false;
  }
  __builtin___clear_cache(reinterpret_cast<char*>(original),
                          reinterpret_cast<char*>(original + frame.prologue +
                                                  kJumpSize));
  g_frame = frame;
  blox7_cursor_frame_original = original;
  std::uint8_t patch[kLongestPrologue];
  std::memset(patch, 0xCC, sizeof patch);
  WriteJump(patch, reinterpret_cast<const void*>(&blox7_cursor_frame_entry));
  if (!WriteCode(entry, patch, frame.prologue)) {
    return false;
  }
  window::MarkHardwareCursorHooked();
  return true;
}

}  // namespace

std::optional<CursorFrame> FindCursorFrame(
    const RobloxImage& image, std::optional<std::uintptr_t> entry) {
  std::optional<CodeRange> function;
  if (entry) {
    function = FunctionAround(image, *entry);
    if (!function || function->start != *entry ||
        !UsesAnchor(image, *function)) {
      return std::nullopt;
    }
  } else {
    const std::optional<std::uintptr_t> anchor = FindString(image, kAnchor);
    const std::optional<std::uintptr_t> use =
        anchor ? FindLea(image, *anchor) : std::nullopt;
    if (use) {
      function = FunctionAround(image, *use);
    }
  }
  return function ? ReadCursorFrame(image, *function) : std::nullopt;
}

void HandCursorToWindows(std::uintptr_t base,
                         const std::filesystem::path& cache_file) {
  const char* setting = std::getenv("BLOX7_HARDWARE_CURSOR");
  if (setting != nullptr && std::strcmp(setting, "0") == 0) {
    std::fprintf(stderr, "  [input] Roblox draws the cursor "
                         "(BLOX7_HARDWARE_CURSOR=0)\n");
    return;
  }
  const std::optional<RobloxImage> image = ReadRobloxImage(base);
  if (!image) {
    return;
  }
  const std::string build_id = RobloxBuildId(*image);
  const CachedCodeSite cached = build_id.empty()
                                    ? CachedCodeSite{}
                                    : ReadCodeSiteCache(cache_file, build_id);
  std::optional<CursorFrame> frame;
  if (cached.rva) {
    frame = FindCursorFrame(*image, cached.rva);
  }
  if (!frame && (!cached.known || cached.rva)) {
    frame = FindCursorFrame(*image, std::nullopt);
    if (!build_id.empty()) {
      WriteCodeSiteCache(cache_file, build_id,
                         frame ? std::optional<std::uintptr_t>(frame->entry)
                               : std::nullopt);
    }
  }
  if (!frame) {
    std::fprintf(stderr,
                 "  [input] Roblox draws the cursor, its cursor code is not "
                 "known in this Roblox build\n");
    return;
  }
  if (!Install(*image, *frame)) {
    std::fprintf(stderr,
                 "  [input] Roblox draws the cursor, +0x%zx cannot be "
                 "written\n",
                 static_cast<std::size_t>(frame->entry));
    return;
  }
  std::fprintf(stderr, "  [input] Windows draws Roblox's cursor (+0x%zx)\n",
               static_cast<std::size_t>(frame->entry));
}

}  // namespace runtime
}  // namespace blox7

extern "C" void blox7_cursor_frame_seen(std::uint8_t* mouse_service) {
  using blox7::runtime::g_frame;
  const bool allowed =
      !blox7::runtime::g_unreadable && blox7::window::HardwareCursorAllowed();
  const void* cursor = nullptr;
  if (allowed) {
    std::memcpy(&cursor, mouse_service + g_frame.cursor, sizeof cursor);
  }
  if (mouse_service != blox7::runtime::g_last_service ||
      cursor != blox7::runtime::g_last_cursor ||
      allowed != blox7::runtime::g_last_allowed) {
    blox7::runtime::g_last_service = mouse_service;
    blox7::runtime::g_last_cursor = cursor;
    blox7::runtime::g_last_allowed = allowed;
    blox7::window::HardwareCursorPicture picture;
    blox7::runtime::g_unreadable =
        blox7::runtime::g_unreadable ||
        (cursor != nullptr && !blox7::runtime::ReadPicture(cursor, &picture));
    blox7::runtime::g_too_large = !blox7::window::HardwareCursorFits(picture);
    if (blox7::runtime::g_unreadable || blox7::runtime::g_too_large) {
      picture = {};
    }
    blox7::window::PostHardwareCursor(std::move(picture));
  }
  std::uint8_t& flags = mouse_service[g_frame.flags];
  const auto wanted = static_cast<std::uint8_t>(
      allowed && !blox7::runtime::g_unreadable && !blox7::runtime::g_too_large
          ? flags | g_frame.hardware_bit
          : flags & ~g_frame.hardware_bit);
  if (flags != wanted) {
    flags = wanted;
  }
}
