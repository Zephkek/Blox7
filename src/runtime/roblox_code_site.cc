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

#ifndef BLOX7_BUILD_GIT_COMMIT
#define BLOX7_BUILD_GIT_COMMIT "unknown"
#endif

constexpr char kCacheVersion[] = "1";
constexpr char kMissed[] = "none-" BLOX7_BUILD_GIT_COMMIT;
constexpr std::uint8_t kEhPeUdata4 = 0x03;
constexpr std::uint8_t kEhPeDatarelSdata4 = 0x3B;

bool IsX86Image(const Elf64_Ehdr* header) {
  return std::memcmp(header->e_ident, ELFMAG, SELFMAG) == 0 &&
         header->e_ident[EI_CLASS] == ELFCLASS64 &&
         header->e_machine == EM_X86_64 &&
         header->e_phentsize == sizeof(Elf64_Phdr);
}

std::size_t EncodedSize(std::uint8_t encoding) {
  switch (encoding & 0x0F) {
    case 0x02:
    case 0x0A:
      return 2;
    case 0x03:
    case 0x0B:
      return 4;
    case 0x04:
    case 0x0C:
      return 8;
    default:
      return 0;
  }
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

const std::uint8_t* At(const RobloxImage& image, std::uintptr_t vaddr) {
  return reinterpret_cast<const std::uint8_t*>(image.base + vaddr);
}

bool InText(const RobloxImage& image, std::uintptr_t vaddr, std::size_t size) {
  const Elf64_Phdr& text = *image.text;
  return vaddr >= text.p_vaddr && vaddr - text.p_vaddr <= text.p_filesz &&
         size <= text.p_filesz - (vaddr - text.p_vaddr);
}

bool InData(const RobloxImage& image, std::uintptr_t vaddr, std::size_t size) {
  for (std::size_t i = 0; i < image.count; ++i) {
    const Elf64_Phdr& load = image.segments[i];
    if (load.p_type == PT_LOAD && (load.p_flags & PF_W) != 0 &&
        vaddr >= load.p_vaddr && vaddr - load.p_vaddr <= load.p_memsz &&
        size <= load.p_memsz - (vaddr - load.p_vaddr)) {
      return true;
    }
  }
  return false;
}

std::optional<CodeRange> FunctionAround(const RobloxImage& image,
                                        std::uintptr_t vaddr) {
  const Elf64_Phdr* frames = nullptr;
  for (std::size_t i = 0; i < image.count; ++i) {
    if (image.segments[i].p_type == PT_GNU_EH_FRAME) {
      frames = &image.segments[i];
    }
  }
  if (frames == nullptr || frames->p_filesz < 8 ||
      !IsLoaded(image, frames->p_vaddr, frames->p_filesz)) {
    return std::nullopt;
  }
  const std::uint8_t* header = At(image, frames->p_vaddr);
  const std::size_t pointer_size = EncodedSize(header[1]);
  if (header[0] != 1 || header[2] != kEhPeUdata4 ||
      header[3] != kEhPeDatarelSdata4 || pointer_size == 0) {
    return std::nullopt;
  }
  const std::size_t count_at = 4 + pointer_size;
  std::uint32_t count = 0;
  if (frames->p_filesz < count_at + sizeof count) {
    return std::nullopt;
  }
  std::memcpy(&count, header + count_at, sizeof count);
  const std::uint8_t* table = header + count_at + sizeof count;
  if (count < 2 ||
      (frames->p_filesz - count_at - sizeof count) / 8 < std::size_t{count}) {
    return std::nullopt;
  }
  const auto start_of = [&](std::uint32_t index) {
    std::int32_t relative = 0;
    std::memcpy(&relative, table + std::size_t{index} * 8, sizeof relative);
    return static_cast<std::int64_t>(frames->p_vaddr) + relative;
  };
  const auto target = static_cast<std::int64_t>(vaddr);
  std::uint32_t low = 0;
  std::uint32_t high = count;
  while (high - low > 1) {
    const std::uint32_t middle = low + (high - low) / 2;
    if (start_of(middle) <= target) {
      low = middle;
    } else {
      high = middle;
    }
  }
  if (low + 1 >= count || start_of(low) > target ||
      start_of(low + 1) <= target || start_of(low) < 0) {
    return std::nullopt;
  }
  return CodeRange{static_cast<std::uintptr_t>(start_of(low)),
                   static_cast<std::uintptr_t>(start_of(low + 1))};
}

std::optional<std::uintptr_t> FindString(const RobloxImage& image,
                                         std::string_view text) {
  std::optional<std::uintptr_t> found;
  for (std::size_t i = 0; i < image.count; ++i) {
    const Elf64_Phdr& load = image.segments[i];
    if (load.p_type != PT_LOAD || load.p_filesz <= text.size()) {
      continue;
    }
    const std::uint8_t* data = At(image, load.p_vaddr);
    const std::size_t last = load.p_filesz - text.size() - 1;
    for (std::size_t at = 0; at <= last;) {
      const void* hit = std::memchr(data + at, text[0], last + 1 - at);
      if (hit == nullptr) {
        break;
      }
      at = static_cast<std::size_t>(static_cast<const std::uint8_t*>(hit) -
                                    data);
      if ((at == 0 || data[at - 1] == 0) && data[at + text.size()] == 0 &&
          std::memcmp(data + at, text.data(), text.size()) == 0) {
        if (found) {
          return std::nullopt;
        }
        found = load.p_vaddr + at;
      }
      ++at;
    }
  }
  return found;
}

std::optional<std::uintptr_t> RipTarget(const std::uint8_t* code,
                                        std::size_t size, std::size_t at,
                                        std::uintptr_t vaddr) {
  if (at == 0 || size - at < 6 || code[at] != 0x8D ||
      (code[at - 1] != 0x48 && code[at - 1] != 0x4C) ||
      (code[at + 1] & 0xC7) != 0x05) {
    return std::nullopt;
  }
  std::int32_t displacement = 0;
  std::memcpy(&displacement, code + at + 2, sizeof displacement);
  return static_cast<std::uintptr_t>(static_cast<std::int64_t>(vaddr + at + 6) +
                                     displacement);
}

std::optional<std::uintptr_t> FindLea(const RobloxImage& image,
                                      std::uintptr_t target) {
  const Elf64_Phdr& text = *image.text;
  const std::uint8_t* code = At(image, text.p_vaddr);
  const std::size_t size = text.p_filesz;
  std::optional<std::uintptr_t> found;
  for (std::size_t at = 1; at < size;) {
    const void* hit = std::memchr(code + at, 0x8D, size - at);
    if (hit == nullptr) {
      break;
    }
    at = static_cast<std::size_t>(static_cast<const std::uint8_t*>(hit) - code);
    if (RipTarget(code, size, at, text.p_vaddr) == target) {
      if (found) {
        return std::nullopt;
      }
      found = text.p_vaddr + at - 1;
    }
    ++at;
  }
  return found;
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
  if (site == kMissed) {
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
      output << kMissed;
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
