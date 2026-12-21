#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_scancode.h>
#include <elf.h>
#include <sys/mman.h>
#include <time.h>

#include <algorithm>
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
#include "runtime/roblox_input_router.h"
#include "runtime/roblox_window_focus.h"

extern "C" SDL_Keymod SDL_GetModState(void) { return SDL_KMOD_NONE; }

namespace {

using blox7::Status;
using blox7::StatusCode;
using blox7::runtime::ChangeWindowFocus;
using blox7::runtime::FindWindowFocusSite;
using blox7::runtime::ReadRobloxImage;
using blox7::runtime::RobloxImage;
using blox7::runtime::RobloxInputDispatchState;
using blox7::runtime::RobloxInputRouter;
using blox7::runtime::RobloxInputSink;
using blox7::runtime::WindowFocusSite;

constexpr std::size_t kFramesAt = 0x400;
constexpr std::size_t kExportAt = 0x1000;
constexpr std::size_t kWindowAt = 0x1100;
constexpr std::size_t kLookupAt = 0x1200;
constexpr std::size_t kOtherAt = 0x1300;
constexpr std::size_t kMouseAt = 0x140000;
constexpr std::size_t kMouseEnd = 0x140100;
constexpr std::size_t kTextSize = 0x280000;
constexpr std::size_t kIdAt = 0x280800;
constexpr std::size_t kDataFile = 0x100;
constexpr std::size_t kImageSize = 0x282000;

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

std::string Describe(const std::optional<WindowFocusSite>& site) {
  if (!site) return "none";
  char text[96];
  std::snprintf(text, sizeof text, "%zx:%d:%zx:%zx", static_cast<std::size_t>(site->main_window), site->window,
                static_cast<std::size_t>(site->window_id), static_cast<std::size_t>(site->change));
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
  void Put32(std::uint32_t value) {
    for (int i = 0; i < 4; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
  }
  void Relative(std::size_t target) {
    Put32(static_cast<std::uint32_t>(static_cast<std::int64_t>(target) -
                                     static_cast<std::int64_t>(origin + bytes.size() + 4)));
  }
  void Call(std::size_t target) {
    Put({0xE8});
    Relative(target);
  }
};

enum class Damage {
  kNone,
  kNoWindowCall,
  kIdInCode,
  kNoMouseCall,
  kThree,
  kFromOtherArgument,
  kSubtractsOtherRegister,
  kNoStateStore,
  kNoFocusStore,
  kStoresOtherRegister,
  kOwnLookup,
  kTwice,
  kNoFrameTable,
};

struct Node {
  std::int32_t state = 0;
  std::uint8_t rest[20] = {};
  std::uint8_t focused = 0;
};

Node g_node;
void* g_seen_window = nullptr;
const void* g_seen_id = nullptr;
int g_lookups = 0;

void* Lookup(void* window, const void* id) {
  g_seen_window = window;
  g_seen_id = id;
  ++g_lookups;
  return &g_node;
}

struct Fake {
  int state = 12;
  Damage damage = Damage::kNone;
  std::size_t change = kMouseAt - 0x1a00;
  bool loads_between = false;
  void* window = nullptr;
};

std::vector<std::uint8_t> ExportCode(const Fake& fake) {
  Asm a(kExportAt);
  a.Put({0x55, 0x48, 0x89, 0xE5, 0xF3, 0x0F, 0x11, 0x45, 0xE8, 0xBF, 4, 0, 0, 0});
  if (fake.damage == Damage::kNoWindowCall) {
    a.Put({0x90, 0x90, 0x90, 0x90, 0x90});
  } else {
    a.Call(kWindowAt);
  }
  a.Put({0x48, 0x8D, 0x35});
  a.Relative(fake.damage == Damage::kIdInCode ? kOtherAt : kIdAt);
  a.Put({0x48, 0x89, 0xC7, 0xF3, 0x0F, 0x10, 0x45, 0xE8, 0xF3, 0x0F, 0x10, 0x4D, 0xE4, 0xBA, 1, 0, 0, 0});
  if (fake.damage != Damage::kNoMouseCall) a.Call(kMouseAt);
  a.Put({0x5D, 0xC3});
  return a.bytes;
}

std::vector<std::uint8_t> MouseCode() {
  Asm a(kMouseAt);
  a.Put({0x55, 0x48, 0x89, 0xE5});
  a.Call(kLookupAt);
  a.Put({0x5D, 0xC3});
  return a.bytes;
}

std::vector<std::uint8_t> ChangeCode(const Fake& fake) {
  const bool high = fake.state >= 8;
  const int low = fake.state & 7;
  Asm a(fake.change);
  a.Put({0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x50});
  const bool focused_in_r15 = fake.state == 3;
  if (focused_in_r15) {
    a.Put({0x41, 0x89, 0xCF});
  } else {
    a.Put({0x89, 0xCB});
  }
  if (high) a.Put({0x41});
  a.Put({0xB8 | low, fake.damage == Damage::kThree ? 3 : 2, 0, 0, 0});
  if (high) a.Put({0x41});
  a.Put({0x29, (fake.damage == Damage::kFromOtherArgument ? 0xD0 : 0xC8) |
                   (fake.damage == Damage::kSubtractsOtherRegister ? low ^ 1 : low)});
  a.Call(fake.damage == Damage::kOwnLookup ? kOtherAt : kLookupAt);
  if (fake.loads_between) {
    a.Put({0x44, 0x8A, 0x68, 0x18});
    a.Call(kLookupAt);
  }
  if (fake.damage == Damage::kNoStateStore) {
    a.Put({0x90, 0x90, 0x90});
  } else {
    if (high) a.Put({0x44});
    a.Put({0x89, (fake.damage == Damage::kStoresOtherRegister ? low ^ 1 : low) << 3});
  }
  if (fake.damage == Damage::kNoFocusStore) {
    a.Put({0x90, 0x90, 0x90, 0x90});
  } else if (focused_in_r15) {
    a.Put({0x44, 0x88, 0x78, 0x18});
  } else {
    a.Put({0x88, 0x58, 0x18});
  }
  a.Put({0x58, 0x5B, 0x41, 0x5C, 0x41, 0x5D, 0x41, 0x5E, 0x41, 0x5F, 0x5D, 0xC3});
  return a.bytes;
}

std::vector<std::uint8_t> ReturnCode(const void* value) {
  std::vector<std::uint8_t> code = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xC3};
  std::memcpy(code.data() + 2, &value, sizeof value);
  return code;
}

std::vector<std::uint8_t> JumpCode(void* (*target)(void*, const void*)) {
  std::vector<std::uint8_t> code = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0};
  std::memcpy(code.data() + 2, &target, sizeof target);
  return code;
}

