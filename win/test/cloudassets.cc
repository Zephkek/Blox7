#include <elf.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "runtime/roblox_cloud_assets.h"
#include "runtime/roblox_code_site.h"

namespace {

using blox7::runtime::CloudAssetTable;
using blox7::runtime::FindCloudAssetTable;
using blox7::runtime::KeepAssetsLocal;
using blox7::runtime::KeepModAssetsLocal;
using blox7::runtime::ReadRobloxImage;
using blox7::runtime::RobloxImage;

constexpr std::size_t kFramesAt = 0x200;
constexpr std::size_t kNoteAt = 0x300;
constexpr std::size_t kStringsAt = 0x1000;
constexpr std::size_t kLookupAt = 0x4000;
constexpr std::size_t kFindAt = 0x5000;
constexpr std::size_t kSecondUseAt = 0x6000;
constexpr std::size_t kTextSize = 0x8000;
constexpr std::size_t kMapAt = 0x8800;
constexpr std::size_t kDataFile = 0x100;
constexpr std::size_t kImageSize = 0xA000;
constexpr char kFootsteps[] = "rbxasset://sounds/action_footsteps_plastic.mp3";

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

std::string Describe(const std::optional<CloudAssetTable>& table) {
  if (!table) return "none";
  char text[64];
  std::snprintf(text, sizeof text, "%zx:%zx:%x", static_cast<std::size_t>(table->lookup),
                static_cast<std::size_t>(table->map), table->rows);
  return text;
}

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
  explicit Asm(std::size_t at) : origin(at) {}
  void Put(std::initializer_list<int> more) {
    for (int byte : more) bytes.push_back(static_cast<std::uint8_t>(byte));
  }
  void Relative(std::size_t target) {
    const auto value = static_cast<std::uint32_t>(static_cast<std::int64_t>(target) -
                                                  static_cast<std::int64_t>(origin + bytes.size() + 4));
    for (int i = 0; i < 4; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
  }
};

struct Row {
  std::string_view name;
  std::string_view address;
};

struct Found {
  void* map = nullptr;
  std::uint64_t row = 0;
};

int g_rows_at = 0;

Found FindRow(void* map, const std::string_view* wanted) {
  std::uint32_t count = 0;
  const Row* rows = nullptr;
  std::memcpy(&count, map, sizeof count);
  std::memcpy(&rows, static_cast<std::uint8_t*>(map) + g_rows_at, sizeof rows);
  for (std::uint32_t i = 0; i < count; ++i) {
    if (rows[i].name == *wanted) return {map, i};
  }
  return {};
}

enum class Damage {
  kNone,
  kOtherRowSize,
  kNoFind,
  kMapInCode,
  kTwoUses,
  kNoUse,
  kNoFrameTable,
};

const std::vector<std::pair<std::string, std::string>> kAssets = {
    {"textures/loading/robloxTilt.png", "https://assetdelivery.roblox.com/v1/asset/?id=1"},
    {"sounds/action_footsteps_plastic.mp3", "https://assetdelivery.roblox.com/v1/asset/?id=2"},
    {"sounds/action_jump.mp3", "https://assetdelivery.roblox.com/v1/asset/?id=3"},
    {"sounds/oof.ogg", "https://assetdelivery.roblox.com/v1/asset/?id=4"},
    {"textures/ui/Backpack@2x.png", "https://assetdelivery.roblox.com/v1/asset/?id=5"},
};

struct Fake {
  Region region;
  std::vector<Row> rows;
  std::optional<RobloxImage> image;
  std::string_view Lookup(const std::string& name) const {
    const std::string wanted = "rbxasset://" + name;
    return reinterpret_cast<std::string_view (*)(std::string_view)>(region.base + kLookupAt)(wanted);
  }
};

std::vector<std::uint8_t> LookupCode(Damage damage, int rows_at, std::size_t footsteps_at) {
  Asm a(kLookupAt);
  a.Put({0x55, 0x48, 0x89, 0xE5, 0x48, 0x81, 0xEC, 0x40, 0, 0, 0});
  a.Put({0x48, 0x89, 0xBD, 0xC0, 0xFF, 0xFF, 0xFF, 0x48, 0x89, 0xB5, 0xC8, 0xFF, 0xFF, 0xFF});
  a.Put({0x48, 0x8D, 0x3D});
  a.Relative(damage == Damage::kMapInCode ? kSecondUseAt : kMapAt);
  a.Put({0x48, 0x8D, 0xB5, 0xC0, 0xFF, 0xFF, 0xFF});
  if (damage == Damage::kNoFind) {
    a.Put({0x90, 0x90, 0x90, 0x90, 0x90});
  } else {
    a.Put({0xE8});
    a.Relative(kFindAt);
  }
  a.Put({0x48, 0x85, 0xC0, 0x0F, 0x95, 0xC1, 0x85, 0xD2, 0x40, 0x0F, 0x95, 0xC6, 0x40, 0x08, 0xCE, 0x40, 0x80, 0xFE,
         0x01, 0x75, 0x16});
  a.Put({0x48, 0x8B, 0x48, rows_at, 0x89, 0xD2, 0x48, 0xC1, 0xE2, damage == Damage::kOtherRowSize ? 0x06 : 0x05});
  a.Put({0x48, 0x8B, 0x44, 0x11, 0x10, 0x48, 0x8B, 0x54, 0x11, 0x18, 0xEB, 0x09, 0x48, 0x8D, 0x05});
  a.Relative(kStringsAt);
  a.Put({0x31, 0xD2, 0x48, 0x89, 0xEC, 0x5D, 0xC3});
  if (damage != Damage::kNoUse) {
    a.Put({0x4C, 0x8D, 0x35});
    a.Relative(footsteps_at);
  }
  return a.bytes;
}

void PutFrames(std::uint8_t* base, const std::vector<std::size_t>& starts) {
  std::uint8_t* at = base + kFramesAt;
  const std::uint8_t encodings[4] = {1, 0x1B, 0x03, 0x3B};
  std::memcpy(at, encodings, sizeof encodings);
  const auto count = static_cast<std::uint32_t>(starts.size());
  std::memcpy(at + 8, &count, sizeof count);
  for (std::size_t i = 0; i < starts.size(); ++i) {
    const auto start = static_cast<std::int32_t>(starts[i] - kFramesAt);
    std::memcpy(at + 12 + i * 8, &start, sizeof start);
  }
}

bool Make(Damage damage, int rows_at, std::uint8_t build, Fake* fake) {
  void* p = mmap(nullptr, kImageSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED) return false;
  fake->region.base = static_cast<std::uint8_t*>(p);
  fake->region.size = kImageSize;
  g_rows_at = rows_at;
  std::uint8_t* base = fake->region.base;
  std::memset(base + kLookupAt, 0xCC, kTextSize - kLookupAt);
  auto* header = reinterpret_cast<Elf64_Ehdr*>(base);
  std::memcpy(header->e_ident, ELFMAG, SELFMAG);
  header->e_ident[EI_CLASS] = ELFCLASS64;
  header->e_ident[EI_DATA] = ELFDATA2LSB;
  header->e_machine = EM_X86_64;
  header->e_phoff = sizeof(Elf64_Ehdr);
  header->e_phentsize = sizeof(Elf64_Phdr);
  header->e_phnum = 4;
  auto* segments = reinterpret_cast<Elf64_Phdr*>(base + header->e_phoff);
  segments[0].p_type = PT_LOAD;
  segments[0].p_flags = PF_R | PF_X;
  segments[0].p_filesz = segments[0].p_memsz = kTextSize;
  segments[1].p_type = PT_LOAD;
  segments[1].p_flags = PF_R | PF_W;
  segments[1].p_vaddr = kTextSize;
  segments[1].p_filesz = kDataFile;
  segments[1].p_memsz = kImageSize - kTextSize;
  segments[2].p_type = PT_GNU_EH_FRAME;
  segments[2].p_vaddr = kFramesAt;
  segments[2].p_filesz = segments[2].p_memsz = 0x80;
  segments[3].p_type = PT_NOTE;
  segments[3].p_vaddr = kNoteAt;
  segments[3].p_filesz = segments[3].p_memsz = sizeof(Elf64_Nhdr) + 4 + 20;
  const Elf64_Nhdr note = {4, 20, NT_GNU_BUILD_ID};
  std::memcpy(base + kNoteAt, &note, sizeof note);
  std::memcpy(base + kNoteAt + sizeof note, "GNU", 4);
  std::memset(base + kNoteAt + sizeof note + 4, build, 20);

  std::size_t at = kStringsAt + 1;
  std::size_t footsteps_at = 0;
  const auto text = [&](const std::string& value) {
    const std::size_t start = at;
    std::memcpy(base + at, value.c_str(), value.size() + 1);
    at += value.size() + 1;
    return std::string_view(reinterpret_cast<const char*>(base + start), value.size());
  };
  for (const auto& [name, address] : kAssets) {
    Row row;
    row.name = text("rbxasset://" + name);
    if (row.name == kFootsteps) footsteps_at = reinterpret_cast<const std::uint8_t*>(row.name.data()) - base;
    row.address = text(address);
    fake->rows.push_back(row);
  }
  const auto place = [base](std::size_t where, const std::vector<std::uint8_t>& code) {
    std::memcpy(base + where, code.data(), code.size());
  };
  place(kLookupAt, LookupCode(damage, rows_at, footsteps_at));
  std::vector<std::uint8_t> find = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0};
  Found (*const find_row)(void*, const std::string_view*) = &FindRow;
  std::memcpy(find.data() + 2, &find_row, sizeof find_row);
  place(kFindAt, find);
  if (damage == Damage::kTwoUses) {
    Asm again(kSecondUseAt);
    again.Put({0x48, 0x8D, 0x05});
    again.Relative(footsteps_at);
    place(kSecondUseAt, again.bytes);
  }
  if (damage != Damage::kNoFrameTable) {
    PutFrames(base, {kLookupAt, kFindAt, kSecondUseAt, kSecondUseAt + 0x100, kTextSize - 0x100});
  }
  const auto count = static_cast<std::uint32_t>(fake->rows.size());
  const Row* rows = fake->rows.data();
  std::memcpy(base + kMapAt, &count, sizeof count);
  std::memcpy(base + kMapAt + rows_at, &rows, sizeof rows);
  if (mprotect(base, kTextSize, PROT_READ | PROT_EXEC) != 0) return false;
  fake->image = ReadRobloxImage(reinterpret_cast<std::uintptr_t>(base));
  return fake->image.has_value();
}

