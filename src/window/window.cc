#include "window/window.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_video.h>
#include <SDL3/SDL_vulkan.h>
#include <dlfcn.h>
#include <unistd.h>
#include <x86intrin.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "blox7/graphics/present_mode_policy.h"
#include "blox7/graphics/roblox_renderer_checks.h"
#include "blox7/platform/display_refresh_capabilities.h"
#include "blox7/platform/sdl_application_metadata.h"
#include "blox7/platform/sdl_event_converter.h"
#include "blox7/platform/sdl_window_icon.h"
#include "runtime/runtime_paths.h"
#include "window/gl_capture_feed.h"
#include "window/hardware_cursor.h"
#include "window/input_pump_pacer.h"
#include "window/key_release_gate.h"
#include "window/main_thread_command_gate.h"
#include "window/present_progress_gate.h"
#include "window/roblox_fullscreen_menu_request_gate.h"
#include "window/swap_pacing_watch.h"
#include "window/vulkan_surface_recovery_gate.h"
#include "window/window_fullscreen_request_gate.h"
#include "window/window_fullscreen_state_sync.h"
#include "window/window_pointer_capture_owner.h"
#include "window/window_state_store.h"
#include "window/window_text_input_owner.h"

namespace blox7::win32 {
bool UpdateTextLayer(void* game_window);
void DestroyTextLayer();
void UpdateNoticeLayer(void* game_window);
void DestroyNoticeLayer();
bool KeepFullscreenComposited(void* game_window);
}  // namespace blox7::win32
extern "C" void* __w32_pe_open(const char* utf8_path);
extern "C" void* __w32_pe_symbol(void* module, const char* name);
extern "C" const char* __w32_exe_dir(void);
extern "C" void __w32_present_priority_hold(int reason, int on);
extern "C" int __w32_input_priority(int on);
extern "C" void __w32_present_begin();
extern "C" void __w32_present_pacing(int on);
extern "C" void __w32_frame_beat();
extern "C" void __w32_perf_shown(int shown);
extern "C" void __w32_perf_refresh(uint64_t period_ns, uint64_t primary_ns);
extern "C" void __w32_minimized(int on);
extern "C" void __w32_perf_pump(int64_t ns, int events, int moves, int step);
extern "C" uint64_t __w32_perf_thread_cycles();
extern "C" int blox7_angle_blob_cache(const char* dir);
extern "C" int blox7_angle_build(SDL_Window* window, char* out, size_t capacity);
extern "C" int blox7_angle_report(char* out, size_t capacity);
extern "C" int blox7_gl_program_cache(const char* dir);
extern "C" int blox7_egl_has_extension(void* display, const char* name);