void PutFrames(std::uint8_t* base, std::vector<std::size_t> starts) {
  std::sort(starts.begin(), starts.end());
  std::uint8_t* at = base + kFramesAt;
  const std::uint8_t encodings[4] = {1, 0x1B, 0x03, 0x3B};
  std::memcpy(at, encodings, sizeof encodings);
  const auto count = static_cast<std::uint32_t>(starts.size());
  std::memcpy(at + 8, &count, sizeof count);
  for (std::size_t i = 0; i < starts.size(); ++i) {
    const auto start = static_cast<std::int32_t>(static_cast<std::int64_t>(starts[i]) -
                                                 static_cast<std::int64_t>(kFramesAt));
    std::memcpy(at + 12 + i * 8, &start, sizeof start);
  }
}

bool Make(const Fake& fake, Region* region) {
  void* p = mmap(nullptr, kImageSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED) return false;
  region->base = static_cast<std::uint8_t*>(p);
  region->size = kImageSize;
  std::uint8_t* base = region->base;
  std::memset(base + kExportAt, 0xCC, kTextSize - kExportAt);
  auto* header = reinterpret_cast<Elf64_Ehdr*>(base);
  std::memcpy(header->e_ident, ELFMAG, SELFMAG);
  header->e_ident[EI_CLASS] = ELFCLASS64;
  header->e_ident[EI_DATA] = ELFDATA2LSB;
  header->e_ident[EI_VERSION] = EV_CURRENT;
  header->e_type = ET_DYN;
  header->e_machine = EM_X86_64;
  header->e_phoff = sizeof(Elf64_Ehdr);
  header->e_phentsize = sizeof(Elf64_Phdr);
  header->e_phnum = 3;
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
  segments[2].p_flags = PF_R;
  segments[2].p_vaddr = kFramesAt;
  segments[2].p_filesz = segments[2].p_memsz = 0x200;

  const auto place = [base](std::size_t at, const std::vector<std::uint8_t>& code) {
    std::memcpy(base + at, code.data(), code.size());
  };
  place(kExportAt, ExportCode(fake));
  place(kWindowAt, ReturnCode(fake.window));
  place(kLookupAt, JumpCode(&Lookup));
  place(kOtherAt, JumpCode(&Lookup));
  place(kMouseAt, MouseCode());
  place(fake.change, ChangeCode(fake));
  std::vector<std::size_t> starts = {kExportAt,  kExportAt + 0x80, kWindowAt,   kLookupAt,
                                     kOtherAt,   0x1400,           kMouseAt,    kMouseEnd,
                                     fake.change, fake.change + 0x80, kTextSize - 0x100};
  if (fake.damage == Damage::kTwice) {
    Fake again = fake;
    again.damage = Damage::kNone;
    again.change = fake.change + 0x200;
    place(again.change, ChangeCode(again));
    starts.push_back(again.change);
    starts.push_back(again.change + 0x80);
  }
  if (fake.damage != Damage::kNoFrameTable) PutFrames(base, starts);
  return mprotect(base, kTextSize, PROT_READ | PROT_EXEC) == 0;
}

