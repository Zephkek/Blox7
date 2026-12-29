#pragma once

#include <windows.h>

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "../webview2/wv2setup.h"

struct IDirect3D9;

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
  bool xp() const { return major == 5; }
  bool vista() const { return wv2_vista() != 0; }
  bool aero() const { return windows7() || vista(); }
};

struct UpdateState {
  std::wstring phase;
  std::wstring message;
  uint64_t done = 0, total = 0;
  FILETIME written{};
  std::wstring renderer_rejected;
};

struct Settings {
  std::wstring backend = L"direct-vulkan";
  bool vulkan_on_modded_driver = false;
  bool renderer_picked = false;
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
  DWORD bus = 0, address = 0;
  std::wstring name, service, provider, version;
  ULONG problem = 0;
  bool has_driver = false, too_old = false;
};

struct Direct3D9Failure {
  DWORD pid = 0;
  std::string kind, gpu, driver, reason, detail;
};

enum class Direct3D9Next { kOpenGlEs, kWarp, kMessage };

struct Direct3D9Adapter {
  unsigned vendor = 0, device = 0;
  bool driver = false;
  uint32_t features = 0;
};

struct Direct3D9Support {
  bool asked = false, answered = false;
  std::vector<Direct3D9Adapter> adapters;
};

inline constexpr DWORD kDirect3D9Exit = 0xD3D9;
inline constexpr char kCardTooOld[] = "this graphics card is too old";
inline constexpr char kDriverHasNo3d[] = "the graphics driver has no 3D";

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
std::vector<GraphicsCard> listed_cards();
void drop_second_functions(std::vector<GraphicsCard>* cards);
void mark_cards_without_directx10(std::vector<GraphicsCard>* cards);
std::vector<GraphicsCard> graphics_cards();
std::string cards_without_directx10(const std::vector<GraphicsCard>& cards);
void recall_cards_without_directx10(std::vector<GraphicsCard>* cards, const std::string& ids);
std::vector<GraphicsCard> remembered_cards(const Paths& paths);
std::wstring graphics_trouble(const std::vector<GraphicsCard>& cards);
std::wstring driver_search(const std::vector<GraphicsCard>& cards);
std::wstring graphics_line(const std::vector<GraphicsCard>& cards);
bool every_card_lacks_directx10(const std::vector<GraphicsCard>& cards, bool dxgi_present);
bool forced_flag(const std::string& name);
bool parse_direct3d9_failure(const std::string& text, Direct3D9Failure* failure);
Direct3D9Next direct3d9_next(const std::string& kind, bool directx10_card, bool direct3d11_runtime);
bool direct3d9_failure_lasts(const std::string& kind, bool window_seen);
std::string direct3d9_cards(const std::vector<GraphicsCard>& cards, const std::string& gpu);
bool direct3d9_same_cards(const std::string& remembered, const std::string& gpu, const std::vector<GraphicsCard>& cards);
std::string direct3d9_plain_reason(std::string said);
std::wstring direct3d9_message(const Direct3D9Failure& failure, bool windows_xp);
std::vector<std::string> direct3d9_log_lines(const Direct3D9Failure& failure, const std::vector<std::string>& session_lines);
Direct3D9Next direct3d9_after_exit(const Paths& paths, DWORD pid, bool window_seen, const FILETIME& launched,
                                   std::wstring* message);
bool direct3d9_crashed(const Paths& paths, DWORD pid);
bool show_direct3d9_record(const Paths& paths, DWORD pid, const FILETIME& launched, std::wstring* message = nullptr);
std::wstring direct3d9_held_back(const Paths& paths);
void direct3d9_worked(const Paths& paths);
bool no_directx10_card();
bool runs_direct3d9(const Settings& launch);
bool direct3d9_chosen(const Paths& paths);
Settings without_direct3d9(const Settings& launch);
std::string direct3d9_adapters(IDirect3D9* d3d);
int direct3d9_check();
int opengl_check();
bool opengl_es3_driver(const std::wstring& exe);
bool opengl_es_asked(const Paths& paths);
void remember_opengl_es(const Paths& paths, bool runs);
void ask_opengl_es(const Paths& paths);
bool opengl_es_known();
std::vector<Direct3D9Adapter> parse_direct3d9_adapters(const std::string& text);
Direct3D9Support direct3d9_support(const std::wstring& exe);
std::wstring direct3d9_trouble(const Direct3D9Support& support, const std::wstring& gpu);
std::vector<int> refresh_rates();
std::vector<FastFlag> load_fast_flags(const Paths& paths);
std::wstring check_fast_flag(const std::wstring& name, std::wstring* value, const Settings& pending);
std::wstring save_fast_flags(const Paths& paths, const std::vector<FastFlag>& flags);
int reset_fast_flags(std::vector<FastFlag>* flags);
std::wstring refresh_shader(const Paths& paths, const std::wstring& source, bool direct3d9, bool* rebuilt);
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
std::wstring compile_shader(const Paths& paths, const std::wstring& source, bool direct3d9);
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
inline constexpr wchar_t kOldProcessorLine[] = L"This processor is too old for Roblox, it lacks SSE3.";
bool old_processor();
void keep_vista_frames();
void name_local_folder();
DWORD query_right();
bool start_with_only(HANDLE inherited, const wchar_t* exe, wchar_t* command, const wchar_t* folder, PROCESS_INFORMATION* process);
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
void remove_package_links(const Paths& paths);
void hold_runtime(const Paths& paths);
void set_runtime_environment(const Paths& paths);
bool webview2_setup_wanted(const Paths& paths);
std::string posix_path(const std::wstring& path);

std::wstring roblox_version(const Paths& paths);
std::wstring graphics_backend(const Paths& paths);
std::string roblox_build(const Paths& paths);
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
int unpack_update();
bool offer_platform_update(bool (*ready)());
bool fetch_stopped();
int render_ui(const std::wstring& dir, bool gdi);

}  // namespace blox7
