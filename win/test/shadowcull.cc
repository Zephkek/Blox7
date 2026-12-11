#include <elf.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

#include "runtime/roblox_code_site.h"
#include "runtime/roblox_shadow_cull.h"

namespace {

using blox7::runtime::FindShadowCullSite;
using blox7::runtime::KeepMovingCastersInShadowMaps;
using blox7::runtime::ReadRobloxImage;
using blox7::runtime::RobloxImage;
using blox7::runtime::ShadowCullSite;

constexpr std::size_t kImageSize = 0x10000;
constexpr std::size_t kNoteAt = 0x200;
constexpr std::size_t kCullerAt = 0x1000;
constexpr std::size_t kSecondCullerAt = 0x1400;
constexpr std::size_t kTreeAt = 0x1800;
constexpr std::size_t kOtherTreeAt = 0x1840;
constexpr std::size_t kDataAt = 0x2000;
constexpr std::uint8_t kId[20] = {0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a,
                                  0x3b, 0x3c, 0x3d, 0x3e, 0x3f, 0x40, 0x41, 0x42, 0x43, 0x44};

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

std::string Hex(std::uintptr_t value) {
  char text[32];
  std::snprintf(text, sizeof text, "%zx", static_cast<std::size_t>(value));
  return text;
}

struct Call {
  int tree;
  float node;
  float size;
};

std::uintptr_t g_data = 0;
std::size_t g_second_loads = 0;
std::vector<Call> g_calls;

extern "C" void RecordTree(std::uintptr_t tree, std::uintptr_t, std::uintptr_t, std::uintptr_t, float node,
                           float size) {
  g_calls.push_back({static_cast<int>((tree - g_data - 0x20) / 0x80), node, size});
}

struct Params {
  std::uint8_t camera = 0;
  std::uint8_t padding[7] = {};
  const void* view = nullptr;
  std::uint64_t unused[2] = {};
  float size = 0.0f;
  float node = 0.0f;
};
static_assert(offsetof(Params, size) == 0x20 && offsetof(Params, node) == 0x24, "cull parameter layout");

enum class Damage {
  kNone,
  kNoFirstCall,
  kOtherTree,
  kLastTreeElsewhere,
  kFlagOfOtherRegister,
  kSwappedLoads,
  kMoveFromRax,
  kTwice,
  kParamsInRbx,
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
  std::size_t Here() const { return origin + bytes.size(); }
};

void PutLoads(Asm* a, bool size_first, bool rbx) {
  const std::uint8_t size_load[] = {0xF3, 0x41, 0x0F, 0x10, 0x4F, 0x20};
  const std::uint8_t node_load[] = {0xF3, 0x41, 0x0F, 0x10, 0x47, 0x24};
  const std::uint8_t size_load_rbx[] = {0xF3, 0x0F, 0x10, 0x4B, 0x20};
  const std::uint8_t node_load_rbx[] = {0xF3, 0x0F, 0x10, 0x43, 0x24};
  if (rbx) {
    a->bytes.insert(a->bytes.end(), std::begin(size_first ? size_load_rbx : node_load_rbx),
                    std::end(size_first ? size_load_rbx : node_load_rbx));
    a->bytes.insert(a->bytes.end(), std::begin(size_first ? node_load_rbx : size_load_rbx),
                    std::end(size_first ? node_load_rbx : size_load_rbx));
    return;
  }
  a->bytes.insert(a->bytes.end(), std::begin(size_first ? size_load : node_load),
                  std::end(size_first ? size_load : node_load));
  a->bytes.insert(a->bytes.end(), std::begin(size_first ? node_load : size_load),
                  std::end(size_first ? node_load : size_load));
}

void PutMoves(Asm* a, bool from_rax) {
  a->Put({0x4C, 0x89, 0xF6, 0x4C, 0x89, 0xEA});
  if (from_rax) {
    a->Put({0x48, 0x89, 0xC1});
  } else {
    a->Put({0x48, 0x89, 0xD9});
  }
}

std::vector<std::uint8_t> FakeCuller(Damage damage, std::size_t origin) {
  const bool rbx = damage == Damage::kParamsInRbx;
  Asm a;
  a.origin = origin;
  a.Put({0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xEC, 0x08});
  if (rbx) {
    a.Put({0x48, 0x89, 0xFB});
  } else {
    a.Put({0x49, 0x89, 0xFF});
  }
  a.Put({0x4C, 0x8D, 0x25});
  a.Put32(static_cast<std::uint32_t>(static_cast<std::int64_t>(kDataAt) -
                                     static_cast<std::int64_t>(a.Here() + 4)));
  a.Put({0x4D, 0x31, 0xF6, 0x4D, 0x31, 0xED});
  if (!rbx) a.Put({0x31, 0xDB});
  a.Put({0x49, 0x8D, 0xBC, 0x24, 0xA0, 0x00, 0x00, 0x00});
  PutLoads(&a, false, rbx);
  PutMoves(&a, false);
  if (damage == Damage::kNoFirstCall) {
    a.Put({0x90, 0x90, 0x90, 0x90, 0x90});
  } else {
    a.Call(kTreeAt);
  }
  a.Put({0x49, 0x8D, 0xBC, 0x24, 0x20, 0x01, 0x00, 0x00});
  g_second_loads = a.Here();
  PutLoads(&a, damage != Damage::kSwappedLoads, rbx);
  if (damage == Damage::kSwappedLoads) {
    const std::size_t at = a.bytes.size() - 12;
    a.bytes[at + 4] = 0x4F;
    a.bytes[at + 10] = 0x47;
  }
  PutMoves(&a, damage == Damage::kMoveFromRax);
  a.Call(damage == Damage::kOtherTree ? kOtherTreeAt : kTreeAt);
  if (damage == Damage::kFlagOfOtherRegister) {
    a.Put({0x41, 0x80, 0x3E, 0x00});
  } else if (rbx) {
    a.Put({0x80, 0x3B, 0x00});
  } else {
    a.Put({0x41, 0x80, 0x3F, 0x00});
  }
  a.Put({0x74, 0x00});
  const std::size_t jump = a.bytes.size() - 1;
  a.Put({0x49, 0x8D, 0xBC, 0x24});
  a.Put32(damage == Damage::kLastTreeElsewhere ? 0x1A8 : 0x1A0);
  PutLoads(&a, true, rbx);
  PutMoves(&a, false);
  a.Call(kTreeAt);
  a.bytes[jump] = static_cast<std::uint8_t>(a.bytes.size() - jump - 1);
  a.Put({0x48, 0x83, 0xC4, 0x08, 0x5B, 0x41, 0x5C, 0x41, 0x5D, 0x41, 0x5E, 0x41, 0x5F, 0x5D, 0xC3});
  return a.bytes;
}

bool MakeFake(Damage damage, Region* region) {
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
  header->e_phnum = 2;
  auto* segments = reinterpret_cast<Elf64_Phdr*>(base + header->e_phoff);
  segments[0].p_type = PT_LOAD;
  segments[0].p_flags = PF_R | PF_X;
  segments[0].p_filesz = segments[0].p_memsz = kImageSize;
  segments[1].p_type = PT_NOTE;
  segments[1].p_flags = PF_R;
  segments[1].p_vaddr = kNoteAt;
  segments[1].p_filesz = sizeof(Elf64_Nhdr) + 4 + sizeof kId;
  const Elf64_Nhdr note{4, sizeof kId, NT_GNU_BUILD_ID};
  std::memcpy(base + kNoteAt, &note, sizeof note);
  std::memcpy(base + kNoteAt + sizeof note, "GNU", 4);
  std::memcpy(base + kNoteAt + sizeof note + 4, kId, sizeof kId);
  const std::vector<std::uint8_t> culler = FakeCuller(damage, kCullerAt);
  std::memcpy(base + kCullerAt, culler.data(), culler.size());
  if (damage == Damage::kTwice) {
    const std::vector<std::uint8_t> again = FakeCuller(Damage::kNone, kSecondCullerAt);
    std::memcpy(base + kSecondCullerAt, again.data(), again.size());
  }
  for (const std::size_t stub : {kTreeAt, kOtherTreeAt}) {
    void (*record)(std::uintptr_t, std::uintptr_t, std::uintptr_t, std::uintptr_t, float, float) = RecordTree;
    base[stub] = 0x48;
    base[stub + 1] = 0xB8;
    std::memcpy(base + stub + 2, &record, sizeof record);
    base[stub + 10] = 0xFF;
    base[stub + 11] = 0xE0;
  }
  return mprotect(base, kImageSize, PROT_READ | PROT_EXEC) == 0;
}

std::vector<Call> RunCuller(const Region& region, bool camera) {
  g_data = reinterpret_cast<std::uintptr_t>(region.base) + kDataAt;
  g_calls.clear();
  Params params;
  params.camera = camera ? 1 : 0;
  params.size = 5.5f;
  params.node = 0.25f;
  auto* culler = reinterpret_cast<void (*)(const Params*)>(region.base + kCullerAt);
  culler(&params);
  return g_calls;
}

bool Is(const std::vector<Call>& calls, std::initializer_list<Call> want) {
  if (calls.size() != want.size()) return false;
  std::size_t i = 0;
  for (const Call& w : want) {
    if (calls[i].tree != w.tree || calls[i].node != w.node || calls[i].size != w.size) return false;
    ++i;
  }
  return true;
}

void Synthetic() {
  Region region;
  if (!MakeFake(Damage::kNone, &region)) {
    Expect(false, "map the fake culler");
    return;
  }
  const std::optional<RobloxImage> image = ReadRobloxImage(reinterpret_cast<std::uintptr_t>(region.base));
  if (!image) {
    Expect(false, "read the fake image");
    return;
  }
  Expect(Is(RunCuller(region, true), {{1, 0.25f, 5.5f}, {2, 0.25f, 5.5f}, {3, 0.25f, 5.5f}}),
         "before: a camera view culls all three trees by size");
  Expect(Is(RunCuller(region, false), {{1, 0.25f, 5.5f}, {2, 0.25f, 5.5f}}),
         "before: a shadow view culls the first two trees by size");
  const std::optional<ShadowCullSite> site = FindShadowCullSite(*image, std::nullopt);
  const std::uintptr_t loads = g_second_loads;
  Expect(site && site->loads == loads && site->size == 12 && site->params == 15,
         "the second tree's two loads are found: +0x" + (site ? Hex(site->loads) : std::string("none")));
  if (!site) return;
  Expect(FindShadowCullSite(*image, site->loads).has_value(), "the remembered site is checked again and kept");
  Expect(!FindShadowCullSite(*image, site->loads + 1) && !FindShadowCullSite(*image, site->loads - 6),
         "a remembered site one instruction off is refused");
  Expect(KeepMovingCastersInShadowMaps(*image, *site), "the hook goes in");
  const std::uint8_t* patched = region.base + site->loads;
  Expect(patched[0] == 0x48 && patched[1] == 0xB8 && patched[10] == 0xFF && patched[11] == 0xE0,
         "the two loads became a jump");
  Expect(Is(RunCuller(region, true), {{1, 0.25f, 5.5f}, {2, 0.25f, 5.5f}, {3, 0.25f, 5.5f}}),
         "after: a camera view still culls all three trees by size");
  Expect(Is(RunCuller(region, false), {{1, 0.25f, 5.5f}, {2, 0.25f, 5.5f * 2.0f / 8.0f}}),
         "after: a shadow view culls the first tree by size and the second at a quarter of it");
  Expect(!FindShadowCullSite(*image, std::nullopt), "a hooked culler is not found again");
}

void Damaged() {
  const struct {
    Damage damage;
    const char* what;
  } cases[] = {
      {Damage::kNoFirstCall, "no tree call before the second tree: refused"},
      {Damage::kOtherTree, "second tree culled by another function: refused"},
      {Damage::kLastTreeElsewhere, "third tree not the next one: refused"},
      {Damage::kFlagOfOtherRegister, "view flag read from another register: refused"},
      {Damage::kSwappedLoads, "size and node cull loaded into the other registers: refused"},
      {Damage::kMoveFromRax, "an argument taken from rax after the loads: refused"},
      {Damage::kTwice, "the culler twice: refused"},
      {Damage::kParamsInRbx, "loads too short for the jump: refused"},
  };
  for (const auto& c : cases) {
    Region region;
    if (!MakeFake(c.damage, &region)) {
      Expect(false, std::string("map ") + c.what);
      continue;
    }
    const std::optional<RobloxImage> image = ReadRobloxImage(reinterpret_cast<std::uintptr_t>(region.base));
    Expect(image && !FindShadowCullSite(*image, std::nullopt), c.what);
  }
}

bool Load(const std::string& path, Region* out) {
  std::ifstream input(path, std::ios::binary);
  const std::string file((std::istreambuf_iterator<char>(input)), {});
  if (file.size() < sizeof(Elf64_Ehdr)) return false;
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
  if (!Load(path, &region)) {
    Expect(false, "load " + path);
    return;
  }
  const std::optional<RobloxImage> image = ReadRobloxImage(reinterpret_cast<std::uintptr_t>(region.base));
  if (!image) {
    Expect(false, "elf image " + path);
    return;
  }
  const double start = Now();
  const std::optional<ShadowCullSite> site = FindShadowCullSite(*image, std::nullopt);
  const double took = Now() - start;
  const std::string found = site ? Hex(site->loads) : "none";
  std::printf("      %s: %s, %.1f ms\n", path.c_str(), found.c_str(), took);
  if (equals != std::string::npos) {
    Expect(found == arg.substr(equals + 1), "shadow cull site of " + path + " is " + arg.substr(equals + 1));
  }
  if (site) {
    Expect(FindShadowCullSite(*image, site->loads).has_value() && site->size == 12 && site->params == 15,
           "remembered site of " + path + " checks out");
  }
}

}  // namespace

int main(int argc, char** argv) {
  Synthetic();
  Damaged();
  for (int i = 1; i < argc; ++i) RealFile(argv[i]);
  std::printf("%s\n", g_failures == 0 ? "all passed" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