namespace blox7 {
namespace window {

using EGLDisplay = void*;
using EGLConfig = void*;
using EGLContext = void*;
using EGLSurface = void*;
using EGLint = int;

static constexpr EGLint EGL_NONE_VAL = 0x3038;
static constexpr EGLint EGL_PLATFORM_ANGLE_ANGLE_VAL = 0x3202;
static constexpr EGLint EGL_PLATFORM_ANGLE_TYPE_ANGLE_VAL = 0x3203;
static constexpr EGLint EGL_PLATFORM_ANGLE_DEVICE_TYPE_ANGLE_VAL = 0x3209;
static constexpr EGLint EGL_PLATFORM_ANGLE_DEVICE_TYPE_HARDWARE_ANGLE_VAL =
    0x320a;
static constexpr EGLint EGL_PLATFORM_ANGLE_MAX_VERSION_MAJOR_ANGLE_VAL = 0x3204;
static constexpr EGLint EGL_PLATFORM_ANGLE_MAX_VERSION_MINOR_ANGLE_VAL = 0x3205;
static constexpr EGLint EGL_PLATFORM_ANGLE_TYPE_D3D11_ANGLE_VAL = 0x3208;
static constexpr EGLint EGL_PLATFORM_ANGLE_DEVICE_TYPE_D3D_WARP_ANGLE_VAL =
    0x320B;
static constexpr EGLint EGL_FEATURE_OVERRIDES_ENABLED_ANGLE_VAL = 0x3466;
static constexpr EGLint EGL_EXPERIMENTAL_PRESENT_PATH_ANGLE_VAL = 0x33A4;
static constexpr EGLint EGL_EXPERIMENTAL_PRESENT_PATH_FAST_ANGLE_VAL = 0x33A9;
static constexpr EGLint EGL_CONTEXT_RESET_NOTIFICATION_STRATEGY_VAL = 0x3138;
static constexpr EGLint EGL_LOSE_CONTEXT_ON_RESET_VAL = 0x31BF;

struct WindowState {
  SDL_Window* sdl_window = nullptr;
  EGLDisplay egl_display = nullptr;
  EGLConfig egl_config = nullptr;
  EGLSurface egl_surface = nullptr;
  EGLContext egl_context = nullptr;
  void* native_window = nullptr;
  int width = 1280;
  int height = 720;
  bool initialised = false;
  bool quit_requested = false;
  bool visible = false;
  bool direct_vulkan = false;
  bool direct3d9 = false;
  bool fullscreen_readiness_requested = false;
  bool fullscreen_readiness_return_requested = false;
  bool restored_fullscreen_sync_pending = false;
  int fullscreen_readiness_present_baseline = 0;
  bool state_persistence_active = false;
  bool state_persistence_dirty = false;
  uint64_t state_persistence_change_ticks_ns = 0;
  PersistedWindowState persisted_window;
  platform::DisplayRefreshCapabilities display_refresh;
};

static WindowState g_state;
static std::atomic<Direct3D9QuitHook> g_direct3d9_quit_hook{nullptr};
static std::atomic<bool> g_direct3d9_closing{false};
static bool g_direct3d9_presenting = false;
static constexpr uint64_t kModeChangeSettlesNs = 5000000000ULL;
static std::atomic<bool> g_own_display_mode{false};
static std::atomic<uint64_t> g_mode_change_ns{0};
static std::atomic<int> g_real_swap_count{0};
static std::atomic<uint64_t> g_first_present_ticks_ns{0};
static std::atomic<bool> g_fullscreen_switching{false};
static std::atomic<SDL_ThreadID> g_pump_thread_id{0};
static std::atomic<bool> g_show_requested{false};
static std::atomic<bool> g_front_requested{false};
static void (*g_live_resize_tick)(void*) = nullptr;
static void* g_live_resize_context = nullptr;
static bool g_in_live_resize_tick = false;
static uint64_t g_live_resize_ticks = 0;
static bool g_live_resize_watch_added = false;

static bool SDLCALL LiveResizeWatch(void*, SDL_Event* event) {
  if (event->type == SDL_EVENT_WINDOW_EXPOSED && event->window.data1 == 1 &&
      g_live_resize_tick != nullptr && !g_in_live_resize_tick) {
    g_in_live_resize_tick = true;
    ++g_live_resize_ticks;
    g_live_resize_tick(g_live_resize_context);
    g_in_live_resize_tick = false;
  }
  return true;
}

void SetLiveResizeTick(void (*tick)(void*), void* context) {
  g_live_resize_tick = tick;
  g_live_resize_context = context;
  if (tick != nullptr && !g_live_resize_watch_added) {
    g_live_resize_watch_added = SDL_AddEventWatch(LiveResizeWatch, nullptr);
  }
}
static InputPumpPacer g_input_pump_pacer;
static PresentLifecycleGate g_present_lifecycle;
static PresentProgressGate g_present_progress_gate;
static VulkanSurfaceRecoveryGate g_vulkan_surface_recovery_gate;
static WindowSurfaceLifecycle g_window_surface_lifecycle;
static PlatformEventObserverGate g_platform_event_observer;
static MainThreadCommandGate g_pre_text_input_pump_gate;
static WindowFullscreenRequestGate g_fullscreen_request_gate;
static RobloxFullscreenMenuRequestGate g_fullscreen_menu_request_gate;
static WindowFullscreenStateSync g_fullscreen_state_sync;
static std::unique_ptr<SdlTextInputBackend> g_text_input_backend;
static std::unique_ptr<WindowTextInputOwner> g_text_input_owner;
static std::unique_ptr<SdlPointerCaptureBackend> g_pointer_capture_backend;
static std::unique_ptr<WindowPointerCaptureOwner> g_pointer_capture_owner;
struct BuiltCursor {
  HardwareCursorPicture picture;
  float scale = 0.0f;
  SDL_Cursor* cursor = nullptr;
};
static constexpr int kLargestKeptCursor = 128;
static constexpr int kLargestXpCursor = 48;
static constexpr int64_t kNamedPumpTurnNs = 1000000;
static constexpr uint64_t kLateWaitNs = 20000000;
static constexpr uint64_t kLateWaitsWithinNs = 5000000000;
static constexpr int kLateWaitsToActOn = 3;
static constexpr uint64_t kTurnBudgetNs = 500000;
static constexpr uint64_t kSpareTurnsNs = 2000000;
static BuiltCursor g_built_cursors[4];
static SDL_Cursor* g_large_cursor = nullptr;
static uint64_t g_hardware_cursor_seen = 0;
static HardwareCursorPicture g_hardware_picture;
static float g_hardware_cursor_scale = 0.0f;
static uint64_t g_gamepads_due_ns = 0;
static int64_t g_turn_delivery_tsc = 0;
static bool g_wait_pumped = false;
static uint64_t g_wait_due_ns = 0;
static uint64_t g_first_late_wait_ns = 0;
static int g_late_waits = 0;
static uint64_t g_turns_used_ns = 0;
static bool g_window_away = true;
static bool g_input_starved = false;
static bool g_input_goes_first = false;
static bool g_auto_angle_retry_attempted = false;
static bool g_angle_failed_first = false;
static std::string g_remembered_angle;
static bool g_gpu_lacks_gles3 = false;
static std::filesystem::path g_window_state_path;

WindowStartupPresentationPlan RestoredWindowPresentationPlan() {
  if (!g_state.state_persistence_active) {
    return {};
  }
  return PlanWindowStartupPresentation(g_state.persisted_window);
}

void ApplyMinimumWindowSize(SDL_Window* window) {
  if (window == nullptr) {
    return;
  }
  if (!SDL_SetWindowMinimumSize(window, kMinimumWindowWidth,
                                kMinimumWindowHeight)) {
    std::fprintf(stderr, "  [window] SDL minimum size rejected: %s\n",
                 SDL_GetError());
  }
}

void ApplyRestoredWindowMaximization(
    SDL_Window* window, const WindowStartupPresentationPlan& plan) {
  if (window == nullptr || !plan.maximize_after_constraints) {
    return;
  }
  if (!SDL_MaximizeWindow(window)) {
    std::fprintf(stderr, "  [window-state] SDL maximize restore failed: %s\n",
                 SDL_GetError());
  }
}

void ApplyWindowIcon(SDL_Window* window) {
  const Status status = platform::ApplySdlWindowIcon(window);
  if (!status.ok()) {
    std::fprintf(stderr, "  [window] SDL window icon unavailable: %s\n",
                 status.message().c_str());
  }
}

void RedrawWholeClientOnResize(SDL_Window* window) {
  using GetClassLongPtrFn = uintptr_t(__attribute__((ms_abi)) *)(void*, int32_t);
  using SetClassLongPtrFn =
      uintptr_t(__attribute__((ms_abi)) *)(void*, int32_t, uintptr_t);
  static void* const user32 = __w32_pe_open("user32.dll");
  static const auto get_class_long = reinterpret_cast<GetClassLongPtrFn>(
      user32 != nullptr ? __w32_pe_symbol(user32, "GetClassLongPtrW")
                        : nullptr);
  static const auto set_class_long = reinterpret_cast<SetClassLongPtrFn>(
      user32 != nullptr ? __w32_pe_symbol(user32, "SetClassLongPtrW")
                        : nullptr);
  void* hwnd =
      SDL_GetPointerProperty(SDL_GetWindowProperties(window),
                             SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
  if (get_class_long == nullptr || set_class_long == nullptr ||
      hwnd == nullptr) {
    return;
  }
  constexpr int32_t kGclStyle = -26;
  constexpr uintptr_t kCsVRedraw = 0x0001;
  constexpr uintptr_t kCsHRedraw = 0x0002;
  set_class_long(hwnd, kGclStyle,
                 get_class_long(hwnd, kGclStyle) | kCsVRedraw | kCsHRedraw);
}

// borderless just inherits the desktop rate, so ask for exclusive fullscreen
void ApplyFullscreenRefreshMode(SDL_Window* window) {
  const char* value = std::getenv("BLOX7_FULLSCREEN_REFRESH");
  const float refresh = value != nullptr ? std::strtof(value, nullptr) : 0.0f;
  if (window == nullptr || refresh <= 0.0f) {
    return;
  }
  const SDL_DisplayID display = SDL_GetDisplayForWindow(window);
  const SDL_DisplayMode* desktop = SDL_GetDesktopDisplayMode(display);
  SDL_DisplayMode mode{};
  const bool found =
      desktop != nullptr &&
      SDL_GetClosestFullscreenDisplayMode(display, desktop->w, desktop->h,
                                          refresh, false, &mode);
  if (found && mode.w == desktop->w && mode.h == desktop->h &&
      mode.refresh_rate_numerator == desktop->refresh_rate_numerator &&
      mode.refresh_rate_denominator == desktop->refresh_rate_denominator) {
    std::fprintf(stderr,
                 "  [fullscreen] desktop already runs %.2f Hz, "
                 "staying borderless\n",
                 desktop->refresh_rate);
    return;
  }
  if (!found || !SDL_SetWindowFullscreenMode(window, &mode)) {
    std::fprintf(stderr, "  [fullscreen] no %.0f Hz mode, staying borderless: %s\n",
                 refresh, SDL_GetError());
    return;
  }
  std::fprintf(stderr, "  [fullscreen] exclusive mode %dx%d at %.2f Hz\n",
               mode.w, mode.h, mode.refresh_rate);
}

void NoteOwnModeChange() {
  if (g_own_display_mode.load(std::memory_order_relaxed)) {
    g_mode_change_ns.store(SDL_GetTicksNS(), std::memory_order_relaxed);
  }
}

bool SDLCALL OwnModeChangeWatch(void*, SDL_Event* event) {
  if ((event->type == SDL_EVENT_WINDOW_SHOWN ||
       event->type == SDL_EVENT_WINDOW_HIDDEN ||
       event->type == SDL_EVENT_WINDOW_MINIMIZED ||
       event->type == SDL_EVENT_WINDOW_RESTORED ||
       event->type == SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED) &&
      (SDL_GetWindowFlags(g_state.sdl_window) & SDL_WINDOW_FULLSCREEN) != 0) {
    NoteOwnModeChange();
  }
  return true;
}

void WatchOwnModeChanges(SDL_Window* window) {
  if (SDL_GetWindowFullscreenMode(window) == nullptr) {
    return;
  }
  g_own_display_mode.store(true, std::memory_order_relaxed);
  NoteOwnModeChange();
  SDL_AddEventWatch(OwnModeChangeWatch, nullptr);
}

const char* GetEnvNonEmpty(const char* name) {
  if (name == nullptr) {
    return nullptr;
  }
  const char* raw = std::getenv(name);
  return raw != nullptr && raw[0] != '\0' ? raw : nullptr;
}

bool IsEnabledEnv(const char* name) {
  const char* value = GetEnvNonEmpty(name);
  return value != nullptr && std::strcmp(value, "0") != 0;
}

bool WindowTraceEnabled() {
  static const bool enabled = IsEnabledEnv("BLOX7_WINDOW_TRACE") ||
                              IsEnabledEnv("BLOX7_TRACE_ALL") ||
                              IsEnabledEnv("BLOX7_FULL_TRACE");
  return enabled;
}

bool IsDisabledEnv(const char* name) {
  const char* value = GetEnvNonEmpty(name);
  return value != nullptr &&
         (std::strcmp(value, "0") == 0 || std::strcmp(value, "false") == 0 ||
          std::strcmp(value, "FALSE") == 0);
}

bool SelfTestWindow() {
  static const bool self_test = IsDisabledEnv("BLOX7_SHOW_WINDOW_ON_FIRST_SWAP");
  return self_test;
}

bool WindowStatePersistenceSuppressed() {
  return IsEnabledEnv("BLOX7_FULLSCREEN_READINESS") ||
         IsEnabledEnv("BLOX7_AUTO_EXIT_AFTER_PRESENT_MS");
}

bool SavedPositionIntersectsDisplay(const PersistedWindowState& state) {
  if (!state.has_position) {
    return false;
  }
  int display_count = 0;
  SDL_DisplayID* displays = SDL_GetDisplays(&display_count);
  if (displays == nullptr || display_count <= 0) {
    SDL_free(displays);
    return false;
  }
  const SDL_Rect top_edge = {state.x, state.y, state.width,
                             std::min(state.height, 64)};
  bool visible = false;
  for (int index = 0; index < display_count && !visible; ++index) {
    SDL_Rect bounds{};
    SDL_Rect intersection{};
    visible = SDL_GetDisplayBounds(displays[index], &bounds) &&
              SDL_GetRectIntersection(&top_edge, &bounds, &intersection) &&
              intersection.w >= 64 && intersection.h >= 32;
  }
  SDL_free(displays);
  return visible;
}

void ApplyRestoredWindowPosition() {
  if (g_state.sdl_window == nullptr || !g_state.persisted_window.has_position) {
    return;
  }
  if (!SavedPositionIntersectsDisplay(g_state.persisted_window)) {
    std::fprintf(stderr,
                 "  [window-state] saved position is outside active "
                 "displays; using compositor placement\n");
    return;
  }
  if (!SDL_SetWindowPosition(g_state.sdl_window, g_state.persisted_window.x,
                             g_state.persisted_window.y)) {
    std::fprintf(stderr, "  [window-state] SDL position restore failed: %s\n",
                 SDL_GetError());
  }
}

void KeepWindowFrameOnDisplay() {
  SDL_Window* window = g_state.sdl_window;
  if (window == nullptr || SelfTestWindow() ||
      (SDL_GetWindowFlags(window) &
       (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MAXIMIZED |
        SDL_WINDOW_MINIMIZED)) != 0) {
    return;
  }
  WindowArea client;
  WindowFrame frame;
  SDL_Rect usable{};
  if (!SDL_GetWindowPosition(window, &client.x, &client.y) ||
      !SDL_GetWindowSize(window, &client.width, &client.height) ||
      !SDL_GetWindowBordersSize(window, &frame.top, &frame.left, &frame.bottom,
                                &frame.right) ||
      !SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(window), &usable)) {
    return;
  }
  const WindowArea placed = KeepFrameOnDisplay(
      client, frame, {usable.x, usable.y, usable.w, usable.h});
  const bool resized =
      placed.width != client.width || placed.height != client.height;
  if (!resized && placed.x == client.x && placed.y == client.y) {
    return;
  }
  if ((resized && !SDL_SetWindowSize(window, placed.width, placed.height)) ||
      !SDL_SetWindowPosition(window, placed.x, placed.y)) {
    std::fprintf(stderr, "  [window] SDL placement failed: %s\n",
                 SDL_GetError());
    return;
  }
  std::fprintf(stderr,
               "  [window] %dx%d at %d,%d doesn't fit the display with its "
               "frame, now %dx%d at %d,%d\n",
               client.width, client.height, client.x, client.y, placed.width,
               placed.height, placed.x, placed.y);
}

void CaptureWindowState() {
  if (!g_state.state_persistence_active || g_state.sdl_window == nullptr) {
    return;
  }
  const SDL_WindowFlags flags = SDL_GetWindowFlags(g_state.sdl_window);
  g_state.persisted_window.fullscreen = (flags & SDL_WINDOW_FULLSCREEN) != 0;
  g_state.persisted_window.maximized = (flags & SDL_WINDOW_MAXIMIZED) != 0;
  if (g_state.persisted_window.fullscreen ||
      g_state.persisted_window.maximized) {
    return;
  }
  int width = 0;
  int height = 0;
  if (SDL_GetWindowSize(g_state.sdl_window, &width, &height) && width >= 160 &&
      height >= 120) {
    g_state.persisted_window.width = width;
    g_state.persisted_window.height = height;
  }
  int x = 0;
  int y = 0;
  if (SDL_GetWindowPosition(g_state.sdl_window, &x, &y)) {
    g_state.persisted_window.x = x;
    g_state.persisted_window.y = y;
    g_state.persisted_window.has_position = true;
  }
}

bool PersistWindowState() {
  if (!g_state.state_persistence_active || g_window_state_path.empty()) {
    return true;
  }
  CaptureWindowState();
  const Status status =
      StoreWindowState(g_window_state_path, g_state.persisted_window);
  if (!status.ok()) {
    std::fprintf(stderr, "  [window-state] save failed: %s\n",
                 status.message().c_str());
    return false;
  }
  g_state.state_persistence_dirty = false;
  return true;
}

void MarkWindowStateDirty() {
  if (!g_state.state_persistence_active) {
    return;
  }
  g_state.state_persistence_dirty = true;
  g_state.state_persistence_change_ticks_ns = SDL_GetTicksNS();
}

void MaybePersistWindowState() {
  constexpr uint64_t kSaveQuietPeriodNs = 250000000ULL;
  if (!g_state.state_persistence_dirty ||
      SDL_GetTicksNS() - g_state.state_persistence_change_ticks_ns <
          kSaveQuietPeriodNs) {
    return;
  }
  (void)PersistWindowState();
}

void MaybeSynchronizeRestoredFullscreenState() {
  if (!g_state.restored_fullscreen_sync_pending || !HasPresentedFrame()) {
    return;
  }
  const bool fullscreen =
      g_state.sdl_window != nullptr &&
      (SDL_GetWindowFlags(g_state.sdl_window) & SDL_WINDOW_FULLSCREEN) != 0;
  if (g_fullscreen_state_sync.Notify(fullscreen)) {
    g_state.restored_fullscreen_sync_pending = false;
  }
}

bool StringEquals(const char* value, const char* expected) {
  return value != nullptr && expected != nullptr &&
         std::strcmp(value, expected) == 0;
}

bool FileExists(const char* path) {
  return path != nullptr && path[0] != '\0' && access(path, R_OK) == 0;
}

const char* WindowsAngleMode() {
  const char* mode = GetEnvNonEmpty("BLOX7_ANGLE");
  return mode != nullptr ? mode : "auto";
}

bool WindowsAngleOff() { return StringEquals(WindowsAngleMode(), "off"); }

bool WindowsAngleWarp() { return StringEquals(WindowsAngleMode(), "warp"); }

bool WindowsAngleFastPresent() { return !StringEquals(GetEnvNonEmpty("BLOX7_ANGLE_PRESENT"), "copy"); }

bool WindowsAngleForced() {
  return g_auto_angle_retry_attempted ||
         StringEquals(WindowsAngleMode(), "on") || WindowsAngleWarp();
}

std::string WindowsBinFile(const char* name) {
  const char* dir = __w32_exe_dir();
  return std::string(dir != nullptr ? dir : "") + name;
}

bool WindowsAngleBundled() {
  static const bool bundled = [] {
    char exe[4097] = {};
    const ssize_t length = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (length <= 0 || static_cast<std::size_t>(length) >= sizeof exe - 1) {
      return false;
    }
    const std::filesystem::path bin =
        std::filesystem::path(std::string(exe, static_cast<std::size_t>(length)))
            .parent_path();
    for (const char* name : {"libEGL.dll", "libGLESv2.dll", "d3dcompiler_47.dll"}) {
      if (!FileExists((bin / name).string().c_str())) {
        return false;
      }
    }
    return true;
  }();
  return bundled;
}

bool WindowsAngleReady() {
  static const bool ready = [] {
    if (!WindowsAngleBundled()) {
      return false;
    }
    for (const char* name : {"d3dcompiler_47.dll", "libGLESv2.dll", "libEGL.dll"}) {
      const std::string path = WindowsBinFile(name);
      if (__w32_pe_open(path.c_str()) == nullptr) {
        fprintf(stderr, "  [window] cannot load %s\n", path.c_str());
        return false;
      }
    }
    return true;
  }();
  return ready;
}

struct D3DFeatureLevel {
  const char* name;
  int major;
  int minor;
};

bool ParseD3DFeatureLevel(const char* text, int* major, int* minor) {
  static constexpr D3DFeatureLevel kLevels[] = {
      {"9_3", 9, 3}, {"10_0", 10, 0}, {"10_1", 10, 1}, {"11_0", 11, 0},
      {"11_1", 11, 1}};
  if (text == nullptr) {
    return false;
  }
  for (const D3DFeatureLevel& level : kLevels) {
    if (StringEquals(text, level.name)) {
      *major = level.major;
      *minor = level.minor;
      return true;
    }
  }
  return false;
}

void WarnAboutUnknownWindowsAngleSettings() {
  static bool checked = false;
  if (checked) {
    return;
  }
  checked = true;
  const char* mode = GetEnvNonEmpty("BLOX7_ANGLE");
  if (mode != nullptr && !StringEquals(mode, "auto") &&
      !StringEquals(mode, "on") && !StringEquals(mode, "off") &&
      !StringEquals(mode, "warp") && !StringEquals(mode, "retry-test")) {
    fprintf(stderr,
            "  [window] BLOX7_ANGLE=%s is not auto, on, warp or off; using "
            "auto\n",
            mode);
  }
  const char* level = GetEnvNonEmpty("BLOX7_ANGLE_FEATURE_LEVEL");
  int major = 0;
  int minor = 0;
  if (level != nullptr && !ParseD3DFeatureLevel(level, &major, &minor)) {
    fprintf(stderr,
            "  [window] BLOX7_ANGLE_FEATURE_LEVEL=%s is not 9_3, 10_0, 10_1, "
            "11_0 or 11_1; ignored\n",
            level);
  }
}

const char* kAngleD3D11Features[] = {"allowES3OnFL10_0", nullptr};

SDL_EGLAttrib* SDLCALL AngleD3D11PlatformAttributes(void*) {
  SDL_EGLAttrib* attrs =
      static_cast<SDL_EGLAttrib*>(SDL_malloc(sizeof(SDL_EGLAttrib) * 13));
  if (attrs == nullptr) {
    return nullptr;
  }
  int i = 0;
  if (WindowsAngleFastPresent()) {
    attrs[i++] = EGL_EXPERIMENTAL_PRESENT_PATH_ANGLE_VAL;
    attrs[i++] = EGL_EXPERIMENTAL_PRESENT_PATH_FAST_ANGLE_VAL;
  }
  attrs[i++] = EGL_PLATFORM_ANGLE_TYPE_ANGLE_VAL;
  attrs[i++] = EGL_PLATFORM_ANGLE_TYPE_D3D11_ANGLE_VAL;
  attrs[i++] = EGL_PLATFORM_ANGLE_DEVICE_TYPE_ANGLE_VAL;
  attrs[i++] = WindowsAngleWarp()
                   ? EGL_PLATFORM_ANGLE_DEVICE_TYPE_D3D_WARP_ANGLE_VAL
                   : EGL_PLATFORM_ANGLE_DEVICE_TYPE_HARDWARE_ANGLE_VAL;
  attrs[i++] = EGL_FEATURE_OVERRIDES_ENABLED_ANGLE_VAL;
  attrs[i++] = reinterpret_cast<SDL_EGLAttrib>(kAngleD3D11Features);
  int major = 0;
  int minor = 0;
  if (ParseD3DFeatureLevel(GetEnvNonEmpty("BLOX7_ANGLE_FEATURE_LEVEL"), &major,
                           &minor)) {
    attrs[i++] = EGL_PLATFORM_ANGLE_MAX_VERSION_MAJOR_ANGLE_VAL;
    attrs[i++] = major;
    attrs[i++] = EGL_PLATFORM_ANGLE_MAX_VERSION_MINOR_ANGLE_VAL;
    attrs[i++] = minor;
  }
  attrs[i++] = EGL_NONE_VAL;
  return attrs;
}

SDL_EGLint* SDLCALL AngleContextAttributes(void*, SDL_EGLDisplay display,
                                           SDL_EGLConfig) {
  SDL_EGLint* attrs =
      static_cast<SDL_EGLint*>(SDL_malloc(sizeof(SDL_EGLint) * 3));
  if (attrs == nullptr) {
    return nullptr;
  }
  int i = 0;
  if (blox7_egl_has_extension(display, "EGL_EXT_create_context_robustness")) {
    attrs[i++] = EGL_CONTEXT_RESET_NOTIFICATION_STRATEGY_VAL;
    attrs[i++] = EGL_LOSE_CONTEXT_ON_RESET_VAL;
  }
  attrs[i++] = EGL_NONE_VAL;
  return attrs;
}

const char* WindowsGlString(unsigned int name) {
  using GetString = const unsigned char* (*)(unsigned int);
  const auto get_string =
      reinterpret_cast<GetString>(SDL_GL_GetProcAddress("glGetString"));
  return get_string != nullptr
             ? reinterpret_cast<const char*>(get_string(name))
             : nullptr;
}

bool ReadWindowsGlesVersion(int* major, int* minor) {
  const char* version = WindowsGlString(0x1F02);
  int parsed_major = 0;
  int parsed_minor = 0;
  if (version == nullptr ||
      std::sscanf(version, "OpenGL ES %d.%d", &parsed_major, &parsed_minor) !=
          2) {
    return false;
  }
  *major = parsed_major;
  *minor = parsed_minor;
  return true;
}

std::atomic<bool> g_vmware_gl{false};
std::atomic<bool> g_driver_gles{false};

bool LogWindowsGlesProvider() {
  const char* renderer = WindowsGlString(0x1F01);
  const char* version = WindowsGlString(0x1F02);
  const bool angle =
      renderer != nullptr && std::strstr(renderer, "ANGLE") != nullptr;
  g_vmware_gl.store(
      !angle && renderer != nullptr && std::strncmp(renderer, "SVGA3D", 6) == 0,
      std::memory_order_relaxed);
  g_driver_gles.store(!angle, std::memory_order_relaxed);
  fprintf(stderr, "  [window] OpenGL ES from %s: %s, %s\n",
          angle ? "ANGLE" : "the graphics driver",
          renderer != nullptr ? renderer : "(no renderer string)",
          version != nullptr ? version : "(no version string)");
  return angle;
}

bool AngleMayTear() {
  return graphics::CachedPresentModePolicy() ==
             graphics::PresentModePolicy::kHostDefault ||
         UnthrottledPresentationRequested();
}

void TellAngleWhetherFramesMayTear() {
  static void* const kernel32 = __w32_pe_open("kernel32.dll");
  const auto set_variable =
      reinterpret_cast<int32_t(__attribute__((ms_abi)) *)(const char*, const char*)>(
          kernel32 != nullptr ? __w32_pe_symbol(kernel32, "SetEnvironmentVariableA")
                              : nullptr);
  if (set_variable == nullptr ||
      set_variable("BLOX7_ANGLE_TEARING", AngleMayTear() ? "1" : "0") == 0) {
    fprintf(stderr, "  [window] cannot tell ANGLE whether frames may tear\n");
  }
}

bool g_angle_report = false;

void LogAngleReport(const char* when) {
  char report[512] = {};
  if (g_angle_report && blox7_angle_report(report, sizeof report) != 0) {
    fprintf(stderr, "  [window] ANGLE %s: %s\n", when, report);
  }
}

void LogAngleBuild() {
  char build[64] = {};
  if (blox7_angle_build(g_state.sdl_window, build, sizeof build) == 0) {
    fprintf(stderr, "  [window] cannot tell which libGLESv2.dll build ANGLE runs\n");
    return;
  }
  fprintf(stderr, "  [window] ANGLE build %s\n", build);
  g_angle_report = true;
  LogAngleReport("at start");
}

void EnableAngleShaderCache() {
  if (IsDisabledEnv("BLOX7_ANGLE_SHADER_CACHE")) {
    return;
  }
  const blox7::runtime::ProcessEnvironment environment;
  const std::string dir =
      (blox7::runtime::RuntimePaths::FromEnvironment(environment).cache_root() /
       (WindowsAngleFastPresent() ? "angle" : "angle-copy"))
          .string();
  if (blox7_angle_blob_cache(dir.c_str())) {
    fprintf(stderr, "  [window] ANGLE keeps compiled shaders in %s\n",
            dir.c_str());
  }
}

void EnableGlProgramCache() {
  const blox7::runtime::ProcessEnvironment environment;
  const std::string dir =
      (blox7::runtime::RuntimePaths::FromEnvironment(environment).cache_root() /
       "gl")
          .string();
  if (blox7_gl_program_cache(dir.c_str())) {
    fprintf(stderr, "  [window] linked shader programs are kept in %s\n",
            dir.c_str());
  }
}

bool ConfigureGraphicsBackendBeforeSDL() {
  WarnAboutUnknownWindowsAngleSettings();
  if (WindowsAngleForced()) {
    if (!WindowsAngleReady()) {
      if (g_auto_angle_retry_attempted) {
        SDL_SetError("ANGLE could not be loaded from the runtime's bin folder");
      } else {
        SDL_SetError(
            "BLOX7_ANGLE=%s needs libEGL.dll, libGLESv2.dll and "
            "d3dcompiler_47.dll in the runtime's bin folder",
            WindowsAngleMode());
      }
      fprintf(stderr, "  [window] %s\n", SDL_GetError());
      return false;
    }
    SDL_SetHintWithPriority(SDL_HINT_VIDEO_FORCE_EGL, "1", SDL_HINT_OVERRIDE);
    SDL_SetHintWithPriority(SDL_HINT_OPENGL_ES_DRIVER, "1", SDL_HINT_OVERRIDE);
    SDL_SetHintWithPriority(SDL_HINT_OPENGL_LIBRARY,
                            WindowsBinFile("libGLESv2.dll").c_str(),
                            SDL_HINT_OVERRIDE);
    SDL_SetHintWithPriority(SDL_HINT_EGL_LIBRARY,
                            WindowsBinFile("libEGL.dll").c_str(),
                            SDL_HINT_OVERRIDE);
    SDL_SetHintWithPriority(SDL_HINT_VIDEO_WIN_D3DCOMPILER,
                            WindowsBinFile("d3dcompiler_47.dll").c_str(),
                            SDL_HINT_OVERRIDE);
  }
  if (!WindowsAngleOff() && WindowsAngleBundled()) {
    SDL_SetHintWithPriority(SDL_HINT_VIDEO_EGL_ALLOW_GETDISPLAY_FALLBACK, "0",
                            SDL_HINT_OVERRIDE);
  }

  if (WindowTraceEnabled()) {
    fprintf(stderr, "  [window] graphics backend=%s\n",
            GetEnvNonEmpty("BLOX7_GRAPHICS_BACKEND")
                ? GetEnvNonEmpty("BLOX7_GRAPHICS_BACKEND")
                : "system");
  }
  return true;
}

bool ConfigureGraphicsBackendAfterSDLInit() {
  if (WindowsAngleForced()) {
    if (!SDL_GL_SetAttribute(SDL_GL_EGL_PLATFORM, EGL_PLATFORM_ANGLE_ANGLE_VAL)) {
      fprintf(stderr, "  [window] cannot select the ANGLE EGL platform: %s\n",
              SDL_GetError());
      return false;
    }
    SDL_EGL_SetAttributeCallbacks(AngleD3D11PlatformAttributes, nullptr,
                                  AngleContextAttributes, nullptr);
    TellAngleWhetherFramesMayTear();
    const char* level = GetEnvNonEmpty("BLOX7_ANGLE_FEATURE_LEVEL");
    int major = 0;
    int minor = 0;
    const bool capped = ParseD3DFeatureLevel(level, &major, &minor);
    fprintf(stderr, "  [window] OpenGL ES through ANGLE (Direct3D 11%s%s%s)\n",
            WindowsAngleWarp() ? ", WARP" : "",
            capped ? ", feature level " : "", capped ? level : "");
  } else if (!WindowsAngleOff() && WindowsAngleBundled()) {
    fprintf(stderr,
            "  [window] ANGLE (Direct3D 11) takes over if the graphics driver "
            "has no OpenGL ES 3.0\n");
  }
  return true;
}

void KeepOpenGlFullscreenComposited(SDL_Window* window) {
  if (SDL_GetHintBoolean(SDL_HINT_OPENGL_ES_DRIVER, false) ||
      IsDisabledEnv("BLOX7_GL_COMPOSITED_FULLSCREEN")) {
    return;
  }
  void* hwnd =
      SDL_GetPointerProperty(SDL_GetWindowProperties(window),
                             SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
  if (::blox7::win32::KeepFullscreenComposited(hwnd)) {
    fprintf(stderr,
            "  [window] fullscreen stays composited, the OpenGL window is one "
            "row taller than the display\n");
  }
}

void ShowWindowAccordingToStartupMode() {
  fprintf(stderr, "  [window] hidden until first Roblox frame\n");
}

void* QueryNativeWindowHandle() {
  SDL_PropertiesID props = SDL_GetWindowProperties(g_state.sdl_window);
  void* hwnd = SDL_GetPointerProperty(
      props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
  if (hwnd != nullptr) {
    return hwnd;
  }

  return g_state.direct_vulkan ? g_state.sdl_window : nullptr;
}

float QueryWindowDpiScale() {
  if (g_state.sdl_window == nullptr) {
    return 1.0f;
  }
  return platform::RobloxUiScale(g_state.sdl_window);
}

void ResolveNativeWindowHandle() {
  g_state.native_window = QueryNativeWindowHandle();
  if (g_state.native_window == nullptr) {
    fprintf(stderr, "  [window] WARNING: no native window found\n");
    return;
  }
  fprintf(stderr, "  [window] native window=%p\n", g_state.native_window);
}

std::atomic<uint64_t> g_refresh_period_ns{0};

double WindowRefreshHz() {
  SDL_Window* window = g_state.sdl_window;
  if (window == nullptr) {
    return 0.0;
  }
  const SDL_WindowFlags state =
      SDL_GetWindowFlags(window) &
      (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN);
  const SDL_DisplayMode* mode = state == SDL_WINDOW_FULLSCREEN
                                    ? SDL_GetWindowFullscreenMode(window)
                                    : nullptr;
  if (mode == nullptr) {
    const SDL_DisplayID display = SDL_GetDisplayForWindow(window);
    mode = display != 0 ? SDL_GetCurrentDisplayMode(display) : nullptr;
  }
  return mode != nullptr && mode->refresh_rate >= 1.0f ? mode->refresh_rate
                                                       : 0.0;
}

void NoteRefreshRate() {
  const double hz = WindowRefreshHz();
  const uint64_t period_ns = hz > 0.0 ? static_cast<uint64_t>(1e9 / hz) : 0;
  const uint64_t before =
      g_refresh_period_ns.exchange(period_ns, std::memory_order_relaxed);
  const SDL_DisplayID primary = SDL_GetPrimaryDisplay();
  const SDL_DisplayMode* primary_mode =
      primary != 0 ? SDL_GetCurrentDisplayMode(primary) : nullptr;
  __w32_perf_refresh(
      period_ns, primary_mode != nullptr && primary_mode->refresh_rate >= 1.0f
                     ? static_cast<uint64_t>(1e9 / primary_mode->refresh_rate)
                     : 0);
  if (before != 0 && before != period_ns) {
    std::fprintf(stderr, "  [window] refresh rate now %.2f Hz\n", hz);
  }
}

void NoteDesktopComposition(uint64_t now_ns);

bool ActivateWindowEventLifecycles() {
  g_state.display_refresh =
      platform::QuerySdlDisplayRefreshCapabilities(g_state.sdl_window);
  if (g_state.display_refresh.valid()) {
    fprintf(stderr, "  [window] display refresh current=%.3f Hz modes=%zu\n",
            g_state.display_refresh.current_hz,
            g_state.display_refresh.supported_hz.size());
  } else {
    fprintf(stderr, "  [window] display refresh unavailable\n");
  }
  NoteRefreshRate();
  NoteDesktopComposition(SDL_GetTicksNS());
  int pixel_width = 0;
  int pixel_height = 0;
  SDL_GetWindowSizeInPixels(g_state.sdl_window, &pixel_width, &pixel_height);
  if (pixel_width <= 0 || pixel_height <= 0 ||
      g_state.native_window == nullptr) {
    fprintf(stderr,
            "  [window] cannot activate typed surface lifecycle "
            "(native=%p pixels=%dx%d)\n",
            g_state.native_window, pixel_width, pixel_height);
    return false;
  }
  const Status surface_status = g_window_surface_lifecycle.Activate(
      reinterpret_cast<uintptr_t>(g_state.native_window),
      static_cast<uint32_t>(pixel_width), static_cast<uint32_t>(pixel_height),
      QueryWindowDpiScale());
  if (!surface_status.ok()) {
    fprintf(stderr, "  [window] typed surface lifecycle failed: %s\n",
            surface_status.message().c_str());
    return false;
  }
  if (!g_platform_event_observer.Activate()) {
    fprintf(stderr, "  [window] platform event observer is already active\n");
    g_window_surface_lifecycle.Deactivate();
    return false;
  }
  g_state.width = pixel_width;
  g_state.height = pixel_height;
  g_pre_text_input_pump_gate.Activate();
  g_text_input_backend =
      std::make_unique<SdlTextInputBackend>(g_state.sdl_window);
  g_text_input_owner =
      std::make_unique<WindowTextInputOwner>(g_text_input_backend.get());
  g_pointer_capture_backend =
      std::make_unique<SdlPointerCaptureBackend>(g_state.sdl_window);
  g_pointer_capture_owner = std::make_unique<WindowPointerCaptureOwner>(
      g_pointer_capture_backend.get());
  fprintf(stderr,
          "  [input] SDL event pump target=%llu Hz raw-motion, no smoothing\n",
          static_cast<unsigned long long>(kProductionInputPumpHz));
  return true;
}

std::filesystem::path AngleFallbackFile() {
  const blox7::runtime::ProcessEnvironment environment;
  return blox7::runtime::RuntimePaths::FromEnvironment(environment)
             .state_root() /
         "angle-fallback";
}

std::string PickedGpu() {
  const char* picked = GetEnvNonEmpty("BLOX7_VULKAN_DEVICE");
  return picked != nullptr ? picked : "";
}

void StartOnRememberedAngle() {
  static bool checked = false;
  if (checked || !StringEquals(WindowsAngleMode(), "auto") ||
      StringEquals(GetEnvNonEmpty("BLOX7_GRAPHICS_BACKEND"), "direct-vulkan")) {
    return;
  }
  checked = true;
  std::ifstream file(AngleFallbackFile());
  std::string picked;
  std::string renderer;
  if (!std::getline(file, picked) || !std::getline(file, renderer) ||
      picked != PickedGpu() || renderer.empty() || !WindowsAngleReady()) {
    return;
  }
  g_remembered_angle = renderer;
  g_auto_angle_retry_attempted = true;
  fprintf(stderr,
          "  [window] the graphics driver had no OpenGL ES 3.0 last time, "
          "starting on ANGLE\n");
}

void RememberAngleFallback() {
  const char* renderer = WindowsGlString(0x1F01);
  const std::string drawn = renderer != nullptr ? renderer : "";
  const std::filesystem::path file = AngleFallbackFile();
  std::error_code ignored;
  if (!g_remembered_angle.empty()) {
    if (drawn != g_remembered_angle) {
      std::filesystem::remove(file, ignored);
      fprintf(stderr,
              "  [window] ANGLE draws on another GPU or driver than last "
              "time, the next start tries the graphics driver first\n");
    }
    return;
  }
  if (!StringEquals(WindowsAngleMode(), "auto") || drawn.empty()) {
    return;
  }
  const std::filesystem::path temporary =
      file.string() + "." + std::to_string(getpid());
  {
    std::ofstream out(temporary, std::ios::trunc);
    out << PickedGpu() << '\n' << drawn << '\n';
  }
  std::filesystem::rename(temporary, file, ignored);
  if (ignored) {
    std::filesystem::remove(temporary, ignored);
  }
}

bool RetryOnTheDriverAfterAngle(int width, int height, const char* title,
                                const char* failed_step, bool* retried_ok) {
  std::error_code ignored;
  std::filesystem::remove(AngleFallbackFile(), ignored);
  g_remembered_angle.clear();
  g_auto_angle_retry_attempted = false;
  SDL_QuitSubSystem(SDL_INIT_VIDEO);
  if (SDL_WasInit(SDL_INIT_VIDEO) != 0) {
    fprintf(stderr,
            "  [window] no retry on the graphics driver (SDL video is still "
            "in use)\n");
    return false;
  }
  for (const char* hint : {SDL_HINT_VIDEO_FORCE_EGL, SDL_HINT_OPENGL_ES_DRIVER,
                           SDL_HINT_OPENGL_LIBRARY, SDL_HINT_EGL_LIBRARY,
                           SDL_HINT_VIDEO_WIN_D3DCOMPILER}) {
    SDL_ResetHint(hint);
  }
  g_angle_failed_first = true;
  fprintf(stderr,
          "  [window] %s failed on ANGLE; retrying the graphics driver's "
          "OpenGL ES\n",
          failed_step ? failed_step : "OpenGL ES setup");
  *retried_ok = Init(width, height, title);
  return true;
}

bool RetryWithAutoAngleFallback(int width, int height, const char* title,
                                const char* failed_step, bool* retried_ok) {
  if (!g_remembered_angle.empty()) {
    return RetryOnTheDriverAfterAngle(width, height, title, failed_step,
                                      retried_ok);
  }
  if (g_auto_angle_retry_attempted || g_angle_failed_first ||
      WindowsAngleOff() || WindowsAngleForced() || !WindowsAngleBundled()) {
    fprintf(stderr, "  [window] no ANGLE retry (%s)\n",
            g_auto_angle_retry_attempted || g_angle_failed_first
                ? "already retried"
            : WindowsAngleOff()    ? "BLOX7_ANGLE=off"
            : WindowsAngleForced() ? "ANGLE was already in use"
                                   : "ANGLE is not bundled");
    return false;
  }
  SDL_QuitSubSystem(SDL_INIT_VIDEO);
  if (SDL_WasInit(SDL_INIT_VIDEO) != 0) {
    fprintf(stderr, "  [window] no ANGLE retry (SDL video is still in use)\n");
    return false;
  }
  g_auto_angle_retry_attempted = true;
  fprintf(stderr,
          "  [window] %s failed; retrying OpenGL ES through ANGLE "
          "(Direct3D 11)\n",
          failed_step ? failed_step : "OpenGL ES setup");
  *retried_ok = Init(width, height, title);
  return true;
}

Status ConfigureWindowStatePersistence(const std::filesystem::path& path) {
  if (g_state.initialised) {
    return Status::Error(
        StatusCode::kFailedPrecondition,
        "window state persistence must be configured before Init");
  }
  if (!path.is_absolute()) {
    return Status::Error(StatusCode::kInvalidArgument,
                         "window state path must be absolute");
  }
  g_window_state_path = path.lexically_normal();
  return Status::Ok();
}

static void NoteAngleCannotDraw() {
  if ((!WindowsAngleForced() && !g_angle_failed_first) || g_gpu_lacks_gles3) {
    return;
  }
  g_gpu_lacks_gles3 = true;
  fprintf(stderr, "  %s\n", graphics::kNoGles3Line);
}

bool Init(int width, int height, const char* title) {
  if (g_state.initialised) {
    return true;
  }
  const int requested_width = width;
  const int requested_height = height;

  const Status metadata_status = platform::ConfigureSdlApplicationMetadata();
  if (!metadata_status.ok()) {
    std::fprintf(stderr, "  [window] SDL application metadata failed: %s\n",
                 metadata_status.message().c_str());
    return false;
  }

  SDL_SetHint(SDL_HINT_IME_IMPLEMENTED_UI, "composition");
  // sdl eats the activation click and skips clipping until that button comes back up
  SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
  SDL_SetHint(SDL_HINT_AUTO_UPDATE_JOYSTICKS, "0");
  SDL_SetHint(SDL_HINT_POLL_SENTINEL, "0");

  g_state.state_persistence_active =
      !g_window_state_path.empty() && !WindowStatePersistenceSuppressed();
  g_state.state_persistence_dirty = false;
  g_state.state_persistence_change_ticks_ns = 0;
  g_state.persisted_window = {};
  g_state.persisted_window.width = width;
  g_state.persisted_window.height = height;
  g_state.persisted_window.configured_width = requested_width;
  g_state.persisted_window.configured_height = requested_height;
  g_state.persisted_window.has_configured_size = true;
  g_state.restored_fullscreen_sync_pending = false;
  if (g_state.state_persistence_active) {
    const WindowStateLoadResult restored = LoadWindowState(g_window_state_path);
    if (!restored) {
      std::fprintf(stderr, "  [window-state] restore ignored: %s\n",
                   restored.status.message().c_str());
    } else if (restored.found) {
      g_state.persisted_window = ReconcileConfiguredSize(
          restored.state, requested_width, requested_height);
      width = g_state.persisted_window.width;
      height = g_state.persisted_window.height;
      if (RestoredSizeApplies(restored.state, requested_width,
                              requested_height)) {
        std::fprintf(stderr,
                     "  [window-state] restored logical=%dx%d fullscreen=%d "
                     "maximized=%d position=%s\n",
                     width, height, restored.state.fullscreen ? 1 : 0,
                     restored.state.maximized ? 1 : 0,
                     restored.state.has_position ? "saved" : "compositor");
      } else {
        std::fprintf(stderr,
                     "  [window-state] configured logical=%dx%d replaces "
                     "saved=%dx%d maximized=%d, starts fullscreen=%d "
                     "maximized=0 position=%s\n",
                     width, height, restored.state.width,
                     restored.state.height,
                     restored.state.maximized ? 1 : 0,
                     restored.state.fullscreen ? 1 : 0,
                     restored.state.has_position ? "saved" : "compositor");
      }
      g_state.restored_fullscreen_sync_pending = true;
    }
  }
  g_state.width = width;
  g_state.height = height;
  g_state.fullscreen_readiness_requested = false;
  g_state.fullscreen_readiness_return_requested = false;
  g_state.fullscreen_readiness_present_baseline = 0;
  g_fullscreen_request_gate.Reset();
  g_fullscreen_menu_request_gate.Reset();
  g_real_swap_count.store(0, std::memory_order_relaxed);

  if (StringEquals(GetEnvNonEmpty("BLOX7_GRAPHICS_BACKEND"), "direct3d9")) {
    if (!SDL_Init(SDL_INIT_VIDEO)) {
      fprintf(stderr, "  [window] SDL_Init failed: %s\n", SDL_GetError());
      return false;
    }
    const WindowStartupPresentationPlan presentation =
        RestoredWindowPresentationPlan();
    SDL_WindowFlags window_flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN;
    if (presentation.fullscreen_at_creation) {
      window_flags |= SDL_WINDOW_FULLSCREEN;
    }
    SDL_SetHint(SDL_HINT_WINDOWS_ERASE_BACKGROUND_MODE, "0");
    g_state.sdl_window = SDL_CreateWindow(title ? title : "Roblox",
                                          width, height, window_flags);
    if (g_state.sdl_window == nullptr) {
      fprintf(stderr, "  [window] SDL Direct3D 9 window failed: %s\n",
              SDL_GetError());
      SDL_QuitSubSystem(SDL_INIT_VIDEO);
      return false;
    }
    ApplyWindowIcon(g_state.sdl_window);
    ApplyMinimumWindowSize(g_state.sdl_window);
    ApplyRestoredWindowPosition();
    KeepWindowFrameOnDisplay();
    ApplyRestoredWindowMaximization(g_state.sdl_window, presentation);
    ApplyFullscreenRefreshMode(g_state.sdl_window);
    WatchOwnModeChanges(g_state.sdl_window);
    g_state.direct3d9 = true;
    g_state.initialised = true;
    g_direct3d9_closing.store(false, std::memory_order_release);
    ResolveNativeWindowHandle();
    RedrawWholeClientOnResize(g_state.sdl_window);
    ShowWindowAccordingToStartupMode();
    fprintf(stderr, "  [window] SDL3 Direct3D 9 window created (%dx%d)\n",
            width, height);
    if (g_state.native_window == nullptr || !g_present_lifecycle.Activate() ||
        !g_present_progress_gate.Activate() ||
        !ActivateWindowEventLifecycles()) {
      fprintf(stderr,
              "  [window] the Direct3D 9 window can't take frames (native=%p)\n",
              g_state.native_window);
      g_present_progress_gate.Deactivate();
      g_present_lifecycle.Deactivate();
      SDL_DestroyWindow(g_state.sdl_window);
      g_state.sdl_window = nullptr;
      SDL_QuitSubSystem(SDL_INIT_VIDEO);
      g_state.native_window = nullptr;
      g_state.direct3d9 = false;
      g_state.initialised = false;
      return false;
    }
    return true;
  }

  StartOnRememberedAngle();
  if (!ConfigureGraphicsBackendBeforeSDL()) {
    return false;
  }

  if (StringEquals(GetEnvNonEmpty("BLOX7_GRAPHICS_BACKEND"),
                   "direct-vulkan")) {
    if (!SDL_Init(SDL_INIT_VIDEO)) {
      fprintf(stderr, "  [window] SDL_Init failed: %s\n", SDL_GetError());
      return false;
    }
    const WindowStartupPresentationPlan presentation =
        RestoredWindowPresentationPlan();
    SDL_WindowFlags window_flags = SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE;
    if (presentation.fullscreen_at_creation) {
      window_flags |= SDL_WINDOW_FULLSCREEN;
    }
    window_flags |= SDL_WINDOW_HIDDEN;
    SDL_SetHint(SDL_HINT_WINDOWS_ERASE_BACKGROUND_MODE, "0");
    g_state.sdl_window = SDL_CreateWindow(title ? title : "Roblox",
                                          width, height, window_flags);
    if (g_state.sdl_window == nullptr) {
      fprintf(stderr, "  [window] SDL Vulkan window failed: %s\n",
              SDL_GetError());
      SDL_QuitSubSystem(SDL_INIT_VIDEO);
      return false;
    }
    ApplyWindowIcon(g_state.sdl_window);
    ApplyMinimumWindowSize(g_state.sdl_window);
    ApplyRestoredWindowPosition();
    KeepWindowFrameOnDisplay();
    ApplyRestoredWindowMaximization(g_state.sdl_window, presentation);
    ApplyFullscreenRefreshMode(g_state.sdl_window);
    g_state.direct_vulkan = true;
    g_state.initialised = true;
    ResolveNativeWindowHandle();
    if (g_state.native_window == nullptr) {
      g_state.native_window = g_state.sdl_window;
    }
    RedrawWholeClientOnResize(g_state.sdl_window);
    ShowWindowAccordingToStartupMode();
    fprintf(stderr, "  [window] SDL3 direct Vulkan window created (%dx%d)\n",
            width, height);
    if (!g_present_lifecycle.Activate()) {
      fprintf(stderr, "  [window] host present lifecycle is already active\n");
      g_present_lifecycle.Deactivate();
      SDL_DestroyWindow(g_state.sdl_window);
      g_state.sdl_window = nullptr;
      SDL_QuitSubSystem(SDL_INIT_VIDEO);
      g_state.native_window = nullptr;
      g_state.direct_vulkan = false;
      g_state.initialised = false;
      return false;
    }
    if (!g_vulkan_surface_recovery_gate.Activate()) {
      fprintf(stderr,
              "  [window] direct Vulkan surface recovery is already active\n");
      g_vulkan_surface_recovery_gate.Deactivate();
      g_present_lifecycle.Deactivate();
      SDL_DestroyWindow(g_state.sdl_window);
      g_state.sdl_window = nullptr;
      SDL_QuitSubSystem(SDL_INIT_VIDEO);
      g_state.native_window = nullptr;
      g_state.direct_vulkan = false;
      g_state.initialised = false;
      return false;
    }
    if (!g_present_progress_gate.Activate()) {
      fprintf(stderr,
              "  [window] Vulkan present progress gate is already active\n");
      g_present_progress_gate.Deactivate();
      g_vulkan_surface_recovery_gate.Deactivate();
      g_present_lifecycle.Deactivate();
      SDL_DestroyWindow(g_state.sdl_window);
      g_state.sdl_window = nullptr;
      SDL_QuitSubSystem(SDL_INIT_VIDEO);
      g_state.native_window = nullptr;
      g_state.direct_vulkan = false;
      g_state.initialised = false;
      return false;
    }
    if (!ActivateWindowEventLifecycles()) {
      g_present_progress_gate.Deactivate();
      g_vulkan_surface_recovery_gate.Deactivate();
      g_present_lifecycle.Deactivate();
      SDL_DestroyWindow(g_state.sdl_window);
      g_state.sdl_window = nullptr;
      SDL_QuitSubSystem(SDL_INIT_VIDEO);
      g_state.native_window = nullptr;
      g_state.direct_vulkan = false;
      g_state.initialised = false;
      return false;
    }
    return true;
  }

  if (WindowTraceEnabled()) {
    fprintf(stderr, "  [window] Init requested width=%d height=%d title=%s\n",
            width, height, title ? title : "(null)");
  }

  if (!SDL_Init(SDL_INIT_VIDEO)) {
    fprintf(stderr, "  [window] SDL_Init failed: %s\n", SDL_GetError());
    return false;
  }
  if (WindowTraceEnabled()) {
    fprintf(stderr, "  [window] SDL_Init(SDL_INIT_VIDEO) succeeded (video=%s)\n",
            SDL_GetCurrentVideoDriver());
  }

  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
  SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 8);
  SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8);
  SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 8);
  SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 8);
  SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
  SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
  SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);

  if (!ConfigureGraphicsBackendAfterSDLInit()) {
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    return false;
  }

  const WindowStartupPresentationPlan presentation =
      RestoredWindowPresentationPlan();
  SDL_WindowFlags window_flags = SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE;
  if (presentation.fullscreen_at_creation) {
    window_flags |= SDL_WINDOW_FULLSCREEN;
  }
  window_flags |= SDL_WINDOW_HIDDEN;
  if (SelfTestWindow()) {
    window_flags |= SDL_WINDOW_UTILITY | SDL_WINDOW_NOT_FOCUSABLE;
  }

  g_state.sdl_window = SDL_CreateWindow(title ? title : "Roblox",
                                        width, height, window_flags);
  if (!g_state.sdl_window) {
    fprintf(stderr, "  [window] SDL_CreateWindow failed: %s\n", SDL_GetError());
    bool retried_ok = false;
    if (RetryWithAutoAngleFallback(requested_width, requested_height, title,
                                   "SDL_CreateWindow", &retried_ok)) {
      return retried_ok;
    }
    NoteAngleCannotDraw();
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    return false;
  }
  KeepOpenGlFullscreenComposited(g_state.sdl_window);
  ApplyWindowIcon(g_state.sdl_window);
  ApplyMinimumWindowSize(g_state.sdl_window);
  ApplyRestoredWindowPosition();
  KeepWindowFrameOnDisplay();
  ApplyRestoredWindowMaximization(g_state.sdl_window, presentation);
  ApplyFullscreenRefreshMode(g_state.sdl_window);
  fprintf(stderr, "  [window] SDL3 window created (%dx%d)\n", width, height);
  ShowWindowAccordingToStartupMode();

  SDL_GLContext sdl_context = SDL_GL_CreateContext(g_state.sdl_window);
  if (!sdl_context) {
    fprintf(stderr,
            "  [window] OpenGL ES 3.0 context required; "
            "SDL_GL_CreateContext failed: %s\n",
            SDL_GetError());
    SDL_DestroyWindow(g_state.sdl_window);
    g_state.sdl_window = nullptr;
    bool retried_ok = false;
    if (RetryWithAutoAngleFallback(requested_width, requested_height, title,
                                   "SDL_GL_CreateContext", &retried_ok)) {
      return retried_ok;
    }
    NoteAngleCannotDraw();
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    return false;
  }

  if (!SDL_GL_MakeCurrent(g_state.sdl_window, sdl_context)) {
    fprintf(stderr, "  [window] SDL_GL_MakeCurrent failed: %s\n",
            SDL_GetError());
    SDL_GL_DestroyContext(sdl_context);
    SDL_DestroyWindow(g_state.sdl_window);
    g_state.sdl_window = nullptr;
    bool retried_ok = false;
    if (RetryWithAutoAngleFallback(requested_width, requested_height, title,
                                   "SDL_GL_MakeCurrent", &retried_ok)) {
      return retried_ok;
    }
    NoteAngleCannotDraw();
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    return false;
  }
  if (WindowTraceEnabled()) {
    fprintf(stderr, "  [window] SDL_GL_MakeCurrent succeeded (context=%p)\n",
            static_cast<void*>(sdl_context));
  }
  int context_major = 0;
  int context_minor = 0;
  if (LogWindowsGlesProvider()) {
    LogAngleBuild();
    EnableAngleShaderCache();
  } else {
    EnableGlProgramCache();
  }
  const bool context_version_available =
      ReadWindowsGlesVersion(&context_major, &context_minor);
  if (context_version_available) {
    fprintf(stderr, "  [window] OpenGL ES context version=%d.%d\n",
            context_major, context_minor);
  } else {
    fprintf(stderr, "  [window] the context is not OpenGL ES\n");
  }
  const bool roblox_draws_here =
      graphics::RobloxAcceptsGlesVersion(WindowsGlString(0x1F02));
  const bool unsupported_version = !roblox_draws_here;
  bool refuse_context = unsupported_version;
  if (!WindowsAngleForced() && StringEquals(WindowsAngleMode(), "retry-test")) {
    fprintf(stderr,
            "  [window] BLOX7_ANGLE=retry-test: refusing the graphics "
            "driver's context\n");
    refuse_context = true;
  }
  if (refuse_context) {
    if (unsupported_version) {
      fprintf(stderr,
              "  [window] refusing unsupported OpenGL ES context; version "
              "3.0 or newer is required\n");
    }
    SDL_GL_MakeCurrent(g_state.sdl_window, nullptr);
    SDL_GL_DestroyContext(sdl_context);
    SDL_DestroyWindow(g_state.sdl_window);
    g_state.sdl_window = nullptr;
    bool retried_ok = false;
    if (RetryWithAutoAngleFallback(requested_width, requested_height, title,
                                   "OpenGL ES version check", &retried_ok)) {
      return retried_ok;
    }
    NoteAngleCannotDraw();
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    return false;
  }

  static int win32_egl_display, win32_egl_config;
  g_state.egl_display = &win32_egl_display;
  g_state.egl_config = &win32_egl_config;
  g_state.egl_surface = static_cast<EGLSurface>(g_state.sdl_window);
  g_state.egl_context = static_cast<EGLContext>(sdl_context);

  fprintf(stderr, "  [window] EGL context and surface initialized via SDL3\n");
  if (WindowTraceEnabled()) {
    fprintf(
        stderr,
        "  [window] EGL handles display=%p config=%p surface=%p context=%p\n",
        g_state.egl_display, g_state.egl_config, g_state.egl_surface,
        g_state.egl_context);
  }

  if (graphics::CachedPresentModePolicy() !=
          graphics::PresentModePolicy::kHostDefault && !SetSwapInterval(1)) {
    SDL_GL_DestroyContext(sdl_context);
    SDL_DestroyWindow(g_state.sdl_window);
    g_state.sdl_window = nullptr;
    g_state.egl_display = nullptr;
    g_state.egl_config = nullptr;
    g_state.egl_surface = nullptr;
    g_state.egl_context = nullptr;
    bool retried_ok = false;
    if (RetryWithAutoAngleFallback(requested_width, requested_height, title,
                                   "SDL_GL_SetSwapInterval", &retried_ok)) {
      return retried_ok;
    }
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    return false;
  }
  if (g_auto_angle_retry_attempted) {
    RememberAngleFallback();
  }

  ResolveNativeWindowHandle();

  SDL_GL_MakeCurrent(g_state.sdl_window, nullptr);
  if (WindowTraceEnabled()) {
    fprintf(stderr, "  [window] SDL_GL_MakeCurrent(nullptr) on main thread\n");
  }

  g_state.initialised = true;
  if (!g_present_lifecycle.Activate()) {
    fprintf(stderr, "  [window] host present lifecycle is already active\n");
    Shutdown();
    return false;
  }
  if (!g_present_progress_gate.Activate()) {
    fprintf(stderr, "  [window] present progress gate is already active\n");
    Shutdown();
    return false;
  }
  if (!ActivateWindowEventLifecycles()) {
    Shutdown();
    return false;
  }
  fprintf(stderr,
          "  [window] window initialisation complete (context NOT yet "
          "current, call MakeCurrentOnThread from engine thread)\n");
  return true;
}

