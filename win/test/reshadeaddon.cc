#define __w32_attach_thread TestAttachThread
#define __w32_pe_open TestOpen
#define __w32_pe_symbol TestSymbol
#include "../runtime/reshade_addon_win.cc"

#include <map>
#include <string>

namespace {

using blox7::graphics::EffectRuntime;
using blox7::graphics::FindReShade;
using blox7::graphics::Loaded;
using blox7::graphics::ReShadeDepthPick;
using blox7::graphics::ReShadeReadsDepth;
using blox7::graphics::RegisterReShadeAddon;
using blox7::graphics::UnregisterReShadeAddon;
using blox7::graphics::VisitReShadeDepthPick;

int g_failures = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

int g_kernel;
int g_reshade;
int g_exe;

struct Installed {
  bool loaded = true;
  bool full = true;
  bool events_by_addon = true;
  bool imgui = true;
  bool allowed = true;
  uint32_t asked_api = 0;
  std::map<uint32_t, void*> events;
  std::string steps;
};

Installed g;
std::optional<uint64_t> g_view;

void* MS GetModule(const char16_t* name) {
  if (name == nullptr) return &g_exe;
  return g.loaded && std::u16string(name) == u"ReShade64.dll" ? &g_reshade : nullptr;
}

bool MS RegisterAddon(void* module, uint32_t api) {
  g.asked_api = module == &g_exe ? api : 0;
  g.steps += "on ";
  return g.allowed;
}

void MS UnregisterAddon(void* module) { g.steps += module == &g_exe && g.events.empty() ? "off " : "off-too-early "; }

void MS RegisterEvent(void* module, uint32_t event, void* callback) {
  if (module == &g_exe) g.events[event] = callback;
}

void MS UnregisterEvent(void* module, uint32_t event, void* callback) {
  if (module == &g_exe && g.events[event] == callback) g.events.erase(event);
}

const void* MS ImGuiFunctions(uint32_t version) { return g.full || version >= 19250 ? &g_reshade : nullptr; }

std::string Start(const Installed& installed) {
  g = installed;
  std::fflush(stderr);
  char* text = nullptr;
  size_t size = 0;
  FILE* const before = stderr;
  stderr = open_memstream(&text, &size);
  Loaded() = FindReShade();
  const bool on = RegisterReShadeAddon([](const ReShadeDepthPick&) { return g_view; });
  std::fclose(stderr);
  stderr = before;
  std::string log(text, size);
  std::free(text);
  return (on ? "on|" : "no|") + log;
}

int Lines(const std::string& text) { return static_cast<int>(std::count(text.begin(), text.end(), '\n')); }

bool Has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

struct Runtime {
  EffectRuntime::Methods methods;
  EffectRuntime runtime;
  uint64_t swapchain;
  ReShadeDepthPick* pick;
  uint64_t depth = 0;
  int binds = 0;
};

const Runtime* Owner(const EffectRuntime* runtime) {
  return reinterpret_cast<const Runtime*>(reinterpret_cast<const char*>(runtime) - offsetof(Runtime, runtime));
}

uint64_t MS Native(const EffectRuntime* runtime) { return Owner(runtime)->swapchain; }

void MS PrivateData(const EffectRuntime* runtime, const uint8_t id[16], uint64_t* data) {
  if (id[0] == 0xc7 && id[15] == 0x98) *data = reinterpret_cast<uint64_t>(Owner(runtime)->pick);
}

void MS Bind(EffectRuntime* runtime, const char* semantic, uint64_t view, uint64_t srgb_view) {
  Runtime* owner = const_cast<Runtime*>(Owner(runtime));
  owner->depth = std::string(semantic) == "DEPTH" && view == srgb_view ? view : 0xbad;
  ++owner->binds;
}

using RuntimeEvent = void(MS*)(EffectRuntime*);
using EffectsEvent = void(MS*)(EffectRuntime*, void*, uint64_t, uint64_t);

void Created(Runtime* runtime) {
  runtime->runtime.methods = &runtime->methods;
  reinterpret_cast<RuntimeEvent>(g.events[9])(&runtime->runtime);
}

void Destroyed(Runtime* runtime) { reinterpret_cast<RuntimeEvent>(g.events[10])(&runtime->runtime); }

int Effects(Runtime* runtime) {
  const int before = runtime->binds;
  reinterpret_cast<EffectsEvent>(g.events[76])(&runtime->runtime, nullptr, 0, 0);
  return runtime->binds - before;
}

void Binding() {
  Start({});
  ReShadeDepthPick pick{1, 1, 900};
  Runtime one{{&Native, &PrivateData, {}, &Bind}, {}, 77, &pick};
  Runtime bare{{&Native, &PrivateData, {}, &Bind}, {}, 78, nullptr};
  const auto look = [](ReShadeDepthPick*) {};
  Created(&one);
  Created(&bare);
  g_view = std::nullopt;
  Expect(Effects(&one) == 0, "effects that are left to ReShade keep its depth");
  g_view = 5;
  Expect(Effects(&bare) == 0, "effects without the depth add-on get nothing");
  Expect(Effects(&one) == 1 && one.depth == 5 && ReShadeReadsDepth(5), "effects read the depth from Blox7");
  Expect(Effects(&one) == 0 && Effects(&one) == 0, "it is set once, not every frame");
  g_view = 0;
  Expect(Effects(&one) == 1 && one.depth == 0 && !ReShadeReadsDepth(5), "a menu takes it away");
  Expect(Effects(&one) == 0, "also just once");
  g_view = 6;
  Expect(Effects(&one) == 1 && one.depth == 6 && ReShadeReadsDepth(6), "and the game gets it back");

  pick.view = 901;
  Expect(Effects(&one) == 1 && one.depth == 6, "ReShade putting its own one there is undone in the same frame");
  pick.view = 0;
  VisitReShadeDepthPick(77, look);
  Expect(!ReShadeReadsDepth(6), "a reset in ReShade's menu is seen");
  pick.view = 901;
  Expect(Effects(&one) == 1 && one.depth == 6, "even when its new one looks like the old one");
  reinterpret_cast<RuntimeEvent>(g.events[78])(&one.runtime);
  Expect(!ReShadeReadsDepth(6) && Effects(&one) == 1 && one.depth == 6, "reloaded effects get it again");

  pick.view = 902;
  g_view = std::nullopt;
  Expect(Effects(&one) == 0 && !ReShadeReadsDepth(6), "a buffer picked by hand is not touched");
  g_view = 6;
  Effects(&one);
  g_view = std::nullopt;
  Expect(Effects(&one) == 1 && one.depth == 0 && !ReShadeReadsDepth(6),
         "depth from Blox7 never stays behind once it is ReShade's turn");

  ReShadeDepthPick second{1, 1, 903};
  Runtime two{{&Native, &PrivateData, {}, &Bind}, {}, 79, &second};
  Created(&two);
  g_view = 7;
  Effects(&one);
  g_view = 8;
  Effects(&two);
  Expect(one.depth == 7 && two.depth == 8 && ReShadeReadsDepth(7) && ReShadeReadsDepth(8),
         "two windows keep their own");
  Destroyed(&one);
  Expect(!ReShadeReadsDepth(7) && ReShadeReadsDepth(8), "a closed window reads nothing any more");
  UnregisterReShadeAddon();
  Expect(!ReShadeReadsDepth(8), "and nothing does after signing off");
}

}  // namespace

