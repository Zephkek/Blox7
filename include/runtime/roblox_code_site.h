#ifndef BLOX7_RUNTIME_ROBLOX_CODE_SITE_H_
#define BLOX7_RUNTIME_ROBLOX_CODE_SITE_H_

#include <elf.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace blox7 {
namespace runtime {

struct RobloxImage {
  std::uintptr_t base = 0;
  const Elf64_Phdr* segments = nullptr;
  std::size_t count = 0;
  const Elf64_Phdr* text = nullptr;
};

std::optional<RobloxImage> ReadRobloxImage(std::uintptr_t base);
bool IsLoaded(const RobloxImage& image, std::uintptr_t vaddr,
              std::size_t size);
std::string RobloxBuildId(const RobloxImage& image);

struct CachedCodeSite {
  bool known = false;
  std::optional<std::uintptr_t> rva;
};

CachedCodeSite ReadCodeSiteCache(const std::filesystem::path& file,
                                 const std::string& build_id);
void WriteCodeSiteCache(const std::filesystem::path& file,
                        const std::string& build_id,
                        std::optional<std::uintptr_t> rva);
bool WriteCode(void* at, const void* bytes, std::size_t size);

constexpr std::size_t kJumpSize = 12;
void WriteJump(std::uint8_t* at, const void* target);

}  // namespace runtime
}  // namespace blox7

#endif  // BLOX7_RUNTIME_ROBLOX_CODE_SITE_H_