bool MakeCurrentOnThread() {
  if (!g_state.initialised || !g_state.egl_context) {
    if (WindowTraceEnabled()) {
      fprintf(stderr,
              "  [window] MakeCurrentOnThread skipped (initialised=%d "
              "context=%p)\n",
              g_state.initialised ? 1 : 0, g_state.egl_context);
    }
    return false;
  }
  if (!SDL_GL_MakeCurrent(g_state.sdl_window,
                          static_cast<SDL_GLContext>(g_state.egl_context))) {
    fprintf(stderr, "  [window] MakeCurrentOnThread failed: %s\n",
            SDL_GetError());
    return false;
  }
  fprintf(stderr, "  [window] EGL context now current on engine thread\n");
  return true;
}

bool ReleaseCurrentOnThread() {
  if (!g_state.initialised || !g_state.sdl_window) {
    return false;
  }
  if (g_state.egl_context == nullptr) {
    return true;
  }
  if (!SDL_GL_MakeCurrent(g_state.sdl_window, nullptr)) {
    fprintf(stderr, "  [window] ReleaseCurrentOnThread failed: %s\n",
            SDL_GetError());
    return false;
  }
  if (WindowTraceEnabled()) {
    fprintf(stderr, "  [window] EGL context released on current thread\n");
  }
  return true;
}