void Found() {
  const struct {
    int state;
    std::size_t change;
    bool loads_between;
    const char* what;
  } cases[] = {
      {12, kMouseAt - 0x1a00, false, "r12, before the mouse function"},
      {12, kMouseAt - 0x1a00, true, "r12, a load after the first lookup"},
      {3, kMouseAt - 0x1500, false, "ebx"},
      {13, kMouseAt - 0x1500, false, "r13"},
      {14, kMouseAt + 0x1500, false, "r14, behind the mouse function"},
      {12, kMouseAt - 0x90000, false, "576 KB before the mouse function"},
      {12, kMouseAt + 0x90000, false, "576 KB behind the mouse function"},
  };
  for (const auto& c : cases) {
    int window = 0;
    Fake fake;
    fake.state = c.state;
    fake.change = c.change;
    fake.loads_between = c.loads_between;
    fake.window = &window;
    Region region;
    const std::optional<RobloxImage> image =
        Make(fake, &region) ? ReadRobloxImage(reinterpret_cast<std::uintptr_t>(region.base)) : std::nullopt;
    const std::optional<WindowFocusSite> site = image ? FindWindowFocusSite(*image, kExportAt) : std::nullopt;
    char wanted[96];
    std::snprintf(wanted, sizeof wanted, "%zx:4:%zx:%zx", kWindowAt, kIdAt, c.change);
    Expect(Describe(site) == wanted, std::string(c.what) + ": " + Describe(site));
    if (!site) continue;
    for (const bool focused : {true, false, true}) {
      g_node = {};
      g_seen_window = nullptr;
      g_seen_id = nullptr;
      ChangeWindowFocus(*image, *site, focused);
      Expect(g_node.state == (focused ? 1 : 2) && g_node.focused == (focused ? 1 : 0) && g_seen_window == &window &&
                 g_seen_id == region.base + kIdAt,
             std::string(c.what) + (focused ? ": gained arrives" : ": lost arrives"));
    }
    Expect(!FindWindowFocusSite(*image, kExportAt + 1) && !FindWindowFocusSite(*image, kMouseAt) &&
               !FindWindowFocusSite(*image, kImageSize) && !FindWindowFocusSite(*image, ~std::uintptr_t{0}),
           std::string(c.what) + ": another address is refused");
  }
  Fake fake;
  Region region;
  if (!Make(fake, &region)) {
    Expect(false, "map the fake without a window");
    return;
  }
  const std::optional<RobloxImage> image = ReadRobloxImage(reinterpret_cast<std::uintptr_t>(region.base));
  const std::optional<WindowFocusSite> site = FindWindowFocusSite(*image, kExportAt);
  g_lookups = 0;
  if (site) ChangeWindowFocus(*image, *site, false);
  Expect(site && g_lookups == 0, "no main window yet: nothing is called");
}

