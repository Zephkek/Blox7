#include <elf.h>
#include <sys/mman.h>
#include <time.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

#include "runtime/roblox_code_site.h"
#include "runtime/roblox_mouse_lock.h"

namespace {

using blox7::runtime::FindMouseLockSite;
using blox7::runtime::MouseLockSite;
using blox7::runtime::ReadMouseLock;
using blox7::runtime::ReadRobloxImage;
using blox7::runtime::RobloxImage;

constexpr std::size_t kImageSize = 0x4000;
constexpr std::size_t kExportAt = 0x1000;
constexpr std::size_t kWindowAt = 0x1800;
constexpr std::size_t kReaderAt = 0x1C00;
constexpr std::size_t kSecondReaderAt = 0x1E00;
constexpr std::size_t kLockAt = 0x2400;
constexpr std::int32_t kInput = 0x1308;
constexpr std::int32_t kState = 0x90;

int g_failures = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

double Now() {
  timespec t{};
  clock_gettime(CLOCK_MONOTONIC, &t);
  return static_cast<double>(t.tv_sec) * 1e3 + static_cast<double>(t.tv_nsec) / 1e6;
}

std::string Describe(const std::optional<MouseLockSite>& site) {
  if (!site) return "none";
  char text[96];
  std::snprintf(text, sizeof text, "%zx:%d:%x:%x", static_cast<std::size_t>(site->main_window), site->window,
                static_cast<unsigned>(site->input), static_cast<unsigned>(site->state));
  return text;
}

enum class Shape { kReader, kInline };

enum class Damage {
  kNone,
  kNoWindowCall,
  kComparedWithTwo,
  kInputFromOtherRegister,
  kStateFromOtherRegister,
  kNotEqual,
  kOddInput,
  kTwoExports,
};

struct Region {
  std::uint8_t* base = nullptr;
  std::size_t size = 0;
  Region() = default;
  Region(const Region&) = delete;
  Region& operator=(const Region&) = delete;
  ~Region() {
    if (base != nullptr) munmap(base, size);
  }
};

struct Asm {
  std::vector<std::uint8_t> bytes;
  std::size_t origin = 0;
  void Put(std::initializer_list<std::uint8_t> more) { bytes.insert(bytes.end(), more); }
  void Put32(std::uint32_t value) {
    for (int i = 0; i < 4; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
  }
  void Call(std::size_t target) {
    Put({0xE8});
    Put32(static_cast<std::uint32_t>(static_cast<std::int64_t>(target) -
                                     static_cast<std::int64_t>(origin + bytes.size() + 4)));
  }
};

std::vector<std::uint8_t> FakeExport(Shape shape, Damage damage, std::size_t origin, std::size_t reader) {
  Asm a;
  a.origin = origin;
  if (shape == Shape::kReader) {
    a.Put({0x55, 0x48, 0x89, 0xE5, 0x53, 0x48, 0x83, 0xEC, 0x18, 0xBF, 0x04, 0x00, 0x00, 0x00});
    if (damage == Damage::kNoWindowCall) {
      a.Put({0x90, 0x90, 0x90, 0x90, 0x90});
    } else {
      a.Call(kWindowAt);
    }
    a.Put({0x48, 0x89, 0xC7});
    a.Call(reader);
    a.Put({0x48, 0x83, 0xC4, 0x18, 0x5B, 0x5D, 0xC3});
    return a.bytes;
  }
  a.Put({0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x48, 0x83, 0xEC, 0x18, 0xBF, 0x04, 0x00, 0x00, 0x00});
  if (damage == Damage::kNoWindowCall) {
    a.Put({0x90, 0x90, 0x90, 0x90, 0x90});
  } else {
    a.Call(kWindowAt);
  }
  a.Put({0x48, 0x89, 0xC3, 0x48, 0x05, 0xD0, 0x05, 0x00, 0x00, 0x4C, 0x8D, 0x75, 0xD0, 0x49, 0x89, 0x06, 0x41, 0xC6,
         0x46, 0x08, 0x00, 0x4C, 0x89, 0xF7});
  a.Call(kLockAt);
  a.Put({0x48, 0x8B, static_cast<std::uint8_t>(damage == Damage::kInputFromOtherRegister ? 0x86 : 0x83)});
  a.Put32(damage == Damage::kOddInput ? kInput + 4 : kInput);
  a.Put({0x83, static_cast<std::uint8_t>(damage == Damage::kStateFromOtherRegister ? 0xB9 : 0xB8)});
  a.Put32(kState);
  a.Put({static_cast<std::uint8_t>(damage == Damage::kComparedWithTwo ? 2 : 1), 0x0F,
         static_cast<std::uint8_t>(damage == Damage::kNotEqual ? 0x95 : 0x94), 0xC3, 0x4C, 0x89, 0xF7});
  a.Call(kLockAt);
  a.Put({0x89, 0xD8, 0x48, 0x83, 0xC4, 0x18, 0x5B, 0x41, 0x5E, 0x41, 0x5F, 0x5D, 0xC3});
  return a.bytes;
}

void PutStateRead(Asm* a, Damage damage) {
  a->Put({0x49, 0x8B, static_cast<std::uint8_t>(damage == Damage::kInputFromOtherRegister ? 0x83 : 0x86)});
  a->Put32(damage == Damage::kOddInput ? kInput + 4 : kInput);
  a->Put({0x44, 0x8B, static_cast<std::uint8_t>(damage == Damage::kStateFromOtherRegister ? 0xB1 : 0xB0)});
  a->Put32(kState);
}

std::vector<std::uint8_t> FakeReader(Damage damage, std::size_t origin) {
  Asm a;
  a.origin = origin;
  a.Put({0x55, 0x48, 0x89, 0xE5, 0x41, 0x56, 0x53, 0x49, 0x89, 0xFE, 0x48, 0x8D, 0x5F, 0x50, 0xBE, 0x01, 0x00, 0x00,
         0x00, 0x48, 0x89, 0xDF});
  a.Call(kLockAt);
  PutStateRead(&a, damage);
  a.Put({0xBE, 0x01, 0x00, 0x00, 0x00, 0x48, 0x89, 0xDF});
  a.Call(kLockAt);
  a.Put({0x41, 0x83, 0xFE, static_cast<std::uint8_t>(damage == Damage::kComparedWithTwo ? 2 : 1), 0x0F,
         static_cast<std::uint8_t>(damage == Damage::kNotEqual ? 0x95 : 0x94), 0xC0, 0x5B, 0x41, 0x5E, 0x5D, 0xC3});
  return a.bytes;
}

bool MakeFake(Shape shape, Damage damage, void* window, Region* region) {
  void* p = mmap(nullptr, kImageSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED) return false;
  region->base = static_cast<std::uint8_t*>(p);
  region->size = kImageSize;
  std::uint8_t* base = region->base;
  std::memset(base + 0x400, 0xCC, kImageSize - 0x400);
  auto* header = reinterpret_cast<Elf64_Ehdr*>(base);
  std::memcpy(header->e_ident, ELFMAG, SELFMAG);
  header->e_ident[EI_CLASS] = ELFCLASS64;
  header->e_ident[EI_DATA] = ELFDATA2LSB;
  header->e_ident[EI_VERSION] = EV_CURRENT;
  header->e_type = ET_DYN;
  header->e_machine = EM_X86_64;
  header->e_phoff = sizeof(Elf64_Ehdr);
  header->e_phentsize = sizeof(Elf64_Phdr);
  header->e_phnum = 1;
  auto* segment = reinterpret_cast<Elf64_Phdr*>(base + header->e_phoff);
  segment->p_type = PT_LOAD;
  segment->p_flags = PF_R | PF_X;
  segment->p_filesz = segment->p_memsz = kImageSize;
  const std::vector<std::uint8_t> exported = FakeExport(shape, damage, kExportAt, kReaderAt);
  std::memcpy(base + kExportAt, exported.data(), exported.size());
  if (damage == Damage::kTwoExports) {
    const std::vector<std::uint8_t> again = FakeExport(shape, Damage::kNone, kExportAt + exported.size(),
                                                       kSecondReaderAt);
    std::memcpy(base + kExportAt + exported.size(), again.data(), again.size());
    const std::vector<std::uint8_t> reader = FakeReader(Damage::kNone, kSecondReaderAt);
    std::memcpy(base + kSecondReaderAt, reader.data(), reader.size());
  }
  const std::vector<std::uint8_t> reader = FakeReader(damage, kReaderAt);
  std::memcpy(base + kReaderAt, reader.data(), reader.size());
  base[kWindowAt] = 0x48;
  base[kWindowAt + 1] = 0xB8;
  std::memcpy(base + kWindowAt + 2, &window, sizeof window);
  base[kWindowAt + 10] = 0xC3;
  base[kLockAt] = 0xC3;
  return mprotect(base, kImageSize, PROT_READ | PROT_EXEC) == 0;
}

struct FakeWindow {
  std::vector<std::uint8_t> window = std::vector<std::uint8_t>(kInput + 16, 0);
  std::vector<std::uint8_t> input = std::vector<std::uint8_t>(kState + 16, 0);
  FakeWindow() { Attach(true); }
  void Attach(bool attached) {
    std::uint8_t* pointer = attached ? input.data() : nullptr;
    std::memcpy(window.data() + kInput, &pointer, sizeof pointer);
  }
  void Set(std::int32_t state) { std::memcpy(input.data() + kState, &state, sizeof state); }
};

void Synthetic(Shape shape, const char* name) {
  FakeWindow fake;
  Region region;
  if (!MakeFake(shape, Damage::kNone, fake.window.data(), &region)) {
    Expect(false, std::string("map the fake ") + name);
    return;
  }
  const std::optional<RobloxImage> image = ReadRobloxImage(reinterpret_cast<std::uintptr_t>(region.base));
  if (!image) {
    Expect(false, std::string("read the fake ") + name);
    return;
  }
  const std::optional<MouseLockSite> site = FindMouseLockSite(*image, kExportAt);
  Expect(Describe(site) == "1800:4:1308:90",
         std::string(name) + ": the main window, its input and the lock state are found: " + Describe(site));
  if (!site) return;
  auto* exported = reinterpret_cast<std::uint8_t (*)(void*, void*)>(region.base + kExportAt);
  for (const std::int32_t state : {0, 1, 2, 0}) {
    fake.Set(state);
    Expect(ReadMouseLock(*image, *site) == state && (exported(nullptr, nullptr) != 0) == (state == 1),
           std::string(name) + ": lock state " + std::to_string(state) + " read, roblox's own answer agrees");
  }
  fake.Set(2);
  fake.Attach(false);
  Expect(ReadMouseLock(*image, *site) == 0, std::string(name) + ": no input object yet reads as free");
  Expect(!FindMouseLockSite(*image, kWindowAt) && !FindMouseLockSite(*image, kLockAt) &&
             !FindMouseLockSite(*image, kImageSize),
         std::string(name) + ": another address is refused");
}

void Damaged(Shape shape, const char* name) {
  const struct {
    Damage damage;
    const char* what;
  } cases[] = {
      {Damage::kNoWindowCall, "no main window call: refused"},
      {Damage::kComparedWithTwo, "state compared with 2: refused"},
      {Damage::kInputFromOtherRegister, "input read from another register: refused"},
      {Damage::kStateFromOtherRegister, "state read from another register: refused"},
      {Damage::kNotEqual, "setne instead of sete: refused"},
      {Damage::kOddInput, "input offset not pointer aligned: refused"},
      {Damage::kTwoExports, "a second export in reach: refused"},
  };
  FakeWindow fake;
  for (const auto& c : cases) {
    if (shape == Shape::kInline && c.damage == Damage::kTwoExports) continue;
    Region region;
    if (!MakeFake(shape, c.damage, fake.window.data(), &region)) {
      Expect(false, std::string("map ") + name + " " + c.what);
      continue;
    }
    const std::optional<RobloxImage> image = ReadRobloxImage(reinterpret_cast<std::uintptr_t>(region.base));
    Expect(image && !FindMouseLockSite(*image, kExportAt), std::string(name) + ": " + c.what);
  }
}

std::optional<std::uintptr_t> ExportOf(const std::string& file, const char* wanted) {
  Elf64_Ehdr header;
  std::memcpy(&header, file.data(), sizeof header);
  if (header.e_shoff == 0 || header.e_shoff + std::size_t{header.e_shnum} * sizeof(Elf64_Shdr) > file.size()) {
    return std::nullopt;
  }
  const auto* sections = reinterpret_cast<const Elf64_Shdr*>(file.data() + header.e_shoff);
  for (std::size_t i = 0; i < header.e_shnum; ++i) {
    if (sections[i].sh_type != SHT_DYNSYM || sections[i].sh_link >= header.e_shnum) continue;
    const Elf64_Shdr& names = sections[sections[i].sh_link];
    for (std::size_t at = 0; at + sizeof(Elf64_Sym) <= sections[i].sh_size; at += sizeof(Elf64_Sym)) {
      Elf64_Sym symbol;
      std::memcpy(&symbol, file.data() + sections[i].sh_offset + at, sizeof symbol);
      if (symbol.st_name < names.sh_size &&
          std::strcmp(file.data() + names.sh_offset + symbol.st_name, wanted) == 0) {
        return symbol.st_value;
      }
    }
  }
  return std::nullopt;
}

bool Load(const std::string& path, Region* out, std::optional<std::uintptr_t>* exported) {
  std::ifstream input(path, std::ios::binary);
  const std::string file((std::istreambuf_iterator<char>(input)), {});
  if (file.size() < sizeof(Elf64_Ehdr)) return false;
  *exported = ExportOf(file, "Java_com_roblox_engine_jni_NativeInputInterface_nativeGetMainWindowIsMouseLockedCenter");
  Elf64_Ehdr header;
  std::memcpy(&header, file.data(), sizeof header);
  std::size_t end = 0;
  for (std::size_t i = 0; i < header.e_phnum; ++i) {
    Elf64_Phdr segment;
    std::memcpy(&segment, file.data() + header.e_phoff + i * sizeof segment, sizeof segment);
    if (segment.p_type == PT_LOAD && segment.p_vaddr + segment.p_memsz > end) {
      end = segment.p_vaddr + segment.p_memsz;
    }
  }
  const std::size_t size = (end + 0xfff) & ~std::size_t{0xfff};
  void* p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED) return false;
  out->base = static_cast<std::uint8_t*>(p);
  out->size = size;
  for (std::size_t i = 0; i < header.e_phnum; ++i) {
    Elf64_Phdr segment;
    std::memcpy(&segment, file.data() + header.e_phoff + i * sizeof segment, sizeof segment);
    if (segment.p_type == PT_LOAD && segment.p_offset + segment.p_filesz <= file.size()) {
      std::memcpy(out->base + segment.p_vaddr, file.data() + segment.p_offset, segment.p_filesz);
    }
  }
  return true;
}

void RealFile(const std::string& arg) {
  const std::size_t equals = arg.find('=');
  const std::string path = arg.substr(0, equals);
  Region region;
  std::optional<std::uintptr_t> exported;
  if (!Load(path, &region, &exported) || !exported) {
    Expect(false, "load " + path + " and find the export");
    return;
  }
  const std::optional<RobloxImage> image = ReadRobloxImage(reinterpret_cast<std::uintptr_t>(region.base));
  if (!image) {
    Expect(false, "elf image " + path);
    return;
  }
  const double start = Now();
  const std::optional<MouseLockSite> site = FindMouseLockSite(*image, *exported);
  const double took = Now() - start;
  std::printf("      %s: %s, %.3f ms\n", path.c_str(), Describe(site).c_str(), took);
  if (equals != std::string::npos) {
    Expect(Describe(site) == arg.substr(equals + 1), "mouse lock of " + path + " is " + arg.substr(equals + 1));
  }
}

}  // namespace

int main(int argc, char** argv) {
  Synthetic(Shape::kReader, "reader");
  Synthetic(Shape::kInline, "inline");
  Damaged(Shape::kReader, "reader");
  Damaged(Shape::kInline, "inline");
  for (int i = 1; i < argc; ++i) RealFile(argv[i]);
  std::printf("%s\n", g_failures == 0 ? "all passed" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