bool HasPresentedFrame() { return g_real_swap_count.load() > 0; }

void RecordFirstPresentTime(int present_count) {
  if (present_count != 1) {
    return;
  }
  g_first_present_ticks_ns.store(SDL_GetTicksNS(), std::memory_order_release);
}
int GetWidth() { return g_state.width; }
int GetHeight() { return g_state.height; }

void* GetEGLDisplay() { return g_state.egl_display; }
void* GetEGLSurface() { return g_state.egl_surface; }
void* GetEGLContext() { return g_state.egl_context; }
void* GetEGLConfig() { return g_state.egl_config; }
void* GetNativeWindow() { return g_state.native_window; }
void* GetBackendWindow() { return g_state.sdl_window; }
bool UsesDirectVulkan() { return g_state.direct_vulkan; }
bool UsesDirect3D9() { return g_state.direct3d9; }
void* Direct3D9Window() {
  return g_state.initialised && g_state.direct3d9 ? g_state.native_window
                                                  : nullptr;
}
bool Direct3D9WindowClosing() {
  return g_direct3d9_closing.load(std::memory_order_acquire);
}
void SetDirect3D9QuitHook(Direct3D9QuitHook hook) {
  g_direct3d9_quit_hook.store(hook, std::memory_order_release);
}
void NoteDirect3D9Closing() {
  if (!g_state.direct3d9 ||
      g_direct3d9_closing.exchange(true, std::memory_order_acq_rel)) {
    return;
  }
  if (const Direct3D9QuitHook hook =
          g_direct3d9_quit_hook.load(std::memory_order_acquire)) {
    hook();
  }
  fprintf(stderr, "  [window] the Direct3D 9 window is closing\n");
}
bool PollWindowSurfaceEvent(WindowSurfaceEvent* event) {
  return g_window_surface_lifecycle.Poll(event);
}
WindowSurfaceSnapshot GetWindowSurfaceSnapshot() {
  return g_window_surface_lifecycle.Snapshot();
}

// vmware's own interval 1 blocked every other swap, so wait on dwm instead
struct DesktopCompositorClock {
  int32_t (__attribute__((ms_abi)) * is_composition_enabled)(int32_t*) = nullptr;
  int32_t (__attribute__((ms_abi)) * flush)() = nullptr;

  DesktopCompositorClock() {
    void* dwmapi = __w32_pe_open("dwmapi.dll");
    if (dwmapi != nullptr) {
      is_composition_enabled = reinterpret_cast<decltype(is_composition_enabled)>(
          __w32_pe_symbol(dwmapi, "DwmIsCompositionEnabled"));
      flush = reinterpret_cast<decltype(flush)>(__w32_pe_symbol(dwmapi, "DwmFlush"));
    }
  }
  bool Composited() const {
    int32_t enabled = 0;
    return is_composition_enabled != nullptr && flush != nullptr &&
           is_composition_enabled(&enabled) >= 0 && enabled != 0;
  }
};

const DesktopCompositorClock& CompositorClock() {
  static const DesktopCompositorClock clock;
  return clock;
}

bool WindowsBefore8() {
  static const bool before = [] {
    const volatile uint32_t* version =
        reinterpret_cast<const volatile uint32_t*>(0x7FFE026C);
    return version[0] < 6 || (version[0] == 6 && version[1] < 2);
  }();
  return before;
}

bool WindowsBeforeVista() {
  return *reinterpret_cast<const volatile uint32_t*>(0x7FFE026C) < 6;
}

bool DriverPacing() {
  return !WindowsBefore8() && !g_vmware_gl.load(std::memory_order_relaxed);
}