void Refused() {
  const struct {
    Damage damage;
    const char* what;
  } cases[] = {
      {Damage::kNoWindowCall, "no main window call"},
      {Damage::kIdInCode, "window id outside the data"},
      {Damage::kNoMouseCall, "no mouse function"},
      {Damage::kThree, "state starts from 3"},
      {Damage::kFromOtherArgument, "state from another argument"},
      {Damage::kSubtractsOtherRegister, "subtract from another register"},
      {Damage::kNoStateStore, "state not stored"},
      {Damage::kNoFocusStore, "focus not stored"},
      {Damage::kStoresOtherRegister, "another register stored"},
      {Damage::kOwnLookup, "a lookup the mouse function never calls"},
      {Damage::kTwice, "two functions that fit"},
      {Damage::kNoFrameTable, "no function table"},
  };
  for (const auto& c : cases) {
    Fake fake;
    fake.damage = c.damage;
    Region region;
    const std::optional<RobloxImage> image =
        Make(fake, &region) ? ReadRobloxImage(reinterpret_cast<std::uintptr_t>(region.base)) : std::nullopt;
    Expect(image && !FindWindowFocusSite(*image, kExportAt), std::string(c.what) + ": refused");
  }
  Fake fake;
  fake.change = kMouseAt - 0x110000;
  Region region;
  const std::optional<RobloxImage> image =
      Make(fake, &region) ? ReadRobloxImage(reinterpret_cast<std::uintptr_t>(region.base)) : std::nullopt;
  Expect(image && !FindWindowFocusSite(*image, kExportAt), "more than 1 MB away: refused");
}

std::vector<std::string> g_calls;
bool g_key_fails = false;
bool g_focus_fails = false;

Status SendKey(void*, bool pressed, std::int32_t, std::int32_t key, bool) {
  g_calls.push_back((pressed ? "press " : "release ") + std::to_string(key));
  return g_key_fails ? Status::Error(StatusCode::kPlatformError, "key") : Status::Ok();
}

Status SendMouse(void*, float, float, float, float) {
  g_calls.push_back("move");
  return Status::Ok();
}

Status SendFocus(void*, bool focused) {
  g_calls.push_back(focused ? "gained" : "lost");
  return g_focus_fails ? Status::Error(StatusCode::kPlatformError, "focus") : Status::Ok();
}

template <typename Payload>
RobloxInputDispatchState Send(RobloxInputRouter& router, const Payload& payload) {
  blox7::platform::PlatformEvent event;
  event.payload = payload;
  return router.HandleEvent(event).state;
}

blox7::platform::KeyEvent W(bool pressed) {
  blox7::platform::KeyEvent key{};
  key.scancode = SDL_SCANCODE_W;
  key.keycode = 'w';
  key.pressed = pressed;
  return key;
}

std::string Calls() {
  std::string all;
  for (const std::string& call : g_calls) all += (all.empty() ? "" : ", ") + call;
  g_calls.clear();
  return all;
}

