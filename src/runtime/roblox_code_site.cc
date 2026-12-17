#include "runtime/roblox_code_site.h"

#include <sys/mman.h>
#include <unistd.h>

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <system_error>

namespace blox7 {
namespace runtime {
namespace {

constexpr char kCacheVersion[] = "1";

bool IsX86Image(const Elf64_Ehdr* header) {
  return std::memcmp(header->e_ident, ELFMAG, SELFMAG) == 0 &&
         header->e_ident[EI_CLASS] == ELFCLASS64 &&
         header->e_machine == EM_X86_64 &&
         header->e_phentsize == sizeof(Elf64_Phdr);
}

}  // namespace

std::optional<RobloxImage> ReadRobloxImage(std::uintptr_t base) {
  if (base == 0) {
    return std::nullopt;
  }
  const auto* header = reinterpret_cast<const Elf64_Ehdr*>(base);
  if (!IsX86Image(header)) {
    return std::nullopt;
  }
  RobloxImage image;
  image.base = base;
  image.segments = reinterpret_cast<const Elf64_Phdr*>(base + header->e_phoff);
  image.count = header->e_phnum;
  for (std::size_t i = 0; i < image.count && image.text == nullptr; ++i) {
    if (image.segments[i].p_type == PT_LOAD &&
        (image.segments[i].p_flags & PF_X) != 0) {
      image.text = &image.segments[i];
    }
  }
  if (image.text == nullptr) {
    return std::nullopt;
  }
  return image;
}

bool IsLoaded(const RobloxImage& image, std::uintptr_t vaddr,
              std::size_t size) {
  for (std::size_t i = 0; i < image.count; ++i) {
    const Elf64_Phdr& load = image.segments[i];
    if (load.p_type == PT_LOAD && vaddr >= load.p_vaddr &&
        vaddr - load.p_vaddr <= load.p_filesz &&
        size <= load.p_filesz - (vaddr - load.p_vaddr)) {
      return true;
    }
  }
  return false;
}

std::string RobloxBuildId(const RobloxImage& image) {
  static const char kHex[] = "0123456789abcdef";
  for (std::size_t i = 0; i < image.count; ++i) {
    const Elf64_Phdr& note_segment = image.segments[i];
    if (note_segment.p_type != PT_NOTE ||
        !IsLoaded(image, note_segment.p_vaddr, note_segment.p_filesz)) {
      continue;
    }
    const auto* at =
        reinterpret_cast<const std::uint8_t*>(image.base + note_segment.p_vaddr);
    const std::uint8_t* const end = at + note_segment.p_filesz;
    while (static_cast<std::size_t>(end - at) >= sizeof(Elf64_Nhdr)) {
      Elf64_Nhdr note;
      std::memcpy(&note, at, sizeof note);
      const std::size_t name_size =
          (std::size_t{note.n_namesz} + 3) & ~std::size_t{3};
      const std::size_t desc_size =
          (std::size_t{note.n_descsz} + 3) & ~std::size_t{3};
      if (name_size + desc_size >
          static_cast<std::size_t>(end - at) - sizeof note) {
        break;
      }
      const std::uint8_t* name = at + sizeof note;
      const std::uint8_t* desc = name + name_size;
      at = desc + desc_size;
      if (note.n_type != NT_GNU_BUILD_ID || note.n_namesz != 4 ||
          std::memcmp(name, "GNU", 4) != 0) {
        continue;
      }
      std::string id;
      for (std::size_t k = 0; k < note.n_descsz; ++k) {
        id += kHex[desc[k] >> 4];
        id += kHex[desc[k] & 15];
      }
      return id;
    }
  }
  return {};
}

CachedCodeSite ReadCodeSiteCache(const std::filesystem::path& file,
                                 const std::string& build_id) {
  CachedCodeSite cached;
  std::ifstream input(file);
  std::string version;
  std::string id;
  std::string site;
  if (!(input >> version >> id >> site) || version != kCacheVersion ||
      id != build_id) {
    return cached;
  }
  if (site == "none") {
    cached.known = true;
    return cached;
  }
  char* end = nullptr;
  const unsigned long long rva = std::strtoull(site.c_str(), &end, 16);
  if (end != site.c_str() && *end == '\0') {
    cached.known = true;
    cached.rva = static_cast<std::uintptr_t>(rva);
  }
  return cached;
}

void WriteCodeSiteCache(const std::filesystem::path& file,
                        const std::string& build_id,
                        std::optional<std::uintptr_t> rva) {
  std::error_code error;
  std::filesystem::create_directories(file.parent_path(), error);
  std::filesystem::path temporary = file;
  temporary += ".tmp." + std::to_string(getpid());
  bool written = false;
  {
    std::ofstream output(temporary, std::ios::trunc);
    output << kCacheVersion << ' ' << build_id << ' ';
    if (rva) {
      output << std::hex << *rva;
    } else {
      output << "none";
    }
    output << '\n';
    written = static_cast<bool>(output.flush());
  }
  if (written) {
    std::filesystem::rename(temporary, file, error);
  }
  if (!written || error) {
    std::filesystem::remove(temporary, error);
  }
}

bool WriteCode(void* at, const void* bytes, std::size_t size) {
  const auto page_size = static_cast<std::uintptr_t>(sysconf(_SC_PAGESIZE));
  const auto first = reinterpret_cast<std::uintptr_t>(at);
  const std::uintptr_t start = first & ~(page_size - 1);
  const std::uintptr_t end = (first + size + page_size - 1) & ~(page_size - 1);
  void* pages = reinterpret_cast<void*>(start);
  if (mprotect(pages, end - start, PROT_READ | PROT_WRITE) != 0) {
    return false;
  }
  std::memcpy(at, bytes, size);
  __builtin___clear_cache(static_cast<char*>(at), static_cast<char*>(at) + size);
  return mprotect(pages, end - start, PROT_READ | PROT_EXEC) == 0;
}

bool WriteData(void* at, const void* bytes, std::size_t size) {
  const auto page_size = static_cast<std::uintptr_t>(sysconf(_SC_PAGESIZE));
  const auto first = reinterpret_cast<std::uintptr_t>(at);
  const std::uintptr_t start = first & ~(page_size - 1);
  const std::uintptr_t end = (first + size + page_size - 1) & ~(page_size - 1);
  void* pages = reinterpret_cast<void*>(start);
  if (mprotect(pages, end - start, PROT_READ | PROT_WRITE) != 0) {
    return false;
  }
  std::memcpy(at, bytes, size);
  return mprotect(pages, end - start, PROT_READ) == 0;
}

}  // namespace runtime
}  // namespace blox7