std::atomic<bool> g_compositor_paced{false};
enum { kPacingFixed, kPacingDriver, kPacingCompositor };
std::atomic<int> g_pacing{kPacingFixed};
std::atomic<uint64_t> g_paced_period_ns{0};
std::atomic<int> g_requested_interval{-1};
std::atomic<int> g_timer_interval{0};
std::atomic<bool> g_driver_vsync{false};
int g_composited_seen = -1;
uint64_t g_composition_check_ns = 0;
std::atomic<uint64_t> g_timer_next_ns{0};
std::atomic<bool> g_present_window_hidden{false};
std::atomic<uint64_t> g_flush_failed_ns{0};

bool ApplySwapInterval(int interval, bool paced) {
  const bool timed =
      interval >= 1 && !paced && g_vmware_gl.load(std::memory_order_relaxed);
  if (!SDL_GL_SetSwapInterval(paced || timed ? 0 : interval)) {
    return false;
  }
  g_driver_vsync.store(interval >= 1 && !paced && !timed, std::memory_order_relaxed);
  static std::atomic<bool> told_paced{false};
  if (paced && !g_compositor_paced.exchange(true, std::memory_order_relaxed) &&
      !told_paced.exchange(true, std::memory_order_relaxed)) {
    std::fprintf(stderr, "  [window] swap interval 1 paced by the desktop compositor\n");
  } else if (!paced) {
    g_compositor_paced.store(false, std::memory_order_relaxed);
  }
  if (timed &&
      g_timer_interval.exchange(interval, std::memory_order_relaxed) == 0) {
    std::fprintf(stderr,
                 "  [window] swap interval %d paced by Blox7, VMware's OpenGL "
                 "driver times it with a clock that overflows\n",
                 interval);
  } else if (!timed) {
    g_timer_interval.store(0, std::memory_order_relaxed);
  }
  return true;
}

constexpr int kHoldWindow = 1;
constexpr int kHoldVsync = 2;
constexpr int kHoldOldDesktop = 4;

void HoldPriorityWhileVsyncSpins() {
  __w32_present_priority_hold(
      kHoldVsync, g_driver_vsync.load(std::memory_order_relaxed) &&
                      g_pacing.load(std::memory_order_relaxed) == kPacingFixed);
}

void NoteDesktopComposition(uint64_t now_ns) {
  uint64_t failed_ns = g_flush_failed_ns.load(std::memory_order_relaxed);
  if (failed_ns != 0 && now_ns >= failed_ns + 1000000000ULL &&
      g_flush_failed_ns.compare_exchange_strong(failed_ns, 0,
                                                std::memory_order_relaxed)) {
    g_paced_period_ns.store(~uint64_t{0}, std::memory_order_relaxed);
  }
  if (!WindowsBefore8() || now_ns < g_composition_check_ns) {
    return;
  }
  g_composition_check_ns = now_ns + 500000000;
  const int composited = CompositorClock().Composited() ? 1 : 0;
  if (composited == g_composited_seen) {
    return;
  }
  const bool changed = g_composited_seen >= 0;
  g_composited_seen = composited;
  __w32_present_priority_hold(kHoldOldDesktop, composited == 0);
  if (changed) {
    g_paced_period_ns.store(~uint64_t{0}, std::memory_order_relaxed);
  }
}

bool SetWindowsSwapInterval(int interval, bool driver) {
  return ApplySwapInterval(interval, interval >= 1 && !driver &&
                                         CompositorClock().Composited());
}

void WatchPacing(int pacing, uint64_t now_ns) {
  static SwapPacingWatch watch;
  static uint32_t told = 0;
  const SwapPacingWatch::Verdict verdict = watch.Observe(
      pacing == kPacingDriver ? SwapPacing::kDriver : SwapPacing::kCompositor,
      g_refresh_period_ns.load(std::memory_order_relaxed), now_ns);
  if (verdict == SwapPacingWatch::Verdict::kToCompositor &&
      ApplySwapInterval(1, true)) {
    g_pacing.store(kPacingCompositor, std::memory_order_relaxed);
    if (told < 16) {
      ++told;
      std::fprintf(stderr,
                   "  [window] frames come %.2f ms apart at the %.2f Hz refresh rate "
                   "on the driver's vsync, the desktop compositor paces them now\n",
                   static_cast<double>(watch.mean_interval_ns()) / 1e6,
                   1e9 / static_cast<double>(watch.period_ns()));
    }
  } else if (verdict == SwapPacingWatch::Verdict::kToDriver &&
             ApplySwapInterval(1, false)) {
    g_pacing.store(kPacingDriver, std::memory_order_relaxed);
    if (told < 16) {
      ++told;
      std::fprintf(stderr,
                   "  [window] %u of %u frames missed the desktop compositor, the "
                   "driver's vsync paces them now\n",
                   watch.missed_frames(), watch.watched_frames());
    }
  }
}

void WaitForSwapTimer(bool hidden) {
  constexpr uint64_t kSixtyHzNs = 16666667;
  const int interval = g_timer_interval.load(std::memory_order_relaxed);
  if (interval <= 0 && !hidden) {
    return;
  }
  const uint64_t refresh_ns = g_refresh_period_ns.load(std::memory_order_relaxed);
  const uint64_t period =
      hidden ? kSixtyHzNs
             : static_cast<uint64_t>(interval) * (refresh_ns != 0 ? refresh_ns : kSixtyHzNs);
  const uint64_t next = g_timer_next_ns.load(std::memory_order_relaxed);
  const uint64_t now = SDL_GetTicksNS();
  if (next > now && next - now <= 2 * period) {
    __w32_present_pacing(1);
    SDL_DelayNS(next - now);
    __w32_present_pacing(0);
    g_timer_next_ns.store(next + period, std::memory_order_relaxed);
  } else {
    g_timer_next_ns.store(now + period, std::memory_order_relaxed);
  }
}

void WaitForCompositor() {
  if (!g_compositor_paced.load(std::memory_order_relaxed)) {
    return;
  }
  __w32_present_pacing(1);
  const int32_t flushed = CompositorClock().flush();
  __w32_present_pacing(0);
  if (flushed < 0) {
    g_compositor_paced.store(false, std::memory_order_relaxed);
    g_pacing.store(kPacingFixed, std::memory_order_relaxed);
    (void)ApplySwapInterval(1, false);
    HoldPriorityWhileVsyncSpins();
    g_flush_failed_ns.store(SDL_GetTicksNS(), std::memory_order_relaxed);
    static uint32_t told = 0;
    if (told < 16) {
      ++told;
      std::fprintf(stderr,
                   "  [window] the desktop compositor did not answer (0x%08x), %s "
                   "paces swaps for now\n",
                   static_cast<uint32_t>(flushed),
                   g_vmware_gl.load(std::memory_order_relaxed) ? "Blox7" : "the driver");
    }
  }
}

void UpdateWindowTextLayer() {
  void* hwnd =
      g_state.sdl_window != nullptr
          ? SDL_GetPointerProperty(SDL_GetWindowProperties(g_state.sdl_window),
                                   SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr)
          : nullptr;
  ::blox7::win32::UpdateTextLayer(hwnd);
  ::blox7::win32::UpdateNoticeLayer(hwnd);
}

std::atomic<void*> g_present_window{nullptr};
std::atomic<uint64_t> g_present_window_ticks_ns{0};
std::atomic<bool> g_present_window_closing{false};

bool WindowHidden(void* hwnd) {
  static void* const user32 = __w32_pe_open("user32.dll");
  static const auto is_iconic =
      reinterpret_cast<int32_t(__attribute__((ms_abi)) *)(void*)>(
          user32 != nullptr ? __w32_pe_symbol(user32, "IsIconic") : nullptr);
  static const auto client_rect =
      reinterpret_cast<int32_t(__attribute__((ms_abi)) *)(void*, int32_t*)>(
          user32 != nullptr ? __w32_pe_symbol(user32, "GetClientRect")
                            : nullptr);
  if (hwnd == nullptr || is_iconic == nullptr || client_rect == nullptr) {
    return false;
  }
  if (is_iconic(hwnd) != 0) {
    return true;
  }
  int32_t client[4] = {};
  return client_rect(hwnd, client) != 0 &&
         (client[2] <= client[0] || client[3] <= client[1]);
}

void PublishPresentWindow(uint64_t now_ns) {
  void* hwnd =
      g_state.sdl_window != nullptr
          ? SDL_GetPointerProperty(SDL_GetWindowProperties(g_state.sdl_window),
                                   SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr)
          : nullptr;
  g_present_window.store(hwnd, std::memory_order_release);
  g_present_window_closing.store(g_state.quit_requested,
                                 std::memory_order_release);
  g_present_window_ticks_ns.store(now_ns, std::memory_order_release);
  g_present_window_hidden.store(WindowHidden(hwnd), std::memory_order_relaxed);
}

bool PresentWindowHidden() {
  void* hwnd = g_present_window.load(std::memory_order_acquire);
  const uint64_t published =
      g_present_window_ticks_ns.load(std::memory_order_acquire);
  if (hwnd == nullptr ||
      (!g_present_window_closing.load(std::memory_order_acquire) &&
       SDL_GetTicksNS() - published >= 1000000000ULL)) {
    return false;
  }
  return WindowHidden(hwnd);
}

bool OnPumpThread() {
  return SDL_GetCurrentThreadID() ==
         g_pump_thread_id.load(std::memory_order_acquire);
}

extern "C" bool blox7_window_holds_presents() {
  return !OnPumpThread() &&
         !g_present_window_closing.load(std::memory_order_acquire) &&
         (g_fullscreen_switching.load(std::memory_order_acquire) ||
          PresentWindowHidden());
}

extern "C" bool blox7_window_hides_presents() {
  return !OnPumpThread() &&
         !g_fullscreen_switching.load(std::memory_order_acquire) &&
         PresentWindowHidden();
}

WindowViewportSnapshot GetWindowViewportSnapshot() {
  WindowViewportSnapshot snapshot;
  if (g_state.sdl_window == nullptr) {
    return snapshot;
  }
  SDL_GetWindowSize(g_state.sdl_window, &snapshot.logical_width,
                    &snapshot.logical_height);
  SDL_GetWindowSizeInPixels(g_state.sdl_window, &snapshot.pixel_width,
                            &snapshot.pixel_height);
  snapshot.dpi_scale = QueryWindowDpiScale();
  return snapshot;
}

platform::DisplayRefreshCapabilities GetDisplayRefreshCapabilities() {
  platform::DisplayRefreshCapabilities caps = g_state.display_refresh;
  if (!UnthrottledPresentationRequested() || !caps.valid()) {
    return caps;
  }
  constexpr float kUnthrottledEngineHz = 240.0f;
  if (caps.current_hz >= kUnthrottledEngineHz) {
    return caps;
  }
  static bool logged = false;
  if (!logged) {
    logged = true;
    std::fprintf(stderr,
                 "  [window] advertising %.2f Hz to engine (display %.2f Hz, "
                 "unthrottled)\n",
                 static_cast<double>(kUnthrottledEngineHz),
                 static_cast<double>(caps.current_hz));
  }
  caps.supported_hz.push_back(kUnthrottledEngineHz);
  return platform::NormalizeDisplayRefreshCapabilities(
      kUnthrottledEngineHz, std::move(caps.supported_hz));
}
bool SetPlatformEventObserver(PlatformEventObserver observer, void* context) {
  return g_platform_event_observer.Register(observer, context);
}
void ClearPlatformEventObserver() { g_platform_event_observer.Clear(); }

bool SetMouseLockQueryCallback(MouseLockQueryCallback callback, void* context) {
  return g_pointer_capture_owner != nullptr &&
         g_pointer_capture_owner->RegisterQuery(callback, context);
}

void ClearMouseLockQueryCallback() {
  if (g_pointer_capture_owner != nullptr) {
    g_pointer_capture_owner->ClearQuery();
  }
}
bool SetPreTextInputPumpCallback(PreTextInputPumpCallback callback,
                                 void* context) {
  return g_pre_text_input_pump_gate.Register(callback, context);
}
void ClearPreTextInputPumpCallback() { g_pre_text_input_pump_gate.Clear(); }
void SetWindowTextInputOwnerEnabled(bool enabled) {
  if (g_text_input_owner != nullptr) {
    g_text_input_owner->SetEnabled(enabled);
  }
}
bool RequestShowTextInput(uint64_t generation, const TextInputArea& area,
                          const TextInputOptions& options) {
  return g_text_input_owner != nullptr &&
         g_text_input_owner->RequestShowTextInput(generation, area, options);
}
bool RequestHideTextInput(uint64_t generation) {
  return g_text_input_owner != nullptr &&
         g_text_input_owner->RequestHideTextInput(generation);
}
void* GetGLProcAddress(const char* name) {
  if (!g_state.initialised || name == nullptr || name[0] == '\0') {
    return nullptr;
  }
  return reinterpret_cast<void*>(SDL_GL_GetProcAddress(name));
}

void ShowSelfTestWindowOffScreen() {
  int right = 0;
  int top = 0;
  int display_count = 0;
  SDL_DisplayID* displays = SDL_GetDisplays(&display_count);
  for (int index = 0; displays != nullptr && index < display_count; ++index) {
    SDL_Rect bounds{};
    if (SDL_GetDisplayBounds(displays[index], &bounds)) {
      right = std::max(right, bounds.x + bounds.w);
      top = std::min(top, bounds.y);
    }
  }
  SDL_free(displays);
  g_state.visible = true;
  g_state.state_persistence_active = false;
  SDL_SetWindowFullscreen(g_state.sdl_window, false);
  SDL_RestoreWindow(g_state.sdl_window);
  if (!SDL_SetWindowPosition(g_state.sdl_window, right + 64, top)) {
    fprintf(stderr, "  [window] self-test window stays hidden, moving it off screen failed: %s\n",
            SDL_GetError());
    return;
  }
  SDL_ShowWindow(g_state.sdl_window);
  int x = 0;
  int y = 0;
  SDL_GetWindowPosition(g_state.sdl_window, &x, &y);
  fprintf(stderr, "  [window] self-test window shown off screen at %d,%d, no taskbar button\n", x, y);
}

void ShowIfHidden() {
  const bool self_test = SelfTestWindow();
  if (!g_state.initialised || !g_state.sdl_window || g_state.visible ||
      (self_test && (g_state.direct_vulkan || !g_driver_gles.load(std::memory_order_relaxed)))) {
    return;
  }
  // ShowWindow from another thread can deadlock on this very frame, the pump does it
  if (SDL_GetCurrentThreadID() != g_pump_thread_id.load(std::memory_order_acquire)) {
    g_show_requested.store(true, std::memory_order_release);
    return;
  }
  if (self_test) {
    ShowSelfTestWindowOffScreen();
    return;
  }
  SDL_ShowWindow(g_state.sdl_window);
  SDL_RaiseWindow(g_state.sdl_window);
  g_state.visible = true;
  fprintf(stderr, "  [window] shown on first Roblox frame\n");
}

void BringToFront() {
  if (SDL_GetCurrentThreadID() != g_pump_thread_id.load(std::memory_order_acquire)) {
    g_front_requested.store(true, std::memory_order_release);
    return;
  }
  if (!g_state.initialised || !g_state.sdl_window || !g_state.visible || SelfTestWindow()) return;
  if (SDL_GetWindowFlags(g_state.sdl_window) & SDL_WINDOW_MINIMIZED) SDL_RestoreWindow(g_state.sdl_window);
  SDL_RaiseWindow(g_state.sdl_window);
  fprintf(stderr, "  [window] brought to the front for a join from the website\n");
}

void CopyToClipboard(const std::string& text) {
  if (text.empty()) return;
  if (SDL_SetClipboardText(text.c_str()))
    fprintf(stderr, "  [window] copied %zu bytes for Roblox\n", text.size());
  else
    fprintf(stderr, "  [window] could not copy for Roblox: %s\n", SDL_GetError());
}

extern "C" bool blox7_window_swap_buffers() { return SwapBuffers(); }

extern "C" bool blox7_window_set_swap_interval(int interval) {
  return SetSwapInterval(interval);
}

extern "C" bool blox7_window_make_current() { return MakeCurrentOnThread(); }

extern "C" bool blox7_window_release_current() {
  return ReleaseCurrentOnThread();
}

extern "C" int blox7_window_width() {
  const auto surface = g_window_surface_lifecycle.Snapshot();
  return surface.generation != 0 ? static_cast<int>(surface.width) : GetWidth();
}

extern "C" int blox7_window_height() {
  const auto surface = g_window_surface_lifecycle.Snapshot();
  return surface.generation != 0 ? static_cast<int>(surface.height) : GetHeight();
}

extern "C" void* blox7_gl_proc_address(const char* name) {
  return GetGLProcAddress(name);
}

double RefreshHz(uint64_t period_ns) {
  if (period_ns != 0) {
    return 1e9 / static_cast<double>(period_ns);
  }
  return SDL_IsMainThread() ? WindowRefreshHz() : 0.0;
}

bool FrameLimitAboveRefreshRate(double hz) {
  const char* vsync = std::getenv("BLOX7_VSYNC");
  if (vsync != nullptr &&
      (std::strcmp(vsync, "on") == 0 || std::strcmp(vsync, "1") == 0)) {
    return false;
  }
  const char* limit = std::getenv("BLOX7_FRAME_RATE_LIMIT");
  if (limit == nullptr || hz <= 0.0) {
    return false;
  }
  double fps = std::strtod(limit, nullptr);
  if (const char* saved = std::getenv("BLOX7_ROBLOX_FRAMERATE_CAP")) {
    fps = std::min(fps, std::strtod(saved, nullptr));
  }
  return fps > hz + 1.0;
}

