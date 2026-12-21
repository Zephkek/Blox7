#pragma once

#include <windows.h>

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "../webview2/wv2setup.h"

extern "C" {
__declspec(dllexport) extern DWORD NvOptimusEnablement;
__declspec(dllexport) extern int AmdPowerXpressRequestHighPerformance;
}

namespace blox7 {

struct Paths {
  std::wstring exe;
  std::wstring home;
  std::wstring runtime;
  std::wstring data;
  std::wstring webview2;
};

struct OsInfo {
  DWORD major = 0, minor = 0, build = 0;
  bool windows7() const { return major == 6 && minor == 1; }
  bool windows8_preview() const { return major == 6 && minor == 2 && build < 9200; }
  bool vista() const { return wv2_vista() != 0; }
  bool aero() const { return windows7() || vista(); }
};

struct UpdateState {
  std::wstring phase;
  std::wstring message;
  uint64_t done = 0, total = 0;
  FILETIME written{};
};

struct Settings {
  std::wstring backend = L"direct-vulkan";
  bool vulkan_on_modded_driver = false;
  bool angle = false;
  bool warp = false;
  std::wstring textures = L"auto";
  std::wstring frame_rate_limit = L"-1";
  std::wstring vsync = L"auto";
  std::wstring worker_mode = L"throughput";
  bool threaded_rendering = false;
  int width = 1280;
  int height = 720;
  bool fullscreen = false;
  int ui_scale = 0;
  int refresh_rate = 0;
  std::wstring effects = L"off";
  float sharpen = 0, vibrance = 0, contrast = 1, brightness = 0;
  bool fxaa = false;
  std::wstring shader;
  std::wstring device = L"mobile-s22-ultra";
  std::wstring quality = L"auto";
  std::wstring gpu;
  bool join_links = false;
  bool roblox_shortcut = false;
  int resolution = 0;
  std::map<std::string, std::string> advanced;
  int capture_size = 720;
  int capture_fps = 30;
  std::wstring capture_quality = L"auto";
  bool capture_processor = false;
  std::wstring screenshots_dir;
  std::wstring videos_dir;
  std::wstring cursor_arrow;
  std::wstring cursor_hand;
  std::wstring font;
  std::wstring window_title;
  std::wstring window_icon;
  bool self_update = true;
  bool aero_off = false;
  std::wstring theme;
};

enum class DeviceKind { kPhone, kPc };

struct DeviceChoice {
  std::wstring id;
  std::wstring name;
  std::wstring detail;
  DeviceKind kind;
};

struct GpuChoice {
  std::wstring id;
  std::wstring name;
  std::wstring short_name;
};

struct GraphicsCard {
  unsigned vendor = 0, device = 0;
  std::wstring name, service, provider, version;
  ULONG problem = 0;
  bool has_driver = false, too_old = false;
};

struct FastFlag {
  std::wstring name;
  std::wstring value;
  bool managed = false;
  std::wstring owner;
  bool replaced = false;
};

struct PresetChoice {
  std::wstring id;
  std::wstring label;
};

struct AdvancedOption {
  std::string id;
  std::wstring label;
};

struct AdvancedControl {
  std::string id;
  std::wstring group;
  std::wstring label;
  bool vulkan_only = false;
  std::vector<AdvancedOption> options;
};

using Progress = std::function<void(double fraction)>;

void forget_boosters(const Paths& paths);
Settings load_settings(const Paths& paths);
std::wstring save_settings(const Paths& paths, const Settings& settings);
bool pick_fullscreen(const Paths& paths, bool on);
bool vulkan_installed();
bool modded_driver(const std::wstring& gpu);
bool lanczos_too_slow(const std::wstring& gpu, const std::vector<std::wstring>& adapters);
bool lanczos_too_slow(const std::wstring& gpu);
bool uses_vulkan(const std::wstring& backend);
bool vulkan_held_back(const Settings& settings);
void apply_launch_settings(const Paths& paths, bool vulkan_driver = vulkan_installed());
void refresh_join_links(const Paths& paths);
void refresh_roblox_shortcut(const Paths& paths);
std::vector<DeviceChoice> device_choices();
std::vector<GpuChoice> gpu_choices();
std::vector<GraphicsCard> graphics_cards();
std::wstring graphics_trouble(const std::vector<GraphicsCard>& cards);
std::wstring driver_search(const std::vector<GraphicsCard>& cards);
std::wstring graphics_line(const std::vector<GraphicsCard>& cards);
std::vector<int> refresh_rates();
std::vector<FastFlag> load_fast_flags(const Paths& paths);
std::wstring check_fast_flag(const std::wstring& name, std::wstring* value, const Settings& pending);
std::wstring save_fast_flags(const Paths& paths, const std::vector<FastFlag>& flags);
int reset_fast_flags(std::vector<FastFlag>* flags);
std::wstring refresh_shader(const Paths& paths, const std::wstring& source, bool* rebuilt);
std::wstring import_fast_flags(const std::wstring& file, std::vector<FastFlag>* flags, const Settings& pending, bool* failed);
std::vector<PresetChoice> preset_choices();
std::wstring preset_label(const std::wstring& id);
std::vector<AdvancedControl> advanced_controls(const Settings& s);
std::wstring advanced_default(const Settings& settings, const std::string& control);
int effective_resolution(const Settings& settings);
bool quality_locked(const Settings& settings);
bool advanced_in_use(const Settings& settings);
Settings launch_settings(const Settings& saved, bool vulkan_driver);
SIZE startup_client_size(const Paths& paths, const Settings& settings);
SIZE scene_size(SIZE client, int tenths);
void own_flags(const Paths& paths, const Settings& launch);
std::wstring owner_message(const std::wstring& owner);
std::wstring export_fast_flags(const std::wstring& file, const std::vector<FastFlag>& flags);
void effects_preset(Settings* settings, const std::wstring& preset);
std::wstring compile_shader(const Paths& paths, const std::wstring& source);
std::wstring capture_folder(const Settings& settings, bool videos);
SIZE capture_frame(SIZE game, const Settings& settings);
double capture_megabytes(SIZE game, const Settings& settings);
std::wstring hardware_video_encoder();
std::wstring mods_folder(const Paths& paths);
std::wstring check_cursor(const std::wstring& file);
std::wstring check_font(const std::wstring& file);
std::wstring check_icon(const std::wstring& file);

Paths resolve_paths();
std::map<std::string, std::string> read_ini(const std::wstring& path);
OsInfo os_info();
const wchar_t* payload_id();
HMODULE system_library(const wchar_t* name);

bool runtime_ready(const Paths& paths);
std::wstring runtime_damage(const Paths& paths);
std::wstring install_runtime(const Paths& paths, const Progress& progress);
void prepare_data(const Paths& paths);
std::string windows_roots(const std::string& saved);
std::string saved_windows_roots(const Paths& paths);
void save_windows_roots(const Paths& paths, const std::string& pem);
void remove_old_runtimes(const Paths& paths);
void hold_runtime(const Paths& paths);
void set_runtime_environment(const Paths& paths);
bool webview2_setup_wanted(const Paths& paths);
std::string posix_path(const std::wstring& path);

std::wstring roblox_version(const Paths& paths);
std::wstring graphics_backend(const Paths& paths);
UpdateState update_state(const Paths& paths);
std::vector<std::wstring> session_log_lines(const Paths& paths, FILETIME* written = nullptr);
std::wstring newest_session_log(const Paths& paths, FILETIME* written = nullptr);
void refresh_log_sizes(const Paths& paths);
bool append_line(const std::wstring& path, const std::wstring& line);
std::wstring logs_dir(const Paths& paths);
uint64_t game_cache_size(const Paths& paths);
bool clear_game_cache(const Paths& paths);

struct CrashRecord {
  std::wstring module, line;
  DWORD code = 0;
};
CrashRecord windows_crash_record(DWORD pid, const FILETIME& created);

struct MemoryUse {
  uint64_t used = 0, peak = 0, limit = 0, ram = 0;
};
MemoryUse windows_memory();
std::wstring memory_limit_line(const MemoryUse& now, uint64_t peak_before);

std::wstring widen(const std::string& text);
std::string narrow(const std::wstring& text);
bool write_all(const std::wstring& path, const std::string& text);

template <class T>
void release(T*& p) {
  if (p) p->Release();
  p = nullptr;
}

inline const CLSID kWicFactory = {0xcacaf262, 0x9370, 0x4615, {0xa1, 0x3b, 0x9f, 0x55, 0x39, 0xda, 0x4c, 0x0a}};
inline const GUID kPngContainer = {0x1b7cfaf4, 0x713f, 0x473c, {0xbb, 0xcd, 0x61, 0x37, 0x42, 0x5f, 0xae, 0xaf}};
inline const GUID kPremultipliedBgra = {0x6fddc324, 0x4e03, 0x4bfe, {0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x10}};

void tidy_update(const Paths& paths);
bool update_self(const Paths& paths);

int run_launcher(HINSTANCE instance, int show);
void start_watcher(const Paths& paths, std::wstring link);
int watch_link(HINSTANCE instance, const wchar_t* process, const wchar_t* link);
int show_start(HINSTANCE instance);
bool offer_platform_update(bool (*ready)());
bool fetch_stopped();
int render_ui(const std::wstring& dir);

}  // namespace blox7