void Routed() {
  using blox7::platform::MouseMotionEvent;
  using blox7::platform::WindowFocusEvent;
  RobloxInputSink sink;
  sink.key = &SendKey;
  sink.mouse_move = &SendMouse;
  sink.window_focus = &SendFocus;
  const blox7::runtime::RobloxInputViewport viewport = {1280, 720, 1280, 720, 1.0F};
  const auto is = [](const std::string& wanted, const char* what) {
    const std::string got = Calls();
    Expect(got == wanted, std::string(what) + ": " + (got.empty() ? "nothing" : got));
  };
  {
    RobloxInputRouter router(sink);
    Send(router, WindowFocusEvent{false});
    is("", "before the game input starts nothing is sent");
    Expect(router.Activate(viewport, true).ok(), "activate focused");
    is("", "starting focused sends nothing");
    Send(router, WindowFocusEvent{true});
    is("", "a second gain sends nothing");
    Send(router, W(true));
    is("press 51", "W goes down");
    Send(router, WindowFocusEvent{false});
    is("release 51, lost", "alt-tab with W held: the key is released first");
    Send(router, WindowFocusEvent{false});
    is("", "a second loss sends nothing");
    Send(router, MouseMotionEvent{});
    is("move", "the pointer crosses the window in the background");
    Send(router, WindowFocusEvent{false});
    is("", "a loss after that is still the same loss");
    Send(router, WindowFocusEvent{true});
    is("gained", "back in the game");
    Send(router, WindowFocusEvent{false});
    Send(router, WindowFocusEvent{true});
    is("lost, gained", "a quick alt-tab sends both");
  }
  {
    RobloxInputRouter router(sink);
    Expect(router.Activate(viewport, false).ok(), "activate in the background");
    Send(router, WindowFocusEvent{false});
    is("", "starting in the background sends nothing");
    Send(router, WindowFocusEvent{true});
    is("gained", "the first click into the window");
  }
  {
    RobloxInputRouter router(sink);
    router.Activate(viewport, true);
    Send(router, W(true));
    g_key_fails = true;
    const RobloxInputDispatchState state = Send(router, WindowFocusEvent{false});
    g_key_fails = false;
    is("press 51, release 51, lost", "a key release that fails doesn't hide the alt-tab");
    Expect(state == RobloxInputDispatchState::kNativeError && router.Snapshot().native_errors == 1,
           "the failed release is still counted once");
    g_focus_fails = true;
    Expect(Send(router, WindowFocusEvent{true}) == RobloxInputDispatchState::kNativeError &&
               router.Snapshot().focused,
           "a failed focus change is reported and input goes on");
    g_focus_fails = false;
    Calls();
  }
  {
    RobloxInputSink without = sink;
    without.window_focus = nullptr;
    RobloxInputRouter router(without);
    router.Activate(viewport, true);
    Send(router, W(true));
    const RobloxInputDispatchState lost = Send(router, WindowFocusEvent{false});
    is("press 51, release 51", "without the call keys are released as before");
    Expect(lost == RobloxInputDispatchState::kStateUpdated && !router.Snapshot().focused, "and focus is tracked");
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
  *exported = ExportOf(file, "Java_com_roblox_engine_jni_NativeInputInterface_nativePassMouseMove");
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
  const std::optional<WindowFocusSite> site = FindWindowFocusSite(*image, *exported);
  const double took = Now() - start;
  std::printf("      %s: %s, %.3f ms\n", path.c_str(), Describe(site).c_str(), took);
  if (equals != std::string::npos) {
    Expect(Describe(site) == arg.substr(equals + 1), "window focus of " + path + " is " + arg.substr(equals + 1));
  }
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    Found();
    Refused();
    Routed();
  }
  for (int i = 1; i < argc; ++i) RealFile(argv[i]);
  std::printf("%s\n", g_failures == 0 ? "all ok" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