struct SwapIntervalChoice {
  graphics::PresentModePolicy policy;
  double hz;
  bool composited;
  bool unpaced_host;
  bool mailbox;
  int wanted;
};

SwapIntervalChoice ChooseSwapInterval(int interval) {
  const uint64_t period_ns = g_refresh_period_ns.load(std::memory_order_relaxed);
  g_paced_period_ns.store(period_ns, std::memory_order_relaxed);
  SwapIntervalChoice choice;
  choice.hz = RefreshHz(period_ns);
  choice.composited = CompositorClock().Composited();
  choice.policy = graphics::CachedPresentModePolicy();
  const int requested = graphics::ResolveSwapInterval(choice.policy, interval,
                                                      choice.composited);
  choice.unpaced_host =
      choice.policy == graphics::PresentModePolicy::kHostDefault &&
      interval >= 1 && requested == 0;
  choice.mailbox =
      !WindowsBefore8() && requested >= 1 && choice.composited &&
      (choice.policy == graphics::PresentModePolicy::kMailbox ||
       (choice.policy == graphics::PresentModePolicy::kVsync &&
        FrameLimitAboveRefreshRate(choice.hz)));
  choice.wanted = choice.mailbox ? 0 : std::clamp(requested, 0, 1);
  return choice;
}

bool SetSwapInterval(int interval) {
  if (g_state.egl_display == nullptr || g_state.egl_context == nullptr) {
    return false;
  }
  g_requested_interval.store(interval, std::memory_order_relaxed);
  const SwapIntervalChoice choice = ChooseSwapInterval(interval);
  const auto policy = choice.policy;
  const double hz = choice.hz;
  const bool driver = DriverPacing() && hz > 0.0 && choice.composited;
  const bool unpaced_host = choice.unpaced_host;
  const bool mailbox = choice.mailbox;
  const int wanted = choice.wanted;
  int applied = wanted;
  if (!SetWindowsSwapInterval(applied, driver)) {
    if (applied != 0 || !SetWindowsSwapInterval(1, driver)) {
      std::fprintf(stderr, "  [window] eglSwapInterval(%d) failed\n", applied);
      return false;
    }
    applied = 1;
  }
  const bool watched = applied >= 1 && driver;
  g_pacing.store(watched ? kPacingDriver : kPacingFixed,
                 std::memory_order_relaxed);
  HoldPriorityWhileVsyncSpins();
  static std::atomic<int> logged{-1};
  const int shown = applied * 4 + (watched ? 2 : 0) + (mailbox || unpaced_host ? 1 : 0);
  if (logged.exchange(shown, std::memory_order_relaxed) != shown) {
    std::fprintf(stderr,
                 "  [window] present_mode=%s swap_interval=%d refresh=%.2f Hz%s\n",
                 graphics::PresentModePolicyName(policy), applied, hz,
                 unpaced_host && applied == 0
                     ? " (Roblox asked for its phone vsync; composited, so frames go "
                       "out unthrottled like Roblox on Windows)"
                 : mailbox && applied == 0
                     ? " (composited: the desktop shows the newest frame, like "
                       "Vulkan's mailbox)"
                 : policy == graphics::PresentModePolicy::kMailbox
                     ? " (EGL has no mailbox selection; using FIFO)"
                 : applied != wanted ? " (driver fallback)"
                 : watched           ? " (driver vsync, watched)"
                                     : "");
  }
  return true;
}

int Direct3D9SwapInterval() {
  static std::atomic<int> applied{-1};
  const int before = applied.load(std::memory_order_relaxed);
  if (before >= 0 && g_refresh_period_ns.load(std::memory_order_relaxed) ==
                         g_paced_period_ns.load(std::memory_order_relaxed)) {
    return before;
  }
  const SwapIntervalChoice choice = ChooseSwapInterval(1);
  if (applied.exchange(choice.wanted, std::memory_order_relaxed) !=
      choice.wanted) {
    std::fprintf(stderr,
                 "  [window] present_mode=%s swap_interval=%d refresh=%.2f Hz "
                 "(Direct3D 9)\n",
                 graphics::PresentModePolicyName(choice.policy), choice.wanted,
                 choice.hz);
  }
  return choice.wanted;
}

uint64_t CurrentThreadId() {
  static thread_local uint64_t id = 0;
  if (id == 0) {
    id = SDL_GetCurrentThreadID();
  }
  return id;
}

bool SwapBuffers() {
  auto present_scope = g_present_lifecycle.EnterPresent();
  if (!present_scope) {
    return false;
  }
  if (!g_state.initialised || !g_state.sdl_window) {
    if (WindowTraceEnabled()) {
      fprintf(
          stderr, "  [window] SwapBuffers skipped (initialised=%d window=%p)\n",
          g_state.initialised ? 1 : 0, static_cast<void*>(g_state.sdl_window));
    }
    return false;
  }
  if (g_state.egl_display == nullptr || g_state.egl_surface == nullptr ||
      g_state.egl_context == nullptr) {
    if (WindowTraceEnabled()) {
      fprintf(stderr,
              "  [window] SwapBuffers rejected: real EGL "
              "display/surface/context is unavailable\n");
    }
    return false;
  }

  static const bool stall_log = std::getenv("BLOX7_STALL_LOG") != nullptr;
  const uint64_t period_ns = g_refresh_period_ns.load(std::memory_order_relaxed);
  if (period_ns != g_paced_period_ns.load(std::memory_order_relaxed)) {
    const int requested = g_requested_interval.load(std::memory_order_relaxed);
    if (requested < 0 || !SetSwapInterval(requested)) {
      g_paced_period_ns.store(period_ns, std::memory_order_relaxed);
    }
  }
  FeedGlCapture(g_state.egl_context, g_state.sdl_window);
  const uint64_t stall_start_ns = stall_log ? SDL_GetTicksNS() : 0;
  g_present_progress_gate.NotifyHostPresentBegin();
  if (!SDL_GL_SwapWindow(g_state.sdl_window)) {
    g_present_progress_gate.NotifyHostPresentEnd();
    fprintf(stderr, "  [window] SDL_GL_SwapWindow failed: %s\n",
            SDL_GetError());
    return false;
  }
  const uint64_t stall_swap_ns = stall_log ? SDL_GetTicksNS() : 0;
  const bool hidden = g_present_window_hidden.load(std::memory_order_relaxed);
  WaitForCompositor();
  WaitForSwapTimer(hidden);
  g_present_progress_gate.NotifyHostPresentEnd();
  const int pacing = g_pacing.load(std::memory_order_relaxed);
  if (pacing != kPacingFixed && !hidden) {
    WatchPacing(pacing, SDL_GetTicksNS());
  }
  if (stall_log) {
    static uint64_t last_ns = 0;
    const uint64_t now_ns = SDL_GetTicksNS();
    const uint64_t gap_ns = last_ns != 0 ? now_ns - last_ns : 0;
    last_ns = now_ns;
    if (gap_ns > 25000000ULL) {
      std::fprintf(stderr, "  [stall] t=%.3f gap=%.1f ms swap=%.1f ms flush=%.1f ms\n",
                   now_ns / 1e9, gap_ns / 1e6,
                   (stall_swap_ns - stall_start_ns) / 1e6,
                   (now_ns - stall_swap_ns) / 1e6);
    }
  }

  const int swap_count =
      g_real_swap_count.fetch_add(1, std::memory_order_relaxed) + 1;
  g_present_progress_gate.NotifyFramePresented(CurrentThreadId());
  RecordFirstPresentTime(swap_count);
  present_scope.NotifyObserver(static_cast<uint64_t>(swap_count));
  ShowIfHidden();
  if (swap_count == 1) {
    fprintf(stderr, "  [window] first Roblox frame presented\n");
  }
  if (WindowTraceEnabled() && (swap_count <= 20 || swap_count % 60 == 0)) {
    fprintf(stderr,
            "  [window] SwapBuffers #%d window=%p surface=%p context=%p\n",
            swap_count, static_cast<void*>(g_state.sdl_window),
            g_state.egl_surface, g_state.egl_context);
  }
  return true;
}

void NoteVulkanPresent() {
  auto present_scope = g_present_lifecycle.EnterPresent();
  if (!present_scope) {
    return;
  }
  if (!g_state.initialised || !g_state.direct_vulkan ||
      g_state.sdl_window == nullptr) {
    return;
  }
  g_vulkan_surface_recovery_gate.NotifyPresent();
  const int present_count =
      g_real_swap_count.fetch_add(1, std::memory_order_relaxed) + 1;
  g_present_progress_gate.NotifyFramePresented(CurrentThreadId());
  RecordFirstPresentTime(present_count);
  present_scope.NotifyObserver(static_cast<uint64_t>(present_count));
  ShowIfHidden();
  if (present_count == 1) {
    fprintf(stderr, "  [window] first Roblox Vulkan frame presented\n");
  }
  if (WindowTraceEnabled() &&
      (present_count <= 20 || present_count % 60 == 0)) {
    fprintf(stderr, "  [window] vkQueuePresentKHR #%d window=%p\n",
            present_count, static_cast<void*>(g_state.sdl_window));
  }
}

void NoteDirect3D9Present() {
  auto present_scope = g_present_lifecycle.EnterPresent();
  if (!present_scope) {
    return;
  }
  if (!g_state.initialised || !g_state.direct3d9 ||
      g_state.sdl_window == nullptr) {
    return;
  }
  const int present_count =
      g_real_swap_count.fetch_add(1, std::memory_order_relaxed) + 1;
  g_present_progress_gate.NotifyFramePresented(CurrentThreadId());
  RecordFirstPresentTime(present_count);
  present_scope.NotifyObserver(static_cast<uint64_t>(present_count));
  ShowIfHidden();
  if (present_count == 1) {
    fprintf(stderr, "  [window] first Roblox Direct3D 9 frame presented\n");
  }
  if (WindowTraceEnabled() &&
      (present_count <= 20 || present_count % 60 == 0)) {
    fprintf(stderr, "  [window] Direct3D 9 present #%d window=%p\n",
            present_count, static_cast<void*>(g_state.sdl_window));
  }
}

bool Direct3D9ModeChangedLately() {
  const uint64_t changed = g_mode_change_ns.load(std::memory_order_relaxed);
  return changed != 0 && SDL_GetTicksNS() - changed < kModeChangeSettlesNs;
}

void BeginDirect3D9Present() {
  g_direct3d9_presenting = true;
  g_present_progress_gate.NotifyHostPresentBegin();
  __w32_present_begin();
}

void EndDirect3D9Frame(bool presented) {
  if (g_direct3d9_presenting) {
    g_direct3d9_presenting = false;
    __w32_frame_beat();
    g_present_progress_gate.NotifyHostPresentEnd();
  }
  if (presented) {
    NoteDirect3D9Present();
  } else if (PresentWindowHidden()) {
    WaitForSwapTimer(true);
  }
}

void NoteVulkanSurfaceOutOfDate() {
  g_vulkan_surface_recovery_gate.NotifyOutOfDate();
}

bool SetPresentObserver(PresentObserver observer, void* context) {
  return g_present_lifecycle.Register(observer, context);
}

void ClearPresentObserver() { g_present_lifecycle.Clear(); }

ScopedPresentObserver::~ScopedPresentObserver() { Reset(); }

bool ScopedPresentObserver::Register(PresentObserver observer, void* context) {
  if (registered_ || !SetPresentObserver(observer, context)) {
    return false;
  }
  registered_ = true;
  return true;
}

void ScopedPresentObserver::Reset() {
  if (!registered_) {
    return;
  }
  ClearPresentObserver();
  registered_ = false;
}

extern "C" void* blox7_window_backend_window() { return GetBackendWindow(); }

extern "C" bool blox7_window_uses_direct_vulkan() {
  return UsesDirectVulkan();
}

extern "C" bool blox7_window_uses_direct3d9() { return UsesDirect3D9(); }

extern "C" void blox7_window_note_vulkan_present() { NoteVulkanPresent(); }

extern "C" void blox7_window_note_vulkan_host_present_begin() {
  g_present_progress_gate.NotifyHostPresentBegin();
}

extern "C" void blox7_window_note_vulkan_host_present_end(std::int32_t) {
  g_present_progress_gate.NotifyHostPresentEnd();
}

extern "C" std::uint64_t blox7_window_note_vulkan_call_begin(
    const char* call_name) {
  return g_present_progress_gate.NotifyCallBegin(call_name, CurrentThreadId());
}

extern "C" void blox7_window_note_vulkan_call_end(std::uint64_t token,
                                                     std::int32_t result) {
  g_present_progress_gate.NotifyCallEnd(token, result);
}

extern "C" void blox7_window_note_vulkan_surface_out_of_date() {
  NoteVulkanSurfaceOutOfDate();
}

bool ShouldIgnoreCloseRequest() {
  return IsEnabledEnv("BLOX7_IGNORE_WINDOW_CLOSE");
}

bool FullscreenShortcutEnabled() {
  const char* value = GetEnvNonEmpty("BLOX7_F11_FULLSCREEN");
  return value == nullptr || !StringEquals(value, "0");
}

bool RequestFullscreenState(bool fullscreen, const char* reason) {
  if (g_state.sdl_window == nullptr) {
    return false;
  }
  const bool current_fullscreen =
      (SDL_GetWindowFlags(g_state.sdl_window) & SDL_WINDOW_FULLSCREEN) != 0;
  if (current_fullscreen != fullscreen) {
    CaptureWindowState();
    g_fullscreen_switching.store(true, std::memory_order_release);
    NoteOwnModeChange();
    const bool switched =
        SDL_SetWindowFullscreen(g_state.sdl_window, fullscreen);
    NoteOwnModeChange();
    g_fullscreen_switching.store(false, std::memory_order_release);
    if (!switched) {
      fprintf(stderr, "  [fullscreen] SDL request failed: %s\n",
              SDL_GetError());
      return false;
    }
    fprintf(stderr, "  [fullscreen] %s requested state=%s\n",
            reason != nullptr ? reason : "toggle",
            fullscreen ? "fullscreen" : "windowed");
  }
  MarkWindowStateDirty();
  if (!g_fullscreen_state_sync.Notify(fullscreen)) {
    fprintf(stderr,
            "  [fullscreen] Roblox settings state synchronization failed\n");
    return false;
  }
  return true;
}

bool RequestFullscreenToggle(const char* reason) {
  if (g_state.sdl_window == nullptr) {
    return false;
  }
  const bool fullscreen =
      (SDL_GetWindowFlags(g_state.sdl_window) & SDL_WINDOW_FULLSCREEN) != 0;
  return RequestFullscreenState(!fullscreen, reason);
}

void MaybeApplyAndroidFullscreenRequest() {
  bool fullscreen = false;
  if (!g_fullscreen_request_gate.Take(&fullscreen)) {
    return;
  }
  if (!RequestFullscreenState(fullscreen, "Roblox settings")) {
    fprintf(stderr, "  [fullscreen] rejected Android setWindowFlags request\n");
  }
}

void MaybeApplyRobloxFullscreenMenuRequest(uint64_t now_ns) {
  if (!g_fullscreen_menu_request_gate.Take(now_ns)) {
    return;
  }
  if (!RequestFullscreenToggle("Roblox menu")) {
    fprintf(stderr, "  [fullscreen] rejected Roblox menu toggle request\n");
  }
}

bool HandleFullscreenShortcut(const SDL_Event& event) {
  if (!FullscreenShortcutEnabled() ||
      (event.type != SDL_EVENT_KEY_DOWN && event.type != SDL_EVENT_KEY_UP) ||
      event.key.scancode != SDL_SCANCODE_F11) {
    return false;
  }
  if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) {
    (void)RequestFullscreenToggle("F11");
  }
  return true;
}

void MaybeRequestFullscreenReadiness() {
  static const char* const mode = GetEnvNonEmpty("BLOX7_FULLSCREEN_READINESS");
  const bool single_transition = StringEquals(mode, "1");
  const bool round_trip = StringEquals(mode, "roundtrip");
  if ((!single_transition && !round_trip) || !HasPresentedFrame()) {
    return;
  }
  const int present_count = g_real_swap_count.load(std::memory_order_acquire);
  if (!g_state.fullscreen_readiness_requested) {
    g_state.fullscreen_readiness_requested = true;
    g_state.fullscreen_readiness_present_baseline = present_count;
    if (!RequestFullscreenToggle("readiness")) {
      g_state.quit_requested = true;
    }
    return;
  }
  constexpr int kRoundTripStablePresents = 60;
  const bool currently_fullscreen =
      g_state.sdl_window != nullptr &&
      (SDL_GetWindowFlags(g_state.sdl_window) & SDL_WINDOW_FULLSCREEN) != 0;
  if (!round_trip || g_state.fullscreen_readiness_return_requested ||
      !currently_fullscreen ||
      present_count - g_state.fullscreen_readiness_present_baseline <
          kRoundTripStablePresents) {
    return;
  }
  g_state.fullscreen_readiness_return_requested = true;
  if (!RequestFullscreenToggle("readiness-return")) {
    g_state.quit_requested = true;
  }
}