std::set<std::string> g_mods;
bool HasMod(std::string_view name) { return g_mods.count(std::string(name)) != 0; }

std::string Changed(const std::vector<Row>& before, const std::vector<Row>& after) {
  std::string names;
  for (std::size_t i = 0; i < before.size(); ++i) {
    if (before[i].name.data() != after[i].name.data() || before[i].name.size() != after[i].name.size() ||
        before[i].address.data() != after[i].address.data()) {
      return "damaged";
    }
    if (before[i].address.size() == after[i].address.size()) continue;
    if (!after[i].address.empty()) return "damaged";
    names += (names.empty() ? "" : ", ") + std::string(before[i].name.substr(11));
  }
  return names.empty() ? "nothing" : names;
}

void Kept() {
  for (const int rows_at : {0x10, 0x20}) {
    const std::string at = "rows at " + std::to_string(rows_at) + ": ";
    Fake fake;
    if (!Make(Damage::kNone, rows_at, 0x11, &fake)) {
      Expect(false, at + "map the fake");
      continue;
    }
    const std::optional<CloudAssetTable> table = FindCloudAssetTable(*fake.image, std::nullopt);
    char wanted[64];
    std::snprintf(wanted, sizeof wanted, "%zx:%zx:%x", kLookupAt, kMapAt, rows_at);
    Expect(Describe(table) == wanted, at + "the table is found: " + Describe(table));
    if (!table) continue;
    Expect(Describe(FindCloudAssetTable(*fake.image, table->lookup)) == wanted, at + "a known lookup reads the same");
    Expect(!FindCloudAssetTable(*fake.image, table->lookup + 1) && !FindCloudAssetTable(*fake.image, kFindAt) &&
               !FindCloudAssetTable(*fake.image, kImageSize) &&
               !FindCloudAssetTable(*fake.image, ~std::uintptr_t{0}),
           at + "another address is refused");
    const std::vector<Row> before = fake.rows;
    g_mods = {"sounds/not_roblox.mp3"};
    std::optional<std::size_t> kept = KeepAssetsLocal(*fake.image, *table, &HasMod);
    Expect(kept && *kept == 0 && Changed(before, fake.rows) == "nothing", at + "a mod Roblox has no entry for");
    g_mods = {"sounds/action_footsteps_plastic.mp3", "textures/ui/Backpack@2x.png"};
    kept = KeepAssetsLocal(*fake.image, *table, &HasMod);
    Expect(kept && *kept == 2 &&
               Changed(before, fake.rows) == "sounds/action_footsteps_plastic.mp3, textures/ui/Backpack@2x.png",
           at + "only the modded files change: " + Changed(before, fake.rows));
    Expect(fake.Lookup("sounds/action_footsteps_plastic.mp3").empty() &&
               fake.Lookup("textures/ui/Backpack@2x.png").empty(),
           at + "the lookup answers like for a file Roblox keeps itself");
    Expect(fake.Lookup("sounds/action_jump.mp3") == kAssets[2].second &&
               fake.Lookup("textures/loading/robloxTilt.png") == kAssets[0].second &&
               fake.Lookup("sounds/missing.mp3").empty(),
           at + "every other file still comes from Roblox");
  }
}