extern "C" void* TestAttachThread(void) { return nullptr; }

extern "C" void* TestOpen(const char* name) { return std::string(name) == "kernel32.dll" ? &g_kernel : nullptr; }

extern "C" void* TestSymbol(void* module, const char* name) {
  const std::string wanted = name;
  if (module == &g_kernel && wanted == "GetModuleHandleW") return reinterpret_cast<void*>(&GetModule);
  if (module != &g_reshade) return nullptr;
  if (wanted == "ReShadeRegisterAddon") return reinterpret_cast<void*>(&RegisterAddon);
  if (wanted == "ReShadeUnregisterAddon") return reinterpret_cast<void*>(&UnregisterAddon);
  if (wanted == "ReShadeRegisterEventForAddon" && g.events_by_addon) return reinterpret_cast<void*>(&RegisterEvent);
  if (wanted == "ReShadeUnregisterEventForAddon" && g.events_by_addon) return reinterpret_cast<void*>(&UnregisterEvent);
  if (wanted == "ReShadeGetImGuiFunctionTable" && g.imgui) return reinterpret_cast<void*>(&ImGuiFunctions);
  return nullptr;
}

int main() {
  std::string start = Start({});
  Expect(start == "on|", "the version with full add-on support: Blox7 signs on and says nothing");
  Expect(g.asked_api == 14 && g.events.size() == 4 && g.events.count(9) == 1 && g.events.count(10) == 1 &&
             g.events.count(76) == 1 && g.events.count(78) == 1,
         "it asks for the interface of 6.3 and only hears about effects");

  ReShadeDepthPick pick{};
  Runtime one{{&Native, &PrivateData, {}, &Bind}, {}, 77, &pick};
  Runtime other{{&Native, &PrivateData, {}, &Bind}, {}, 78, nullptr};
  int visits = 0;
  const auto visit = [&](ReShadeDepthPick* seen) { visits += seen == &pick; };
  Expect(!VisitReShadeDepthPick(77, visit), "no effects yet: nothing to offer depth to");
  Created(&one);
  Created(&other);
  Expect(VisitReShadeDepthPick(77, visit) && visits == 1, "the window's effects are found");
  Expect(!VisitReShadeDepthPick(78, visit) && visits == 1, "effects without ReShade's depth add-on are left alone");
  Expect(!VisitReShadeDepthPick(79, visit) && visits == 1, "another window has none");
  Destroyed(&one);
  Expect(!VisitReShadeDepthPick(77, visit) && visits == 1, "gone effects are forgotten");

  Created(&one);
  UnregisterReShadeAddon();
  Expect(g.steps == "on off " && g.events.empty(), "it stops listening before it signs off");
  Expect(!VisitReShadeDepthPick(77, visit), "nothing is touched after signing off");
  const auto view = [](const ReShadeDepthPick&) { return g_view; };
  Expect(RegisterReShadeAddon(view) && g.events.size() == 4, "a new device signs on again");

  Installed normal;
  normal.full = false;
  start = Start(normal);
  Expect(Has(start, "on|") && Lines(start) == 1 && Has(start, "full add-on support"),
         "the normal version: the log names the download that keeps depth on");

  Installed old;
  old.events_by_addon = false;
  start = Start(old);
  Expect(Has(start, "no|") && Lines(start) == 1 && Has(start, "6.3 and newer") && g.steps.empty(),
         "before 6.3: the log says so and nothing is signed on");

  Installed off;
  off.allowed = false;
  start = Start(off);
  Expect(Has(start, "no|") && Lines(start) == 1 && Has(start, "off in ReShade's add-ons") && g.events.empty(),
         "switched off in ReShade: the log says so");
  Expect(!RegisterReShadeAddon(view) && g.steps == "on ", "and it is not asked again");

  Installed bare;
  bare.imgui = false;
  Expect(Start(bare) == "on|", "a build without a menu is not called the normal one");

  Binding();

  std::printf("%d failure(s)\n", g_failures);
  return g_failures == 0 ? 0 : 1;
}