void MaybeRecoverVulkanSurface(uint64_t now_ns) {
  if (!g_state.direct_vulkan || !g_window_surface_lifecycle.active()) {
    return;
  }
  VulkanSurfaceRecoveryRequest request;
  if (!g_vulkan_surface_recovery_gate.TakeRebindRequest(now_ns, &request)) {
    return;
  }
  const Status recreate_status = g_window_surface_lifecycle.Recreate();
  if (!recreate_status.ok()) {
    fprintf(stderr, "  [vulkan] surface recovery rejected: %s\n",
            recreate_status.message().c_str());
    g_state.quit_requested = true;
    return;
  }
  const WindowSurfaceSnapshot snapshot = g_window_surface_lifecycle.Snapshot();
  fprintf(stderr,
          "  [vulkan] swapchain out of date count=%llu coalesced=%llu; "
          "queued typed surface %s recreation generation=%llu pixels=%ux%u\n",
          static_cast<unsigned long long>(request.observed_error_count),
          static_cast<unsigned long long>(request.coalesced_error_count),
          request.retry ? "retry" : "recovery",
          static_cast<unsigned long long>(snapshot.generation), snapshot.width,
          snapshot.height);
}

struct StallCounters {
  uint64_t ticks_ns = 0;
  uint64_t cpu_ns = 0;
  uint32_t page_reads = 0;
  bool cpu_known = false;
  bool page_reads_known = false;
};

StallCounters ReadStallCounters() {
  using ProcessTimesFn = int32_t(__attribute__((ms_abi)) *)(
      void*, uint64_t*, uint64_t*, uint64_t*, uint64_t*);
  using QuerySystemFn =
      int32_t(__attribute__((ms_abi)) *)(int32_t, void*, uint32_t, uint32_t*);
  static void* const kernel32 = __w32_pe_open("kernel32.dll");
  static void* const ntdll = __w32_pe_open("ntdll.dll");
  static const auto process_times = reinterpret_cast<ProcessTimesFn>(
      kernel32 != nullptr ? __w32_pe_symbol(kernel32, "GetProcessTimes") : nullptr);
  static const auto query_system = reinterpret_cast<QuerySystemFn>(
      ntdll != nullptr ? __w32_pe_symbol(ntdll, "NtQuerySystemInformation")
                       : nullptr);
  constexpr int32_t kSystemPerformanceInformation = 2;
  constexpr std::size_t kPageReadCountOffset = 0x50;
  StallCounters counters;
  counters.ticks_ns = SDL_GetTicksNS();
  uint64_t created = 0;
  uint64_t exited = 0;
  uint64_t kernel = 0;
  uint64_t user = 0;
  if (process_times != nullptr &&
      process_times(reinterpret_cast<void*>(-1), &created, &exited, &kernel,
                    &user) != 0) {
    counters.cpu_ns = (kernel + user) * 100;
    counters.cpu_known = true;
  }
  alignas(8) uint8_t performance[1024] = {};
  if (query_system != nullptr &&
      query_system(kSystemPerformanceInformation, performance,
                   sizeof performance, nullptr) >= 0) {
    std::memcpy(&counters.page_reads, performance + kPageReadCountOffset,
                sizeof counters.page_reads);
    counters.page_reads_known = true;
  }
  return counters;
}

void PrintMemory(char* out, std::size_t size) {
  struct MemoryStatus {
    uint32_t length;
    uint32_t load;
    uint64_t total_phys;
    uint64_t avail_phys;
    uint64_t total_page_file;
    uint64_t avail_page_file;
    uint64_t total_virtual;
    uint64_t avail_virtual;
    uint64_t avail_extended_virtual;
  };
  using MemoryStatusFn = int32_t(__attribute__((ms_abi)) *)(MemoryStatus*);
  static void* const kernel32 = __w32_pe_open("kernel32.dll");
  static const auto memory_status = reinterpret_cast<MemoryStatusFn>(
      kernel32 != nullptr ? __w32_pe_symbol(kernel32, "GlobalMemoryStatusEx")
                          : nullptr);
  MemoryStatus status{};
  status.length = sizeof status;
  if (memory_status == nullptr || memory_status(&status) == 0) {
    std::snprintf(out, size, "memory unknown");
    return;
  }
  constexpr uint64_t kMb = 1024 * 1024;
  std::snprintf(out, size, "free %llu/%llu MB, commit %llu/%llu MB",
                static_cast<unsigned long long>(status.avail_phys / kMb),
                static_cast<unsigned long long>(status.total_phys / kMb),
                static_cast<unsigned long long>(
                    (status.total_page_file - status.avail_page_file) / kMb),
                static_cast<unsigned long long>(status.total_page_file / kMb));
}

void MaybeReportPresentStall(uint64_t now_ns) {
  if (g_state.sdl_window == nullptr) {
    return;
  }
  static StallCounters before;
  const SDL_WindowFlags flags = SDL_GetWindowFlags(g_state.sdl_window);
  const bool window_can_present =
      (flags & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED)) == 0;
  PresentStallReport report;
  const PresentProgressEvent event =
      g_present_progress_gate.Poll(now_ns, window_can_present, &report);
  const uint64_t quiet_ns = g_present_progress_gate.QuietNs(now_ns);
  if (quiet_ns < 1000000000ULL) {
    before.ticks_ns = 0;
  } else if (before.ticks_ns == 0) {
    before = ReadStallCounters();
  }
  const char* renderer = g_state.direct_vulkan ? "vulkan" : "window";
  const auto ms = [](uint64_t ns) {
    return static_cast<unsigned long long>(ns / 1000000ULL);
  };
  if (event == PresentProgressEvent::kResumed) {
    std::fprintf(stderr,
                 "  [%s] progress watchdog: frames resumed after %llu ms\n",
                 renderer, ms(report.stalled_ns));
    return;
  }
  if (event != PresentProgressEvent::kStalled) {
    return;
  }
  char where[256];
  if (report.stage == PresentStallStage::kInsideHostPresent) {
    std::snprintf(where, sizeof where, "%s has been running for %llu ms",
                  g_state.direct_vulkan ? "the driver's vkQueuePresentKHR"
                                        : "the swap",
                  ms(report.call_ns));
  } else if (report.stage == PresentStallStage::kInsideVulkanCall) {
    std::snprintf(where, sizeof where,
                  "the render thread has been inside %s for %llu ms",
                  report.call_name, ms(report.call_ns));
  } else if (report.last_call_name != nullptr) {
    std::snprintf(where, sizeof where,
                  "the render thread is not in a watched Vulkan call, its last "
                  "one, %s, returned %d %llu ms ago",
                  report.last_call_name, report.last_call_result,
                  ms(report.last_call_ago_ns));
  } else if (g_state.direct_vulkan) {
    std::snprintf(where, sizeof where,
                  "the render thread's Vulkan calls are not watched");
  } else {
    std::snprintf(where, sizeof where, "the render thread is not in the swap");
  }
  char other[160] = "";
  if (report.other_call_name != nullptr) {
    std::snprintf(other, sizeof other,
                  "; %s on thread %llu has been running for %llu ms",
                  report.other_call_name,
                  static_cast<unsigned long long>(report.other_thread_id),
                  ms(report.other_call_ns));
  }
  char load[192] = "";
  if (before.ticks_ns != 0) {
    const StallCounters after = ReadStallCounters();
    char cpu[64] = "the game's CPU time is unknown";
    if (before.cpu_known && after.cpu_known) {
      std::snprintf(cpu, sizeof cpu, "the game used %llu ms of CPU",
                    ms(after.cpu_ns - before.cpu_ns));
    }
    char pages[64] = "the PC's page reads are unknown";
    if (before.page_reads_known && after.page_reads_known) {
      std::snprintf(pages, sizeof pages, "the PC read %u pages from disk",
                    after.page_reads - before.page_reads);
    }
    std::snprintf(load, sizeof load, "; in the last %.1f s %s and %s",
                  static_cast<double>(after.ticks_ns - before.ticks_ns) / 1e9,
                  cpu, pages);
  }
  char memory[96];
  PrintMemory(memory, sizeof memory);
  std::fprintf(stderr,
               "  [%s] progress watchdog: no frame for %llu ms with the window "
               "open: %s%s%s; %s\n",
               renderer, ms(report.stalled_ns), where, other, load, memory);
}

static void DeliverInput(const platform::PlatformEvent& event) {
  const uint64_t before = __rdtsc();
  g_platform_event_observer.Notify(event);
  g_turn_delivery_tsc += static_cast<int64_t>(__rdtsc() - before);
}

static KeyReleaseGate g_key_release_gate;

static void DeliverThroughKeyGate(const platform::PlatformEvent& event, uint64_t now_ns) {
  const uint64_t held_before = g_key_release_gate.held_total();
  for (const platform::PlatformEvent& out :
       g_key_release_gate.Admit(event, g_real_swap_count.load(std::memory_order_acquire), now_ns))
    DeliverInput(out);
  if (held_before == 0 && g_key_release_gate.held_total() == 1)
    fprintf(stderr,
            "  [input] a key tap was shorter than 2 frames, its release waits until Roblox has seen the press\n");
}

static void DeliverDueKeyReleases(uint64_t now_ns) {
  if (!g_key_release_gate.holding()) return;
  for (const platform::PlatformEvent& out :
       g_key_release_gate.Due(g_real_swap_count.load(std::memory_order_acquire), now_ns))
    DeliverInput(out);
}

static void NotifyPointerWarp() {
  if (g_pointer_capture_owner == nullptr) return;
  const std::optional<PointerPosition> warp = g_pointer_capture_owner->TakeWarp();
  if (!warp) return;
  platform::PlatformEvent event;
  event.timestamp_ns = SDL_GetTicksNS();
  event.payload = platform::MouseMotionEvent{warp->x, warp->y, 0.0f, 0.0f, SDL_GetMouseState(nullptr, nullptr), false};
  DeliverInput(event);
}

static SDL_Cursor* BuildHardwareCursor(const HardwareCursorPicture& source, float scale) {
  HardwareCursorCut cut = CutHardwareCursor(ScaleHardwareCursor(source, scale));
  SDL_Surface* surface =
      SDL_CreateSurfaceFrom(cut.picture.width, cut.picture.height, SDL_PIXELFORMAT_RGBA32,
                            cut.picture.rgba.data(), cut.picture.width * 4);
  if (surface == nullptr) return nullptr;
  SDL_Cursor* cursor = SDL_CreateColorCursor(surface, cut.hot_x, cut.hot_y);
  SDL_DestroySurface(surface);
  return cursor;
}

static SDL_Cursor* HardwareCursorFor(const HardwareCursorPicture& picture, float scale) {
  BuiltCursor* built = std::find_if(
      std::begin(g_built_cursors), std::end(g_built_cursors), [&](const BuiltCursor& entry) {
        return entry.cursor != nullptr && entry.scale == scale &&
               entry.picture.width == picture.width && entry.picture.height == picture.height &&
               entry.picture.rgba == picture.rgba;
      });
  if (built == std::end(g_built_cursors)) {
    --built;
    if (built->cursor != nullptr) SDL_DestroyCursor(built->cursor);
    *built = {picture, scale, BuildHardwareCursor(picture, scale)};
  }
  std::rotate(std::begin(g_built_cursors), built, built + 1);
  return g_built_cursors[0].cursor;
}

static void ApplyHardwareCursor() {
  if (g_pointer_capture_owner == nullptr || !HardwareCursorHooked()) return;
  const float scale = SDL_GetWindowDisplayScale(g_state.sdl_window);
  const bool rescaled = scale != g_hardware_cursor_scale;
  if (rescaled && WindowsBeforeVista()) {
    LimitHardwareCursor(static_cast<int>(kLargestXpCursor / std::max(scale, 1.0f)));
  }
  if (!TakeHardwareCursor(&g_hardware_cursor_seen, &g_hardware_picture) && !rescaled) {
    return;
  }
  g_hardware_cursor_scale = scale;
  SDL_Cursor* cursor = nullptr;
  SDL_Cursor* large = nullptr;
  if (!g_hardware_picture.rgba.empty()) {
    if (g_hardware_picture.width <= kLargestKeptCursor &&
        g_hardware_picture.height <= kLargestKeptCursor) {
      cursor = HardwareCursorFor(g_hardware_picture, scale);
    } else {
      cursor = large = BuildHardwareCursor(g_hardware_picture, scale);
    }
    if (cursor == nullptr) {
      fprintf(stderr,
              "  [input] no Windows cursor from Roblox's %dx%d picture: %s; "
              "Roblox draws the cursor\n",
              g_hardware_picture.width, g_hardware_picture.height, SDL_GetError());
      RefuseHardwareCursor();
    }
  }
  SDL_SetCursor(cursor != nullptr ? cursor : SDL_GetDefaultCursor());
  if (g_large_cursor != nullptr) SDL_DestroyCursor(g_large_cursor);
  g_large_cursor = large;
  g_pointer_capture_owner->ShowHardwareCursor(cursor != nullptr);
}

static int PumpTurnStep(const int64_t (&spent)[4], uint64_t turn_cycles) {
  const uint64_t cycles = turn_cycles != 0 ? __w32_perf_thread_cycles() : 0;
  if (cycles <= turn_cycles) return -1;
  int64_t ticks = 0;
  int longest = 0;
  for (int step = 0; step < 4; ++step) {
    if (spent[step] < 0) return -1;
    ticks += spent[step];
    if (spent[step] > spent[longest]) longest = step;
  }
  const int64_t lost =
      std::max<int64_t>(0, ticks - static_cast<int64_t>(cycles - turn_cycles));
  return 2 * (spent[longest] - lost) >= ticks ? longest : -1;
}

void LetStarvedInputGoFirst() {
  g_input_goes_first =
      __w32_input_priority(g_input_starved && !g_window_away) != 0;
}

void NoteInputWait(uint64_t turn_ns) {
  const uint64_t due_ns = std::exchange(g_wait_due_ns, 0);
  if (due_ns == 0 || turn_ns <= due_ns + kLateWaitNs || g_input_starved ||
      g_window_away || g_in_live_resize_tick) {
    return;
  }
  if (turn_ns > g_first_late_wait_ns + kLateWaitsWithinNs) {
    g_first_late_wait_ns = turn_ns;
    g_late_waits = 0;
  }
  if (++g_late_waits < kLateWaitsToActOn) {
    return;
  }
  g_input_starved = true;
  LetStarvedInputGoFirst();
  if (g_input_goes_first) {
    fprintf(stderr,
            "  [input] the PC is busy and input had to wait %llu ms, so it "
            "goes first from now on\n",
            static_cast<unsigned long long>((turn_ns - due_ns) / 1000000));
  }
}

