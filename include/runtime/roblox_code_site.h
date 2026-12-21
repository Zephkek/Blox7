#ifndef BLOX7_RUNTIME_ROBLOX_CODE_SITE_H_
#define BLOX7_RUNTIME_ROBLOX_CODE_SITE_H_

#include <elf.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace blox7 {
namespace runtime {

struct RobloxImage {
  std::uintptr_t base = 0;
  const Elf64_Phdr* segments = nullptr;
  std::size_t count = 0;
  const Elf64_Phdr* text = nullptr;
};

struct CodeRange {
  std::uintptr_t start = 0;
  std::uintptr_t end = 0;
};

std::optional<RobloxImage> ReadRobloxImage(std::uintptr_t base);
bool IsLoaded(const RobloxImage& image, std::uintptr_t vaddr,
              std::size_t size);
std::string RobloxBuildId(const RobloxImage& image);

const std::uint8_t* At(const RobloxImage& image, std::uintptr_t vaddr);
bool InText(const RobloxImage& image, std::uintptr_t vaddr, std::size_t size);
bool InData(const RobloxImage& image, std::uintptr_t vaddr, std::size_t size);
std::optional<CodeRange> FunctionAround(const RobloxImage& image,
                                        std::uintptr_t vaddr);
std::optional<std::uintptr_t> FindString(const RobloxImage& image,
                                         std::string_view text);
std::optional<std::uintptr_t> RipTarget(const std::uint8_t* code,
                                        std::size_t size, std::size_t at,
                                        std::uintptr_t vaddr);
std::optional<std::uintptr_t> FindLea(const RobloxImage& image,
                                      std::uintptr_t target);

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
bool WriteData(void* at, const void* bytes, std::size_t size);

}  // namespace runtime
}  // namespace blox7

#endif  // BLOX7_RUNTIME_ROBLOX_CODE_SITE_H_