void Refused() {
  const struct {
    Damage damage;
    const char* what;
  } cases[] = {
      {Damage::kOtherRowSize, "rows of another size"}, {Damage::kNoFind, "no search in the lookup"},
      {Damage::kMapInCode, "table outside the data"},  {Damage::kTwoUses, "the file name used twice"},
      {Damage::kNoUse, "the file name never used"},    {Damage::kNoFrameTable, "no function table"},
  };
  for (const auto& c : cases) {
    Fake fake;
    Expect(Make(c.damage, 0x10, 0x11, &fake) && !FindCloudAssetTable(*fake.image, std::nullopt),
           std::string(c.what) + ": refused");
  }
  static const char kOutside[] = "rbxasset://sounds/outside.mp3";
  static const char kElsewhere[] = "https://elsewhere";
  const auto spoil = [](const char* what, void (*change)(Fake*)) {
    Fake fake;
    if (!Make(Damage::kNone, 0x20, 0x11, &fake)) {
      Expect(false, std::string("map: ") + what);
      return;
    }
    const std::optional<CloudAssetTable> table = FindCloudAssetTable(*fake.image, std::nullopt);
    change(&fake);
    const std::vector<Row> before = fake.rows;
    g_mods = {"sounds/action_jump.mp3", "sounds/oof.ogg"};
    const bool refused = table && !KeepAssetsLocal(*fake.image, *table, &HasMod);
    Expect(refused && Changed(before, fake.rows) == "nothing", std::string(what) + ": nothing is changed");
  };
  spoil("a name outside Roblox's code", [](Fake* fake) { fake->rows[4].name = kOutside; });
  spoil("an address outside Roblox's code", [](Fake* fake) { fake->rows[4].address = kElsewhere; });
  spoil("a name without the scheme", [](Fake* fake) { fake->rows[3].name = fake->rows[3].name.substr(3); });
  spoil("an address that is no link", [](Fake* fake) { fake->rows[3].address = fake->rows[3].name; });
  spoil("an empty address", [](Fake* fake) { fake->rows[0].address = fake->rows[0].address.substr(0, 0); });
  spoil("no footsteps in the table", [](Fake* fake) { fake->rows[1].name = fake->rows[2].name; });
  spoil("a table of a million rows", [](Fake* fake) {
    const std::uint32_t count = 5'000'000;
    std::memcpy(fake->region.base + kMapAt, &count, sizeof count);
  });
}

