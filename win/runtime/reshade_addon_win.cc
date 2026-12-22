#include "blox7/graphics/reshade_addon.h"

#include <algorithm>
#include <cstdio>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

extern "C" void* __w32_attach_thread(void);
extern "C" void* __w32_pe_open(const char* utf8_path);
extern "C" void* __w32_pe_symbol(void* module, const char* name);

namespace blox7 {
namespace graphics {
namespace {

#define MS __attribute__((ms_abi))

constexpr uint32_t kApiVersion = 14;
constexpr uint32_t kInitEffectRuntime = 9;
constexpr uint32_t kDestroyEffectRuntime = 10;
constexpr uint32_t kBeginEffects = 76;
constexpr uint32_t kReloadedEffects = 78;
constexpr uint32_t kImGuiOnlyForAddons = 18600;
constexpr uint8_t kGenericDepthData[16] = {0xc7, 0x63, 0x63, 0x7c, 0x4e, 0xf9, 0x7a, 0x43,
                                           0x91, 0x60, 0x14, 0x17, 0x82, 0xc4, 0x4a, 0x98};

struct EffectRuntime {
  struct Methods {
    uint64_t(MS* get_native)(const EffectRuntime*);
    void(MS* get_private_data)(const EffectRuntime*, const uint8_t id[16], uint64_t* data);
    void* others[44];
    void(MS* update_texture_bindings)(EffectRuntime*, const char* semantic, uint64_t view, uint64_t srgb_view);
  };
  const Methods* methods;
};

struct Effects {
  EffectRuntime* runtime;
  uint64_t own_view;
  std::optional<uint64_t> bound;
};

std::mutex g_mutex;
std::vector<Effects> g_effects;
ReShadeDepthView g_view;

ReShadeDepthPick* PickOf(const EffectRuntime* runtime) {
  uint64_t data = 0;
  runtime->methods->get_private_data(runtime, kGenericDepthData, &data);
  return reinterpret_cast<ReShadeDepthPick*>(data);
}

Effects* EffectsOf(const EffectRuntime* runtime) {
  const auto found = std::find_if(g_effects.begin(), g_effects.end(),
                                  [runtime](const Effects& effects) { return effects.runtime == runtime; });
  return found != g_effects.end() ? &*found : nullptr;
}

void NoteOwnView(Effects* effects, uint64_t view) {
  if (effects->own_view == view) return;
  effects->own_view = view;
  effects->bound.reset();
}

void MS RuntimeCreated(EffectRuntime* runtime) {
  __w32_attach_thread();
  std::lock_guard<std::mutex> lock(g_mutex);
  g_effects.push_back({runtime, 0, std::nullopt});
}

void MS RuntimeDestroyed(EffectRuntime* runtime) {
  __w32_attach_thread();
  std::lock_guard<std::mutex> lock(g_mutex);
  g_effects.erase(std::remove_if(g_effects.begin(), g_effects.end(),
                                 [runtime](const Effects& effects) { return effects.runtime == runtime; }),
                  g_effects.end());
}

void MS EffectsReloaded(EffectRuntime* runtime) {
  __w32_attach_thread();
  std::lock_guard<std::mutex> lock(g_mutex);
  if (Effects* effects = EffectsOf(runtime)) effects->bound.reset();
}

void MS EffectsBegin(EffectRuntime* runtime, void*, uint64_t, uint64_t) {
  __w32_attach_thread();
  const ReShadeDepthPick* pick = PickOf(runtime);
  if (pick == nullptr) return;
  const std::optional<uint64_t> view = g_view(*pick);
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    Effects* effects = EffectsOf(runtime);
    if (effects == nullptr) return;
    NoteOwnView(effects, pick->view);
    if (effects->bound == view) return;
  }
  runtime->methods->update_texture_bindings(runtime, "DEPTH", view.value_or(0), view.value_or(0));
  std::lock_guard<std::mutex> lock(g_mutex);
  if (Effects* effects = EffectsOf(runtime)) effects->bound = view;
}

template <typename T>
bool Find(void* module, const char* name, T* slot) {
  *slot = module != nullptr ? reinterpret_cast<T>(__w32_pe_symbol(module, name)) : nullptr;
  return *slot != nullptr;
}

struct ReShade {
  void* self = nullptr;
  bool(MS* register_addon)(void*, uint32_t) = nullptr;
  void(MS* unregister_addon)(void*) = nullptr;
  void(MS* register_event)(void*, uint32_t, void*) = nullptr;
  void(MS* unregister_event)(void*, uint32_t, void*) = nullptr;
  bool usable = false;
};

ReShade FindReShade() {
  ReShade reshade;
  void*(MS * GetModuleHandleW)(const char16_t*) = nullptr;
  if (!Find(__w32_pe_open("kernel32.dll"), "GetModuleHandleW", &GetModuleHandleW)) return reshade;
  void* module = GetModuleHandleW(u"ReShade64.dll");
  reshade.self = GetModuleHandleW(nullptr);
  reshade.usable = Find(module, "ReShadeRegisterAddon", &reshade.register_addon) &&
                   Find(module, "ReShadeUnregisterAddon", &reshade.unregister_addon) &&
                   Find(module, "ReShadeRegisterEventForAddon", &reshade.register_event) &&
                   Find(module, "ReShadeUnregisterEventForAddon", &reshade.unregister_event);
  if (!reshade.usable) {
    std::fprintf(stderr,
                 "  [reshade] this version picks the depth buffer on its own, 6.3 and newer get it from Blox7\n");
  }
  const void*(MS * imgui_functions)(uint32_t) = nullptr;
  if (Find(module, "ReShadeGetImGuiFunctionTable", &imgui_functions) &&
      imgui_functions(kImGuiOnlyForAddons) == nullptr) {
    std::fprintf(stderr,
                 "  [reshade] this ReShade turns its depth buffer off in online games, the download with full add-on "
                 "support keeps it on\n");
  }
  return reshade;
}

ReShade& Loaded() {
  static ReShade reshade = FindReShade();
  return reshade;
}

struct Event {
  uint32_t id;
  void* callback;
};

const Event kEvents[] = {{kInitEffectRuntime, reinterpret_cast<void*>(&RuntimeCreated)},
                         {kDestroyEffectRuntime, reinterpret_cast<void*>(&RuntimeDestroyed)},
                         {kBeginEffects, reinterpret_cast<void*>(&EffectsBegin)},
                         {kReloadedEffects, reinterpret_cast<void*>(&EffectsReloaded)}};

}  // namespace

bool RegisterReShadeAddon(ReShadeDepthView view) {
  ReShade& reshade = Loaded();
  if (!reshade.usable) return false;
  if (!reshade.register_addon(reshade.self, kApiVersion)) {
    reshade.usable = false;
    std::fprintf(stderr,
                 "  [reshade] Blox7 is off in ReShade's add-ons, ReShade picks the depth buffer on its own\n");
    return false;
  }
  g_view = std::move(view);
  for (const Event& event : kEvents) reshade.register_event(reshade.self, event.id, event.callback);
  return true;
}

void UnregisterReShadeAddon() {
  const ReShade& reshade = Loaded();
  for (const Event& event : kEvents) reshade.unregister_event(reshade.self, event.id, event.callback);
  reshade.unregister_addon(reshade.self);
  std::lock_guard<std::mutex> lock(g_mutex);
  g_effects.clear();
}

bool VisitReShadeDepthPick(std::uint64_t swapchain, const std::function<void(ReShadeDepthPick*)>& visit) {
  std::lock_guard<std::mutex> lock(g_mutex);
  bool found = false;
  for (Effects& effects : g_effects) {
    if (effects.runtime->methods->get_native(effects.runtime) != swapchain) continue;
    ReShadeDepthPick* pick = PickOf(effects.runtime);
    if (pick == nullptr) continue;
    NoteOwnView(&effects, pick->view);
    visit(pick);
    found = true;
  }
  return found;
}

bool ReShadeReadsDepth(std::uint64_t view) {
  std::lock_guard<std::mutex> lock(g_mutex);
  return std::any_of(g_effects.begin(), g_effects.end(),
                     [view](const Effects& effects) { return effects.bound == view; });
}

}  // namespace graphics
}  // namespace blox7