bool PumpEvents() {
  const uint64_t turn_ns = SDL_GetTicksNS();
  NoteInputWait(turn_ns);
  const uint64_t turn_cycles = __w32_perf_thread_cycles();
  const uint64_t turn_tsc = __rdtsc();
  int64_t spent[4] = {};
  g_turn_delivery_tsc = 0;
  const uint64_t live_resize_ticks = g_live_resize_ticks;
  g_pump_thread_id.store(SDL_GetCurrentThreadID(), std::memory_order_release);
  if (g_show_requested.exchange(false, std::memory_order_acq_rel)) {
    ShowIfHidden();
  }
  if (g_front_requested.exchange(false, std::memory_order_acq_rel)) {
    BringToFront();
  }
  MaybeSynchronizeRestoredFullscreenState();
  MaybeApplyRobloxFullscreenMenuRequest(turn_ns);
  MaybeApplyAndroidFullscreenRequest();
  MaybeRequestFullscreenReadiness();
  if (!g_pre_text_input_pump_gate.Invoke()) {
    fprintf(stderr, "  [input] main-thread text command drain failed\n");
  }
  if (g_text_input_owner != nullptr && !g_text_input_owner->Pump()) {
    fprintf(stderr, "  [input] SDL text-input state update failed\n");
  }
  ApplyHardwareCursor();
  if (g_pointer_capture_owner != nullptr &&
      !g_pointer_capture_owner->Pump(g_text_input_owner != nullptr &&
                                     g_text_input_owner->active())) {
    fprintf(stderr, "  [input] SDL pointer capture state update failed\n");
  }
  NotifyPointerWarp();
  platform::PlatformEvent pending_motion{};
  bool has_pending_motion = false;
  int delivered = 0;
  int moves = 0;
  bool window_event = false;

  auto flush_motion = [&]() {
    if (has_pending_motion) {
      DeliverInput(pending_motion);
      ++moves;
      has_pending_motion = false;
      pending_motion = {};
    }
  };

  DeliverDueKeyReleases(turn_ns);
  SDL_Event event;
  if (!g_in_live_resize_tick && !std::exchange(g_wait_pumped, false)) {
    const uint64_t before = __rdtsc();
    SDL_PumpEvents();
    spent[1] = static_cast<int64_t>(__rdtsc() - before);
  }
  NoteDesktopComposition(turn_ns);
  if (turn_ns >= g_gamepads_due_ns) {
    g_gamepads_due_ns = turn_ns + kProductionInputPumpIntervalNs / 2;
    const uint64_t before = __rdtsc();
    SDL_UpdateJoysticks();
    spent[2] = static_cast<int64_t>(__rdtsc() - before);
  }
  while (SDL_PeepEvents(&event, 1, SDL_GETEVENT, SDL_EVENT_FIRST,
                        SDL_EVENT_LAST) > 0) {
    if (event.type != SDL_EVENT_MOUSE_MOTION) {
      flush_motion();
    }
    const bool is_window_event = event.type >= SDL_EVENT_WINDOW_FIRST &&
                                 event.type <= SDL_EVENT_WINDOW_LAST;
    if (is_window_event &&
        event.window.windowID != SDL_GetWindowID(g_state.sdl_window)) {
      continue;
    }
    window_event |= is_window_event;
    if (event.type == SDL_EVENT_WINDOW_SHOWN ||
        event.type == SDL_EVENT_WINDOW_HIDDEN ||
        event.type == SDL_EVENT_WINDOW_MINIMIZED ||
        event.type == SDL_EVENT_WINDOW_RESTORED ||
        event.type == SDL_EVENT_WINDOW_MOVED ||
        event.type == SDL_EVENT_WINDOW_RESIZED ||
        event.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED ||
        event.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN ||
        event.type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN ||
        event.type == SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED) {
      NoteRefreshRate();
    }
    if (event.type == SDL_EVENT_QUIT) {
      if (!ShouldIgnoreCloseRequest()) {
        g_state.quit_requested = true;
      }
    }
    if (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
      if (!ShouldIgnoreCloseRequest()) {
        g_state.quit_requested = true;
      }
    }
    if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST &&
        g_text_input_owner != nullptr) {
      g_text_input_owner->OnFocusLost();
    }
    if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST &&
        g_pointer_capture_owner != nullptr &&
        !g_pointer_capture_owner->OnFocusLost()) {
      fprintf(stderr, "  [input] failed to release pointer after focus loss\n");
    }
    if (event.type == SDL_EVENT_WINDOW_FOCUS_GAINED &&
        g_text_input_owner != nullptr) {
      g_text_input_owner->OnFocusGained();
    }
    if (event.type == SDL_EVENT_WINDOW_FOCUS_GAINED &&
        g_pointer_capture_owner != nullptr &&
        !g_pointer_capture_owner->OnFocusGained(
            g_text_input_owner != nullptr && g_text_input_owner->active())) {
      fprintf(stderr, "  [input] failed to restore pointer after focus gain\n");
    }
    NotifyPointerWarp();
    if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST ||
        event.type == SDL_EVENT_WINDOW_FOCUS_GAINED ||
        event.type == SDL_EVENT_WINDOW_MINIMIZED ||
        event.type == SDL_EVENT_WINDOW_RESTORED ||
        event.type == SDL_EVENT_WINDOW_SHOWN ||
        event.type == SDL_EVENT_WINDOW_HIDDEN) {
      const SDL_WindowFlags flags = SDL_GetWindowFlags(g_state.sdl_window);
      g_window_away = (flags & SDL_WINDOW_INPUT_FOCUS) == 0 ||
                      (flags & SDL_WINDOW_MINIMIZED) != 0;
      __w32_present_priority_hold(kHoldWindow, g_window_away);
      LetStarvedInputGoFirst();
      __w32_perf_shown((flags & SDL_WINDOW_MINIMIZED) == 0);
      __w32_minimized((flags & SDL_WINDOW_MINIMIZED) != 0);
    }

    const bool geometry_changed = event.type == SDL_EVENT_WINDOW_MOVED ||
                                  event.type == SDL_EVENT_WINDOW_RESIZED ||
                                  event.type == SDL_EVENT_WINDOW_MAXIMIZED ||
                                  event.type == SDL_EVENT_WINDOW_RESTORED;
    const bool fullscreen_changed =
        event.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN ||
        event.type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN;
    if (geometry_changed || fullscreen_changed) {
      if (event.type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN) {
        KeepWindowFrameOnDisplay();
      }
      CaptureWindowState();
      if (fullscreen_changed) {
        g_state.persisted_window.fullscreen =
            event.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN;
      }
      MarkWindowStateDirty();
    }

    const bool fullscreen_shortcut = HandleFullscreenShortcut(event);
    platform::PlatformEvent platform_event;
    const bool converted =
        platform::ConvertSdlEvent(
            g_state.sdl_window, event, &platform_event,
            SDL_GetWindowRelativeMouseMode(g_state.sdl_window));
    if (is_window_event && g_window_surface_lifecycle.active()) {
      int pixel_width = 0;
      int pixel_height = 0;
      SDL_GetWindowSizeInPixels(g_state.sdl_window, &pixel_width,
                                &pixel_height);
      void* observed_native_window = QueryNativeWindowHandle();
      const WindowSurfaceSnapshot previous_surface =
          g_window_surface_lifecycle.Snapshot();
      const Status surface_status = g_window_surface_lifecycle.Observe(
          reinterpret_cast<uintptr_t>(observed_native_window),
          pixel_width > 0 ? static_cast<uint32_t>(pixel_width) : 0,
          pixel_height > 0 ? static_cast<uint32_t>(pixel_height) : 0,
          QueryWindowDpiScale());
      if (!surface_status.ok()) {
        fprintf(stderr, "  [window] surface event rejected: %s\n",
                surface_status.message().c_str());
        g_state.quit_requested = true;
      } else {
        const bool fullscreen_transition =
            event.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN ||
            event.type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN;
        if (fullscreen_transition && pixel_width > 0 && pixel_height > 0) {
          const Status refresh_status = g_window_surface_lifecycle.Refresh();
          if (!refresh_status.ok()) {
            fprintf(stderr, "  [fullscreen] surface refresh rejected: %s\n",
                    refresh_status.message().c_str());
            g_state.quit_requested = true;
          } else {
            fprintf(stderr,
                    "  [fullscreen] SDL transition committed state=%s "
                    "pixels=%dx%d\n",
                    event.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN
                        ? "fullscreen"
                        : "windowed",
                    pixel_width, pixel_height);
          }
        }
        g_state.native_window = observed_native_window;
        const WindowSurfaceSnapshot surface =
            g_window_surface_lifecycle.Snapshot();
        if (previous_surface.available && surface.available &&
            (previous_surface.width != surface.width ||
             previous_surface.height != surface.height)) {
          g_vulkan_surface_recovery_gate.NotifyResize(SDL_GetTicksNS());
        }
        if (surface.available) {
          g_state.width = static_cast<int>(surface.width);
          g_state.height = static_cast<int>(surface.height);
        }
        if ((event.type == SDL_EVENT_WINDOW_RESIZED ||
             event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED ||
             event.type == SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED ||
             event.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN ||
             event.type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN) &&
            g_text_input_owner != nullptr &&
            !g_text_input_owner->OnViewportChanged()) {
          fprintf(
              stderr,
              "  [input] SDL text-input area reapply failed after resize\n");
        }
      }
    }
    const bool held_away = event.type == SDL_EVENT_MOUSE_MOTION &&
                           g_pointer_capture_owner != nullptr &&
                           g_pointer_capture_owner->held_away();
    if (converted && !fullscreen_shortcut && !held_away) {
      if (event.type == SDL_EVENT_MOUSE_MOTION) {
        if (!has_pending_motion) {
          pending_motion = platform_event;
          has_pending_motion = true;
        } else {
          auto* cur =
              std::get_if<platform::MouseMotionEvent>(&pending_motion.payload);
          const auto* nxt =
              std::get_if<platform::MouseMotionEvent>(&platform_event.payload);
          if (cur != nullptr && nxt != nullptr &&
              cur->relative_mode == nxt->relative_mode) {
            cur->delta_x += nxt->delta_x;
            cur->delta_y += nxt->delta_y;
            cur->x = nxt->x;
            cur->y = nxt->y;
            cur->buttons = nxt->buttons;
            pending_motion.timestamp_ns = platform_event.timestamp_ns;
          } else {
            flush_motion();
            pending_motion = platform_event;
            has_pending_motion = true;
          }
        }
      } else {
        DeliverThroughKeyGate(platform_event, turn_ns);
        ++delivered;
      }
    }
    if (converted && !fullscreen_shortcut && event.type == SDL_EVENT_KEY_DOWN &&
        !event.key.repeat &&
        (event.key.scancode == SDL_SCANCODE_LSHIFT ||
         event.key.scancode == SDL_SCANCODE_RSHIFT) &&
        g_pointer_capture_owner != nullptr &&
        !g_pointer_capture_owner->OnShiftKeyPressed(
            g_text_input_owner != nullptr && g_text_input_owner->active())) {
      fprintf(stderr,
              "  [input] SDL shift-lock pointer capture update failed\n");
    }
    NotifyPointerWarp();
    if ((event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
         event.type == SDL_EVENT_MOUSE_BUTTON_UP) &&
        event.button.button == SDL_BUTTON_RIGHT &&
        event.button.windowID == SDL_GetWindowID(g_state.sdl_window) &&
        g_pointer_capture_owner != nullptr &&
        !g_pointer_capture_owner->OnRightButton(
            event.button.down,
            g_text_input_owner != nullptr && g_text_input_owner->active(),
            PointerPosition{event.button.x, event.button.y})) {
      fprintf(stderr,
              "  [input] SDL right-button pointer capture update failed\n");
    }
    NotifyPointerWarp();
  }
  flush_motion();
  AllowHardwareCursor(g_pointer_capture_owner == nullptr ||
                      g_pointer_capture_owner->pinned() ||
                      (!g_pointer_capture_owner->captured() &&
                       !g_pointer_capture_owner->held_away()));
  UpdateWindowTextLayer();
  MaybePersistWindowState();
  const uint64_t now_ns =
      window_event || g_live_resize_ticks != live_resize_ticks
          ? SDL_GetTicksNS()
          : turn_ns;
  MaybeRecoverVulkanSurface(now_ns);
  MaybeReportPresentStall(now_ns);
  static const char* auto_exit_value =
      GetEnvNonEmpty("BLOX7_AUTO_EXIT_AFTER_PRESENT_MS");
  if (!g_state.quit_requested && auto_exit_value != nullptr) {
    char* end = nullptr;
    const long delay_ms = std::strtol(auto_exit_value, &end, 10);
    const uint64_t first_present_ns =
        g_first_present_ticks_ns.load(std::memory_order_acquire);
    if (end != auto_exit_value && delay_ms > 0 && first_present_ns != 0) {
      const uint64_t elapsed_ns = SDL_GetTicksNS() - first_present_ns;
      if (elapsed_ns >= static_cast<uint64_t>(delay_ms) * 1000000ULL) {
        fprintf(stderr,
                "  [window] automatic exit requested %ld ms after first "
                "present\n",
                delay_ms);
        g_state.quit_requested = true;
      }
    }
  }
  PublishPresentWindow(now_ns);
  if (g_state.quit_requested) {
    NoteDirect3D9Closing();
  }
  if (g_live_resize_ticks == live_resize_ticks) {
    spent[3] = g_turn_delivery_tsc;
    spent[0] = static_cast<int64_t>(__rdtsc() - turn_tsc) - spent[1] -
               spent[2] - spent[3];
    const int64_t ns = static_cast<int64_t>(SDL_GetTicksNS() - turn_ns);
    __w32_perf_pump(ns, delivered + moves, moves,
                    ns >= kNamedPumpTurnNs ? PumpTurnStep(spent, turn_cycles)
                                           : -1);
  }
  return !g_state.quit_requested;
}

bool UnthrottledPresentationRequested() {
  const auto policy = graphics::CachedPresentModePolicy();
  return policy == graphics::PresentModePolicy::kUnthrottled ||
         policy == graphics::PresentModePolicy::kImmediate;
}

static void PauseForMessages() {
  using MsgWait = uint32_t(__attribute__((ms_abi)) *)(
      uint32_t, void* const*, int32_t, uint32_t, uint32_t);
  static const auto wait = reinterpret_cast<MsgWait>(__w32_pe_symbol(
      __w32_pe_open("user32.dll"), "MsgWaitForMultipleObjects"));
  if (wait != nullptr) {
    wait(0, nullptr, 0, 1, 0);
  }
}

uint64_t PaceInputPump() {
  if (!g_state.initialised) {
    return 0;
  }
  if (__builtin_expect(g_input_goes_first, 0)) {
    const uint64_t now_ns = SDL_GetTicksNS();
    g_turns_used_ns =
        std::max(g_turns_used_ns + kTurnBudgetNs, now_ns - kSpareTurnsNs);
    if (g_turns_used_ns > now_ns) {
      PauseForMessages();
    }
  }
  if (__builtin_expect(SDL_HasEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST), 0)) {
    return 0;
  }
  const uint64_t now_ns = SDL_GetTicksNS();
  const uint64_t delay_ns = g_input_pump_pacer.DelayBeforeNextPump(now_ns);
  if (delay_ns != 0) {
    g_wait_due_ns = now_ns + delay_ns;
    g_wait_pumped = SDL_WaitEventTimeout(
        nullptr, static_cast<Sint32>((delay_ns + 999999) / 1000000));
  }
  return delay_ns;
}

void Shutdown() {
  NoteDirect3D9Closing();
  g_input_pump_pacer.Reset();
  g_pre_text_input_pump_gate.Deactivate();
  g_platform_event_observer.Deactivate();
  g_present_progress_gate.Deactivate();
  g_vulkan_surface_recovery_gate.Deactivate();
  g_window_surface_lifecycle.Deactivate();
  g_present_lifecycle.Deactivate();
  StopGlCapture();
  if (!g_state.initialised) {
    g_fullscreen_request_gate.Reset();
    g_fullscreen_menu_request_gate.Reset();
    g_pointer_capture_owner.reset();
    g_pointer_capture_backend.reset();
    g_text_input_owner.reset();
    g_text_input_backend.reset();
    return;
  }
  if (WindowTraceEnabled()) {
    fprintf(stderr, "  [window] Shutdown window=%p context=%p surface=%p\n",
            static_cast<void*>(g_state.sdl_window), g_state.egl_context,
            g_state.egl_surface);
  }
  (void)PersistWindowState();
  if (g_text_input_owner != nullptr) {
    g_text_input_owner->Shutdown();
  }
  if (g_pointer_capture_owner != nullptr &&
      !g_pointer_capture_owner->Shutdown()) {
    fprintf(stderr, "  [input] SDL pointer capture shutdown failed\n");
  }
  g_pointer_capture_owner.reset();
  g_pointer_capture_backend.reset();
  for (BuiltCursor& built : g_built_cursors) {
    if (built.cursor != nullptr) SDL_DestroyCursor(built.cursor);
    built = {};
  }
  if (g_large_cursor != nullptr) {
    SDL_DestroyCursor(g_large_cursor);
    g_large_cursor = nullptr;
  }
  g_hardware_cursor_scale = 0.0f;
  g_text_input_owner.reset();
  g_text_input_backend.reset();
  ::blox7::win32::DestroyTextLayer();
  ::blox7::win32::DestroyNoticeLayer();
  g_present_window.store(nullptr, std::memory_order_release);
  g_present_window_hidden.store(false, std::memory_order_relaxed);
  LogAngleReport("at exit");
  if (!g_state.direct_vulkan && g_state.egl_context != nullptr) {
    SDL_GL_MakeCurrent(g_state.sdl_window, nullptr);
  }
  if (!g_state.direct_vulkan && g_state.egl_context) {
    SDL_GL_DestroyContext(static_cast<SDL_GLContext>(g_state.egl_context));
    g_state.egl_context = nullptr;
  }
  if (g_state.sdl_window) {
    SDL_DestroyWindow(g_state.sdl_window);
    g_state.sdl_window = nullptr;
  }
  SDL_Quit();
  g_state.initialised = false;
  g_state.native_window = nullptr;
  g_state.direct_vulkan = false;
  g_state.direct3d9 = false;
  g_state.display_refresh = {};
  g_refresh_period_ns.store(0, std::memory_order_relaxed);
  g_paced_period_ns.store(0, std::memory_order_relaxed);
  g_requested_interval.store(-1, std::memory_order_relaxed);
  g_pacing.store(kPacingFixed, std::memory_order_relaxed);
  g_driver_vsync.store(false, std::memory_order_relaxed);
  __w32_present_priority_hold(kHoldVsync, 0);
  __w32_present_priority_hold(kHoldOldDesktop, 0);
  g_window_away = true;
  g_input_starved = false;
  LetStarvedInputGoFirst();
  g_wait_due_ns = 0;
  g_first_late_wait_ns = 0;
  g_late_waits = 0;
  g_composited_seen = -1;
  g_composition_check_ns = 0;
  g_gamepads_due_ns = 0;
  g_wait_pumped = false;
  g_flush_failed_ns.store(0, std::memory_order_relaxed);
  g_state.fullscreen_readiness_requested = false;
  g_state.fullscreen_readiness_return_requested = false;
  g_state.restored_fullscreen_sync_pending = false;
  g_state.fullscreen_readiness_present_baseline = 0;
  g_state.state_persistence_active = false;
  g_state.state_persistence_dirty = false;
  g_state.state_persistence_change_ticks_ns = 0;
  g_state.persisted_window = {};
  g_fullscreen_request_gate.Reset();
  g_fullscreen_menu_request_gate.Reset();
  g_real_swap_count.store(0, std::memory_order_relaxed);
  g_first_present_ticks_ns.store(0, std::memory_order_relaxed);
}

bool RequestFullscreenFromAndroidWindowFlags(int flags, int mask) {
  return g_fullscreen_request_gate.RequestFromAndroidFlags(flags, mask);
}

bool RequestFullscreenFromRobloxMenuLog(const char* tag, const char* message) {
  return g_fullscreen_menu_request_gate.RequestFromAndroidLog(tag, message,
                                                              SDL_GetTicksNS());
}

bool SetFullscreenStateSyncCallback(FullscreenStateSyncCallback callback,
                                    void* context) {
  return g_fullscreen_state_sync.Register(callback, context);
}

void ClearFullscreenStateSyncCallback() { g_fullscreen_state_sync.Clear(); }

}  // namespace window
}  // namespace blox7
