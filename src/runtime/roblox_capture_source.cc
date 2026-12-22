#include "runtime/roblox_capture_source.h"

#include <elf.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

namespace blox7 {
namespace runtime {
namespace {

constexpr char kSourceType[] = "N3RBX6RVideo26AndroidGraphicBufferSourceE";
constexpr std::size_t kRenderBufferSlot = 2;
constexpr std::size_t kPollSlot = 3;
constexpr std::size_t kStateReach = 64;
constexpr std::size_t kRenderBufferReach = 0x400;
constexpr std::size_t kWindowBufferCall = 3;
constexpr int kRendering = 1;

using RenderBuffer = bool (*)(void* source, void* device, std::shared_ptr<void>* buffer, std::uintptr_t,
                              std::uintptr_t, std::uintptr_t);

RenderBuffer g_render_buffer = nullptr;
std::size_t g_state_offset = 0;

bool RenderBufferOrNone(void* source, void* device, std::shared_ptr<void>* buffer, std::uintptr_t a,
                        std::uintptr_t b, std::uintptr_t c) {
  const bool given = g_render_buffer(source, device, buffer, a, b, c);
  if (!given || *buffer != nullptr ||
      __atomic_load_n(reinterpret_cast<const int*>(static_cast<const char*>(source) + g_state_offset),
                      __ATOMIC_ACQUIRE) != kRendering) {
    return given;
  }
  buffer->reset();
  return false;
}

bool IsRex(std::uint8_t byte) { return (byte & 0xF0) == 0x40; }

std::optional<std::size_t> StateLoad(const std::uint8_t* code, std::size_t size, std::size_t at,
                                     std::size_t* next) {
  if (at < size && IsRex(code[at])) ++at;
  if (at + 3 > size || code[at] != 0x8B || (code[at + 1] & 0xC7) != 0x47) return std::nullopt;
  *next = at + 3;
  return code[at + 2];
}

bool ComparesWithStopped(const std::uint8_t* code, std::size_t size, std::size_t at) {
  if (at < size && IsRex(code[at])) ++at;
  return at + 3 <= size && code[at] == 0x83 && (code[at + 1] & 0xF8) == 0xF8 && code[at + 2] == 3;
}

bool CallsWindowBuffer(const std::uint8_t* code, std::size_t size) {
  const std::uint8_t call[kWindowBufferCall] = {0xFF, 0x50, 0x30};
  return memmem(code, size, call, sizeof call) != nullptr;
}

bool InRelro(const RobloxImage& image, std::uintptr_t vaddr, std::size_t size) {
  for (std::size_t i = 0; i < image.count; ++i) {
    const Elf64_Phdr& relro = image.segments[i];
    if (relro.p_type == PT_GNU_RELRO && vaddr >= relro.p_vaddr && vaddr - relro.p_vaddr + size <= relro.p_memsz)
      return true;
  }
  return false;
}

std::optional<std::uintptr_t> FindPointer(const RobloxImage& image, std::uintptr_t value, bool primary) {
  std::optional<std::uintptr_t> found;
  for (std::size_t i = 0; i < image.count; ++i) {
    const Elf64_Phdr& load = image.segments[i];
    if (load.p_type != PT_LOAD || (load.p_flags & PF_W) == 0) continue;
    const std::uintptr_t begin = (image.base + load.p_vaddr + 15) & ~std::uintptr_t{7};
    const std::uintptr_t end = image.base + load.p_vaddr + load.p_filesz;
    for (std::uintptr_t at = begin; at + 8 <= end; at += 8) {
      std::uint64_t word = 0;
      std::memcpy(&word, reinterpret_cast<const void*>(at), sizeof word);
      if (word != value) continue;
      if (primary) {
        std::uint64_t offset_to_top = 0;
        std::memcpy(&offset_to_top, reinterpret_cast<const void*>(at - 8), sizeof offset_to_top);
        if (offset_to_top != 0) continue;
      }
      if (found) return std::nullopt;
      found = at - image.base;
    }
  }
  return found;
}

std::optional<std::uintptr_t> Slot(const RobloxImage& image, std::uintptr_t vtable, std::size_t slot) {
  const std::uintptr_t at = vtable + slot * 8;
  if (!IsLoaded(image, at, 8)) return std::nullopt;
  std::uint64_t target = 0;
  std::memcpy(&target, reinterpret_cast<const void*>(image.base + at), sizeof target);
  if (target < image.base + image.text->p_vaddr ||
      target - image.base - image.text->p_vaddr >= image.text->p_filesz) {
    return std::nullopt;
  }
  return target - image.base;
}

const std::uint8_t* Code(const RobloxImage& image, std::uintptr_t vaddr, std::size_t* size) {
  const std::uintptr_t text_end = image.text->p_vaddr + image.text->p_filesz;
  *size = std::min<std::size_t>(kRenderBufferReach, text_end - vaddr);
  return reinterpret_cast<const std::uint8_t*>(image.base + vaddr);
}

bool IsCaptureSourceVtable(const RobloxImage& image, std::uintptr_t vtable) {
  if (!IsLoaded(image, vtable - 8, 8)) return false;
  std::uint64_t info = 0;
  std::memcpy(&info, reinterpret_cast<const void*>(image.base + vtable - 8), sizeof info);
  if (info < image.base || !IsLoaded(image, info - image.base + 8, 8)) return false;
  std::uint64_t name = 0;
  std::memcpy(&name, reinterpret_cast<const void*>(info + 8), sizeof name);
  if (name < image.base || !IsLoaded(image, name - image.base, sizeof kSourceType)) return false;
  return std::memcmp(reinterpret_cast<const void*>(name), kSourceType, sizeof kSourceType) == 0;
}

}  // namespace

std::optional<std::uintptr_t> FindVtableByTypeName(const RobloxImage& image, const char* type_name) {
  std::string needle(type_name);
  needle.push_back('\0');
  std::optional<std::uintptr_t> info;
  for (std::size_t i = 0; i < image.count; ++i) {
    const Elf64_Phdr& load = image.segments[i];
    if (load.p_type != PT_LOAD || (load.p_flags & PF_W) != 0) continue;
    const auto* at = reinterpret_cast<const char*>(image.base + load.p_vaddr);
    const char* const end = at + load.p_filesz;
    while (at < end) {
      const void* hit = memmem(at, static_cast<std::size_t>(end - at), needle.data(), needle.size());
      if (hit == nullptr) break;
      if (const std::optional<std::uintptr_t> field =
              FindPointer(image, reinterpret_cast<std::uintptr_t>(hit), false)) {
        if (info) return std::nullopt;
        info = field;
      }
      at = static_cast<const char*>(hit) + 1;
    }
  }
  if (!info) return std::nullopt;
  const std::optional<std::uintptr_t> slot = FindPointer(image, image.base + *info - 8, true);
  if (!slot) return std::nullopt;
  return *slot + 8;
}

std::optional<std::size_t> CaptureSourceStateOffset(const std::uint8_t* render_buffer,
                                                    std::size_t render_buffer_size, const std::uint8_t* poll,
                                                    std::size_t poll_size) {
  std::optional<std::size_t> from_render_buffer;
  const std::size_t render_reach = std::min(render_buffer_size, kStateReach);
  for (std::size_t at = 0; at < render_reach && !from_render_buffer; ++at) {
    std::size_t next = 0;
    from_render_buffer = StateLoad(render_buffer, render_buffer_size, at, &next);
  }
  if (!from_render_buffer || !CallsWindowBuffer(render_buffer, render_buffer_size)) return std::nullopt;
  const std::size_t poll_reach = std::min(poll_size, kStateReach);
  for (std::size_t at = 0; at < poll_reach; ++at) {
    std::size_t next = 0;
    const std::optional<std::size_t> offset = StateLoad(poll, poll_size, at, &next);
    if (offset && *offset == *from_render_buffer && ComparesWithStopped(poll, poll_size, next)) return offset;
  }
  return std::nullopt;
}

void* CaptureBufferFilter(void* render_buffer, std::size_t state_offset) {
  g_render_buffer = reinterpret_cast<RenderBuffer>(render_buffer);
  g_state_offset = state_offset;
  return reinterpret_cast<void*>(&RenderBufferOrNone);
}

bool LetCaptureSourceRun(std::uintptr_t base, const std::filesystem::path& cache_file, const char* renderer) {
  const std::optional<RobloxImage> image = ReadRobloxImage(base);
  if (!image) return false;
  const std::string build_id = RobloxBuildId(*image);
  const CachedCodeSite cached = build_id.empty() ? CachedCodeSite{} : ReadCodeSiteCache(cache_file, build_id);
  std::optional<std::uintptr_t> vtable;
  if (cached.rva && IsCaptureSourceVtable(*image, *cached.rva)) {
    vtable = cached.rva;
  } else if (!cached.known || cached.rva) {
    vtable = FindVtableByTypeName(*image, kSourceType);
    if (!build_id.empty()) WriteCodeSiteCache(cache_file, build_id, vtable);
  }
  if (!vtable) {
    std::fprintf(stderr, "  [graphics] F12 on %s: this Roblox build has no capture source to adjust\n", renderer);
    return false;
  }
  const std::optional<std::uintptr_t> render_buffer = Slot(*image, *vtable, kRenderBufferSlot);
  const std::optional<std::uintptr_t> poll = Slot(*image, *vtable, kPollSlot);
  std::optional<std::size_t> state;
  if (render_buffer && poll) {
    std::size_t render_size = 0;
    std::size_t poll_size = 0;
    const std::uint8_t* render_code = Code(*image, *render_buffer, &render_size);
    const std::uint8_t* poll_code = Code(*image, *poll, &poll_size);
    state = CaptureSourceStateOffset(render_code, render_size, poll_code, poll_size);
  }
  if (!state) {
    std::fprintf(stderr,
                 "  [graphics] F12 on %s: the capture source at +0x%zx looks different in this Roblox "
                 "build, left as is\n",
                 renderer, static_cast<std::size_t>(*vtable));
    return false;
  }
  const std::uintptr_t slot = *vtable + kRenderBufferSlot * 8;
  void* const filter = CaptureBufferFilter(reinterpret_cast<void*>(base + *render_buffer), *state);
  if (!InRelro(*image, slot, sizeof filter) ||
      !WriteData(reinterpret_cast<void*>(base + slot), &filter, sizeof filter)) {
    std::fprintf(stderr, "  [graphics] F12 on %s: the capture source at +0x%zx cannot be written\n", renderer,
                 static_cast<std::size_t>(*vtable));
    return false;
  }
  std::fprintf(stderr, "  [graphics] F12 records from the %s window (capture source +0x%zx)\n", renderer,
               static_cast<std::size_t>(*vtable));
  return true;
}

}  // namespace runtime
}  // namespace blox7