std::string ReadText(const std::filesystem::path& file) {
  std::ifstream input(file);
  return std::string((std::istreambuf_iterator<char>(input)), {});
}

void Cached() {
  const std::filesystem::path root = "/tmp/cloudassets-" + std::to_string(getpid());
  const std::filesystem::path cache = root / "mods/cloud-assets";
  const std::string id(40, '1');
  g_mods = {"sounds/action_jump.mp3"};
  const auto run = [&cache](Damage damage, std::uint8_t build) {
    Fake fake;
    if (!Make(damage, 0x20, build, &fake)) return std::string("no image");
    const std::vector<Row> before = fake.rows;
    KeepModAssetsLocal(reinterpret_cast<std::uintptr_t>(fake.region.base), cache, &HasMod);
    return Changed(before, fake.rows);
  };
  Expect(run(Damage::kNone, 0x11) == "sounds/action_jump.mp3" && ReadText(cache) == "1 " + id + " 4000\n",
         "the first start finds the table and remembers it");
  Expect(run(Damage::kTwoUses, 0x11) == "sounds/action_jump.mp3", "the next start takes the remembered place");
  Expect(run(Damage::kTwoUses, 0x22) == "nothing" && ReadText(cache) == "1 " + std::string(40, '2') + " none-unknown\n",
         "another build is searched again, and a miss is remembered");
  std::ofstream(cache) << "1 " + id + " 4001\n";
  Expect(run(Damage::kNone, 0x11) == "sounds/action_jump.mp3" && ReadText(cache) == "1 " + id + " 4000\n",
         "a wrong remembered place is searched again");
  std::ofstream(cache) << "1 " + id + " none-unknown\n";
  Expect(run(Damage::kNone, 0x11) == "nothing", "a remembered miss is not searched again");
  std::filesystem::remove_all(root);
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
    if (segment.p_type == PT_LOAD) end = std::max<std::size_t>(end, segment.p_vaddr + segment.p_memsz);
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
  const std::optional<CloudAssetTable> table = FindCloudAssetTable(*image, std::nullopt);
  const double searched = Now();
  const std::optional<CloudAssetTable> again =
      table ? FindCloudAssetTable(*image, table->lookup) : std::nullopt;
  const double read = Now();
  std::printf("      %s: %s, %.1f ms, remembered %.3f ms\n", path.c_str(), Describe(table).c_str(), searched - start,
              read - searched);
  Expect(Describe(again) == Describe(table), "the remembered place reads the same");
  if (equals != std::string::npos) {
    Expect(Describe(table) == arg.substr(equals + 1), "table of " + path + " is " + arg.substr(equals + 1));
  }
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    Kept();
    Refused();
    Cached();
  }
  for (int i = 1; i < argc; ++i) RealFile(argv[i]);
  std::printf("%s\n", g_failures == 0 ? "all ok" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
