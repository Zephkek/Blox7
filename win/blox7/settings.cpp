#include <d3d10.h>
#include <dxgi1_6.h>
#include <cfgmgr32.h>
#include <devguid.h>
#include <setupapi.h>
#include <mfapi.h>
#include <shlobj.h>
#include <wincodec.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <map>
#include <optional>

#include "../../include/direct3d9/effect_file.h"
#include "blox7.h"
#include "default_config.h"
#include "forced_flags.h"
#include "picture.h"

namespace blox7 {
namespace {

std::string read_all(const std::wstring& path) {
  HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                            OPEN_EXISTING, 0, nullptr);
  if (file == INVALID_HANDLE_VALUE) return {};
  std::string text;
  LARGE_INTEGER size{};
  if (GetFileSizeEx(file, &size) && size.QuadPart > 0 && size.QuadPart < (16 << 20)) {
    text.resize(static_cast<size_t>(size.QuadPart));
    DWORD got = 0;
    if (!ReadFile(file, text.data(), static_cast<DWORD>(text.size()), &got, nullptr)) got = 0;
    text.resize(got);
  }
  CloseHandle(file);
  return text;
}

std::string read_text(const std::wstring& path) {
  std::string text = read_all(path);
  return text.find('\0') == std::string::npos ? text : std::string();
}

void make_parent(const std::wstring& path) {
  for (size_t i = 3; i < path.size(); ++i)
    if (path[i] == L'\\') CreateDirectoryW(path.substr(0, i).c_str(), nullptr);
}

std::vector<std::string> split_lines(const std::string& text) {
  std::vector<std::string> lines;
  size_t pos = 0;
  while (pos <= text.size()) {
    size_t end = text.find('\n', pos);
    if (end == std::string::npos) end = text.size();
    std::string line = text.substr(pos, end - pos);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    lines.push_back(std::move(line));
    if (end == text.size()) break;
    pos = end + 1;
  }
  if (!lines.empty() && lines.back().empty()) lines.pop_back();
  return lines;
}

std::string join_lines(const std::vector<std::string>& lines) {
  std::string text;
  for (const std::string& line : lines) text += line + "\n";
  return text;
}

std::string trimmed(std::string s) {
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.pop_back();
  size_t start = 0;
  while (start < s.size() && (s[start] == ' ' || s[start] == '\t')) ++start;
  return s.substr(start);
}

bool indented(const std::string& line) { return !line.empty() && (line[0] == ' ' || line[0] == '\t'); }

bool blank_or_comment(const std::string& line) {
  const std::string t = trimmed(line);
  return t.empty() || t[0] == '#';
}

std::string unquoted(std::string value) {
  const size_t hash = value.find(" #");
  if (hash != std::string::npos) value = trimmed(value.substr(0, hash));
  if (value.size() >= 2 && (value.front() == '"' || value.front() == '\'')) value = value.substr(1, value.size() - 2);
  return value;
}

// yaml parser speedrun
std::string yaml_get(const std::string& text, const std::string& section, const std::string& key) {
  bool inside = false;
  for (const std::string& line : split_lines(text)) {
    if (!indented(line) && !blank_or_comment(line)) {
      inside = trimmed(line) == section + ":";
      continue;
    }
    if (!inside || blank_or_comment(line)) continue;
    const std::string t = trimmed(line);
    if (t.rfind(key + ":", 0) == 0) return unquoted(trimmed(t.substr(key.size() + 1)));
  }
  return {};
}

std::string yaml_set(const std::string& text, const std::string& section, const std::string& key, const std::string& value) {
  std::vector<std::string> lines = split_lines(text);
  size_t header = lines.size();
  for (size_t i = 0; i < lines.size(); ++i)
    if (!indented(lines[i]) && trimmed(lines[i]) == section + ":") {
      header = i;
      break;
    }
  if (header == lines.size()) {
    lines.push_back("");
    lines.push_back(section + ":");
    lines.push_back("  " + key + ": " + value);
    return join_lines(lines);
  }
  for (size_t i = header + 1; i < lines.size(); ++i) {
    if (!indented(lines[i]) && !blank_or_comment(lines[i])) break;
    if (blank_or_comment(lines[i])) continue;
    const std::string t = trimmed(lines[i]);
    if (t.rfind(key + ":", 0) == 0) {
      lines[i] = lines[i].substr(0, lines[i].find(key)) + key + ": " + value;
      return join_lines(lines);
    }
  }
  lines.insert(lines.begin() + static_cast<long>(header) + 1, "  " + key + ": " + value);
  return join_lines(lines);
}

std::optional<std::string> yaml_top(const std::string& text, const std::string& key) {
  for (const std::string& line : split_lines(text))
    if (!indented(line) && line.rfind(key + ":", 0) == 0) return unquoted(trimmed(line.substr(key.size() + 1)));
  return std::nullopt;
}

std::string yaml_set_top(const std::string& text, const std::string& key, const std::string& value) {
  std::vector<std::string> lines = split_lines(text);
  for (size_t i = 0; i < lines.size(); ++i) {
    if (indented(lines[i]) || lines[i].rfind(key + ":", 0) != 0) continue;
    lines[i] = key + ": " + value;
    size_t end = i + 1;
    while (end < lines.size() && indented(lines[end]) && !blank_or_comment(lines[end])) ++end;
    lines.erase(lines.begin() + static_cast<long>(i) + 1, lines.begin() + static_cast<long>(end));
    return join_lines(lines);
  }
  lines.push_back(key + ": " + value);
  return join_lines(lines);
}

std::string yaml_set_block(const std::string& text, const std::string& key, const std::vector<std::string>& entries) {
  std::vector<std::string> lines = split_lines(text);
  std::vector<std::string> block{key + ":"};
  for (const std::string& entry : entries) block.push_back("  " + entry);
  for (size_t i = 0; i < lines.size(); ++i) {
    if (indented(lines[i]) || lines[i].rfind(key + ":", 0) != 0) continue;
    size_t end = i + 1;
    while (end < lines.size() && indented(lines[end]) && !blank_or_comment(lines[end])) ++end;
    lines.erase(lines.begin() + static_cast<long>(i), lines.begin() + static_cast<long>(end));
    lines.insert(lines.begin() + static_cast<long>(i), block.begin(), block.end());
    return join_lines(lines);
  }
  lines.insert(lines.end(), block.begin(), block.end());
  return join_lines(lines);
}

struct Phone {
  const wchar_t* id;
  const wchar_t* name;
  const char* manufacturer;
  const char* model;
  const char* brand;
  const char* code;
  const char* soc;
  int ram, width, height, xdpi, ydpi, dp_width, dp_height, android;
};

const Phone kPhones[] = {
    {L"phone-pixel-7", L"Google Pixel 7", "Google", "Pixel 7", "google", "panther",
     "Google Tensor G2", 7581, 1080, 2400, 416, 416, 411, 914, 16},
    {L"phone-galaxy-s24-ultra", L"Samsung Galaxy S24 Ultra", "samsung", "SM-S928B", "samsung", "e3q",
     "Snapdragon 8 Gen 3 for Galaxy", 10724, 1440, 3120, 505, 503, 384, 832, 16},
    {L"phone-galaxy-a55", L"Samsung Galaxy A55 5G", "samsung", "SM-A556B", "samsung", "a55x",
     "Exynos 1480", 7083, 1080, 2340, 390, 391, 411, 891, 16},
    {L"phone-galaxy-a16", L"Samsung Galaxy A16", "samsung", "SM-A165F", "samsung", "a16",
     "MediaTek Helio G99", 3473, 1080, 2340, 385, 386, 411, 891, 16},
    {L"phone-pixel-8-pro", L"Google Pixel 8 Pro", "Google", "Pixel 8 Pro", "google", "husky",
     "Google Tensor G3", 11744, 1008, 2244, 489, 489, 384, 854, 16},
    {L"phone-pixel-9", L"Google Pixel 9", "Google", "Pixel 9", "google", "tokay", "Google Tensor G4",
     11746, 1080, 2424, 422, 422, 411, 923, 16},
    {L"phone-redmi-note-13-pro", L"Xiaomi Redmi Note 13 Pro", "Xiaomi", "23117RA68G", "Redmi", "garnet",
     "Snapdragon 7s Gen 2", 7454, 1220, 2712, 446, 446, 443, 986, 15},
    {L"phone-oneplus-12", L"OnePlus 12", "OnePlus", "CPH2581", "OnePlus", "waffle", "Snapdragon 8 Gen 3",
     11486, 1440, 3168, 510, 510, 411, 905, 16},
    {L"phone-moto-g84", L"Motorola moto g84 5G", "motorola", "moto g84 5G", "motorola", "bangkk",
     "Snapdragon 695 5G", 11268, 1080, 2400, 402, 402, 411, 914, 15},
};

const Phone* find_phone(const std::wstring& id) {
  for (const Phone& phone : kPhones)
    if (id == phone.id) return &phone;
  return nullptr;
}

std::string phone_user_agent(const Phone& p) {
  std::string label = p.manufacturer;
  if (!label.empty()) label[0] = static_cast<char>(toupper(static_cast<unsigned char>(label[0])));
  label += std::string(" ") + p.model;
  char ua[512];
  std::snprintf(ua, sizeof ua,
                "Mozilla/5.0 (%dMB; %dx%d; %dx%d; %dx%d; %s; %d) AppleWebKit/537.36 (KHTML, like Gecko)  ROBLOX Android App "
                "{roblox_version} Phone Hybrid()  GooglePlayStore RobloxApp/{roblox_version} (GlobalDist; GooglePlayStore)",
                p.ram, p.width, p.height, p.xdpi, p.ydpi, p.dp_width, p.dp_height, label.c_str(), p.android);
  return ua;
}

std::string windows_name() {
  const OsInfo os = os_info();
  if (os.xp()) return "Windows XP";
  if (os.vista()) return "Windows Vista";
  if (os.windows7()) return "Windows 7";
  if (os.major == 6) return "Windows 8";
  return os.build >= 22000 ? "Windows 11" : "Windows 10";
}

std::wstring ini_path(const Paths& paths) { return paths.home + L"\\launcher.ini"; }
std::wstring config_path(const Paths& paths) { return paths.data + L"\\root\\.config\\blox7\\config.yaml"; }
std::wstring fflags_path(const Paths& paths) { return paths.data + L"\\root\\.config\\blox7\\fflags.json"; }
std::wstring window_state_path(const Paths& paths) {
  return paths.data + L"\\root\\.local\\state\\blox7\\window-state.json";
}
std::wstring fullscreen_pick_path(const Paths& paths) { return paths.data + L"\\root\\.local\\state\\blox7\\fullscreen-pick"; }

bool write_fullscreen(const Paths& paths, bool on, int width, int height) {
  const std::wstring state_path = window_state_path(paths);
  std::string state = read_all(state_path);
  const size_t full = state.find("\"fullscreen\"");
  if (full != std::string::npos) {
    const size_t value = state.find_first_not_of(" \t:", full + 12);
    const size_t end = state.find_first_of(",}", value);
    if (value == std::string::npos || end == std::string::npos) return true;
    state.replace(value, end - value, on ? "true" : "false");
    return write_all(state_path, state);
  }
  if (!state.empty() || !on) return true;
  char json[320];
  std::snprintf(json, sizeof json,
                "{\"configured\":{\"height\":%d,\"width\":%d},\"fullscreen\":true,\"maximized\":false,"
                "\"schema_version\":1,\"windowed\":{\"has_position\":false,\"height\":%d,\"width\":%d}}",
                height, width, height, width);
  make_parent(state_path);
  return write_all(state_path, json);
}

bool write_ini(const std::wstring& path, const std::map<std::string, std::string>& values) {
  std::string text;
  for (const auto& [key, value] : values)
    if (!value.empty()) text += key + "=" + value + "\n";
  make_parent(path);
  return write_all(path, text);
}

void forget_direct3d9_failure(std::map<std::string, std::string>* ini) {
  std::erase_if(*ini, [](const auto& entry) { return entry.first.rfind("d3d9_failed_", 0) == 0; });
}

// hand-rolled json so untouched flags come back byte for byte
std::string without_comments(const std::string& text) {
  std::string out;
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '"') {
      const size_t start = i++;
      while (i < text.size() && text[i] != '"') i += text[i] == '\\' ? 2 : 1;
      out.append(text, start, i + 1 - start);
    } else if (text.compare(i, 2, "//") == 0) {
      i = text.find_first_of("\r\n", i);
      if (i == std::string::npos) break;
      out += '\n';
    } else if (text.compare(i, 2, "/*") == 0) {
      i = text.find("*/", i + 2);
      if (i == std::string::npos) break;
      ++i;
    } else {
      out += text[i];
    }
  }
  return out;
}

std::vector<std::pair<std::string, std::string>> read_flags(const std::string& text) {
  std::vector<std::pair<std::string, std::string>> flags;
  const std::string json = without_comments(text);
  size_t i = json.find('{');
  if (i == std::string::npos) return flags;
  ++i;
  while (i < json.size()) {
    const size_t key_open = json.find('"', i);
    if (key_open == std::string::npos) break;
    const size_t key_close = json.find('"', key_open + 1);
    const size_t colon = key_close == std::string::npos ? key_close : json.find(':', key_close);
    if (colon == std::string::npos) break;
    size_t v = json.find_first_not_of(" \t\r\n", colon + 1);
    if (v == std::string::npos) break;
    size_t end;
    if (json[v] == '"') {
      end = v + 1;
      while (end < json.size() && json[end] != '"') end += json[end] == '\\' ? 2 : 1;
      ++end;
    } else {
      end = json.find_first_of(",}\r\n", v);
      if (end == std::string::npos) end = json.size();
    }
    flags.emplace_back(json.substr(key_open + 1, key_close - key_open - 1), trimmed(json.substr(v, end - v)));
    i = json.find_first_of(",}", end);
    if (i == std::string::npos || json[i] == '}') break;
    ++i;
  }
  return flags;
}

std::string write_flags(const std::vector<std::pair<std::string, std::string>>& flags) {
  std::string json = "{\n";
  for (size_t i = 0; i < flags.size(); ++i)
    json += "  \"" + flags[i].first + "\": " + flags[i].second + (i + 1 < flags.size() ? ",\n" : "\n");
  return json + "}\n";
}

std::string set_xml_value(std::string xml, const char* name, const std::string& value) {
  const std::string needle = std::string("name=\"") + name + "\">";
  const size_t at = xml.find(needle);
  if (at == std::string::npos) return xml;
  const size_t start = at + needle.size();
  const size_t end = xml.find('<', start);
  if (end == std::string::npos) return xml;
  return xml.replace(start, end - start, value);
}

std::wstring newest_basic_settings(const std::wstring& dir) {
  constexpr wchar_t kPrefix[] = L"GlobalBasicSettings_";
  const size_t prefix = wcslen(kPrefix);
  WIN32_FIND_DATAW found;
  HANDLE search = FindFirstFileW((dir + L"\\" + kPrefix + L"*.xml").c_str(), &found);
  if (search == INVALID_HANDLE_VALUE) return {};
  std::wstring newest;
  long newest_version = -1;
  do {
    wchar_t* end = nullptr;
    const long version = wcstol(found.cFileName + prefix, &end, 10);
    if (end != found.cFileName + prefix && _wcsicmp(end, L".xml") == 0 && version > newest_version) {
      newest_version = version;
      newest = found.cFileName;
    }
  } while (FindNextFileW(search, &found));
  FindClose(search);
  return newest.empty() ? newest : dir + L"\\" + newest;
}

std::wstring basic_settings_path(const Paths& paths) {
  return newest_basic_settings(paths.data + L"\\root\\.local\\share\\blox7\\android\\data\\files\\appData");
}

enum : unsigned { kOnVulkan = 1, kOnGl = 2, kOnAny = 3 };

struct FlagValue {
  const char* name;
  const char* raw;
  unsigned renderers = kOnAny;
};

struct Option {
  const char* id;
  const wchar_t* label;
  std::vector<FlagValue> flags;
};

struct Control {
  const char* id;
  const wchar_t* group;
  const wchar_t* label;
  unsigned renderers;
  std::vector<Option> options;
};

struct Preset {
  const char* id;
  const wchar_t* label;
  int saved, graphics;
  bool max_quality;
  int resolution;
  std::vector<std::pair<std::string, std::string>> defaults;
};

constexpr const char* kTrue = "\"True\"";
constexpr const char* kFalse = "\"False\"";
constexpr const char* kLevelLock = "DFIntDebugFRMQualityLevelOverride";
constexpr const char* kDrawDistance = "FIntFRMDrawDistanceScalePercent";
constexpr const char* kMsaa = "FIntDebugForceMSAASamples";
constexpr const char* kTerrainTiles = "FIntTerrainAtlasTileSize";
constexpr const char* kMipBias = "DFIntRenderTextureMipBias";

std::vector<FlagValue> grass(const char* inner, const char* outer) {
  return {{"FIntFRMMinGrassDistance", inner}, {"FIntFRMMaxGrassDistance", outer}};
}

std::vector<FlagValue> shadow_maps(const char* table) {
  return {{"FStringRenderShadowResolutionQualityByRam", table, kOnVulkan},
          {"FFlagRenderShadowResolutionScaling", kTrue, kOnVulkan},
          {"FFlagRenderShadowResolutionUseMemoryTierPolicy", kFalse, kOnVulkan}};
}

std::vector<FlagValue> future_lighting(bool on) {
  return {{"FFlagFutureIsBrightPhase3Vulkan", on ? kTrue : kFalse, kOnVulkan},
          {"FIntEnableFIB3VulkanHundredthPercent", on ? "10000" : "0", kOnVulkan},
          {"FFlagFIB3OnAndroidExperimentEnabled", kFalse, kOnVulkan}};
}

bool lanczos_option(const std::string& id) { return id == "sharp" || id == "sharpest"; }

const std::vector<FlagValue>& crisp_upscaling() {
  static const std::vector<FlagValue> flags = {{"DFFlagDebugRenderSmootherStepUpsampling", kTrue},
                                               {"DFFlagRenderSmootherStepUpsampling2", kTrue}};
  return flags;
}

const std::vector<Control>& controls() {
  static const std::vector<Control> table = {
      {"quality", L"Detail", L"Quality level:", kOnAny,
       {{"", L"Auto", {}},
        {"1", L"1", {{kLevelLock, "1"}}},
        {"2", L"2", {{kLevelLock, "4"}}},
        {"3", L"3", {{kLevelLock, "6"}}},
        {"4", L"4", {{kLevelLock, "8"}}},
        {"5", L"5", {{kLevelLock, "10"}}},
        {"6", L"6", {{kLevelLock, "12"}}},
        {"7", L"7", {{kLevelLock, "14"}}},
        {"8", L"8", {{kLevelLock, "16"}}},
        {"9", L"9", {{kLevelLock, "18"}}},
        {"10", L"10", {{kLevelLock, "21"}}}}},
      {"distance", L"Detail", L"Draw distance:", kOnAny,
       {{"", L"Auto", {}},
        {"100", L"100%", {{kDrawDistance, "100"}}},
        {"75", L"75%", {{kDrawDistance, "75"}}},
        {"60", L"60%", {{kDrawDistance, "60"}}},
        {"50", L"50%", {{kDrawDistance, "50"}}}}},
      {"grass", L"Detail", L"Grass:", kOnAny, {{"", L"Auto", {}}, {"on", L"On", grass("100", "290")}, {"off", L"Off", grass("0", "0")}}},
      {"filter", L"Image", L"Upscaling:", kOnAny,
       {{"", L"Auto", {}},
        {"smooth", L"Smooth", {}},
        {"sharp", L"Sharp", {{"DFFlagDebugRenderLanczosSubpixel", kTrue}, {"DFFlagRenderLanczosSubpixel", kTrue}}},
        {"sharpest", L"Sharpest",
         {{"DFFlagDebugRenderLanczosUpsamplingNonRinging", kTrue}, {"DFFlagRenderLanczosUpsamplingNonRinging2", kTrue}}}}},
      {"msaa", L"Image", L"Anti-aliasing:", kOnAny,
       {{"", L"Auto", {}},
        {"1", L"Off", {{kMsaa, "1"}}},
        {"2", L"2x", {{kMsaa, "2"}}},
        {"4", L"4x", {{kMsaa, "4"}}},
        {"8", L"8x", {{kMsaa, "8"}}}}},
      {"terrain", L"Textures", L"Terrain:", kOnAny,
       {{"", L"Auto", {}}, {"normal", L"Normal", {{kTerrainTiles, "256"}}}, {"high", L"High", {{kTerrainTiles, "512"}}}}},
      {"texture", L"Textures", L"Detail:", kOnAny,
       {{"", L"Auto", {}}, {"full", L"Full", {{kMipBias, "0"}}}, {"half", L"Half", {{kMipBias, "100"}}}}},
      {"shadows", L"Lighting", L"Shadow maps:", kOnVulkan,
       {{"", L"Auto", {}},
        {"full", L"Full", shadow_maps("\"\"")},
        {"three", L"3/4", shadow_maps("\"1048576,1\"")},
        {"half", L"1/2", shadow_maps("\"1048576,2\"")},
        {"quarter", L"1/4", shadow_maps("\"1048576,3\"")}}},
      {"future", L"Lighting", L"Future lighting:", kOnVulkan,
       {{"", L"Auto", {}}, {"on", L"On", future_lighting(true)}, {"off", L"Off", future_lighting(false)}}},
      {"ssao", L"Lighting", L"Ambient occlusion:", kOnVulkan, {{"", L"Auto", {}}, {"off", L"Off", {}}}},
  };
  return table;
}

const std::vector<Preset>& presets() {
  static const std::vector<Preset> table = {
      {"auto", L"Roblox decides", 0, 0, false, -1, {}},
      {"low", L"Low", 1, 1, false, 5,
       {{"quality", "1"}, {"distance", "60"}, {"grass", "off"}, {"texture", "half"}, {"shadows", "quarter"}, {"future", "off"}}},
      {"performance", L"Performance", 1, 1, false, 10, {}},
      {"balanced", L"Balanced", 5, 10, false, 10, {}},
      {"high", L"High", 8, 16, false, 10, {}},
      {"superhq", L"Super HQ", 10, 21, true, 10, {}},
      {"ultra", L"Ultra", 10, 21, true, 10, {{"quality", "10"}, {"terrain", "high"}, {"msaa", "8"}}},
  };
  return table;
}

const Preset& preset_of(const std::wstring& id) {
  const std::string plain = narrow(id);
  for (const Preset& p : presets())
    if (plain == p.id) return p;
  return presets().front();
}

const Control* control_of(const std::string& id) {
  for (const Control& control : controls())
    if (id == control.id) return &control;
  return nullptr;
}

const Option* option_of(const Control& control, const std::string& id) {
  for (const Option& option : control.options)
    if (id == option.id) return &option;
  return nullptr;
}

std::string chosen_option(const Settings& s, const Control& control, bool* explicit_choice) {
  const auto found = s.advanced.find(control.id);
  *explicit_choice = found != s.advanced.end() && !found->second.empty();
  if (*explicit_choice) return found->second;
  for (const auto& [id, option] : preset_of(s.quality).defaults)
    if (id == control.id) return option;
  return {};
}

const char* const kCaptureFlags[] = {"FIntVideoCaptureMaxLongSide", "FIntVideoCaptureMaxShortSide", "DFIntCaptureVideoMaxFrameRate",
                                     "DFIntCaptureVideoBitsPerThousandPixels"};

struct CaptureBox {
  int longer, shorter;
};

CaptureBox capture_box(int size) {
  if (size == 0) return {4096, 2304};
  if (size == 1080 || size == 1440) return {size * 16 / 9, size};
  return {1280, 720};
}

int capture_bits(const std::wstring& quality) { return quality == L"highest" ? 200 : quality == L"high" ? 150 : 100; }

using FlagList = std::vector<std::pair<std::string, std::string>>;

FlagList capture_flags(const Settings& s) {
  FlagList flags;
  if (s.capture_size != 720) {
    const CaptureBox box = capture_box(s.capture_size);
    flags.emplace_back(kCaptureFlags[0], std::to_string(box.longer));
    flags.emplace_back(kCaptureFlags[1], std::to_string(box.shorter));
  }
  if (s.capture_fps != 30) flags.emplace_back(kCaptureFlags[2], std::to_string(s.capture_fps));
  if (s.capture_quality != L"auto") flags.emplace_back(kCaptureFlags[3], std::to_string(capture_bits(s.capture_quality)));
  return flags;
}

struct Wanted {
  std::string name, raw, owner;
};

std::vector<Wanted> wanted_flags(const Settings& s, SIZE client) {
  std::vector<Wanted> out;
  const auto put = [&out](const std::string& name, const std::string& raw, const std::string& owner) {
    for (Wanted& wanted : out)
      if (wanted.name == name) {
        wanted.raw = raw;
        wanted.owner = owner;
        return;
      }
    out.push_back({name, raw, owner});
  };
  const unsigned renderer = uses_vulkan(s.backend) ? kOnVulkan : kOnGl;
  const Preset& preset = preset_of(s.quality);
  for (const Control& control : controls()) {
    bool chosen = false;
    const std::string id = chosen_option(s, control, &chosen);
    const Option* option = id.empty() || std::string(control.id) == "filter" ? nullptr : option_of(control, id);
    if (!option || !(control.renderers & renderer)) continue;
    for (const FlagValue& flag : option->flags)
      if (flag.renderers & renderer) put(flag.name, flag.raw, chosen ? "advanced" : preset.id);
  }
  const int tenths = s.resolution != 0 ? s.resolution : preset.resolution;
  const std::string owner = s.resolution != 0 ? "resolution" : preset.id;
  if (tenths >= 2 && tenths <= 10) {
    put("DFIntDebugAutomaticDRSAreaScaleOverrideTenths", std::to_string(tenths), owner);
    put("DFFlagDisableDPIScale", kTrue, owner);
  }
  if (tenths >= 2 && tenths <= 8) {
    put("FFlagAutomaticDRS5", kTrue, owner);
    put("FIntAutomaticDRSHundredthPercent", "10000", owner);
    put("FFlagAutomaticDRSPlaceDenyListEnabled", kFalse, owner);
    put("FFlagRenderLoadExperimentalUpscalers", kTrue, owner);
    const long pixels = std::lround(static_cast<double>(client.cx) * client.cy * tenths / 10000.0);
    put("DFIntDebugDynamicRenderKiloPixels", std::to_string(std::max(1L, pixels)), owner);
    bool chosen = false;
    const std::string id = chosen_option(s, *control_of("filter"), &chosen);
    const Option* option = id.empty() ? nullptr : option_of(*control_of("filter"), id);
    for (const FlagValue& flag : option ? option->flags : crisp_upscaling()) put(flag.name, flag.raw, chosen ? "advanced" : owner);
  }
  for (const auto& [name, raw] : capture_flags(s)) put(name, raw, "captures");
  if (runs_direct3d9(s))
    for (const PinnedFlag& pin : kDirect3D9Pins) put(pin.name, pin.raw, "direct3d9");
  return out;
}

std::wstring owner_label(const std::string& owner) {
  if (owner == "resolution") return L"Resolution";
  if (owner == "advanced") return L"Advanced";
  if (owner == "captures") return L"Captures";
  if (owner == "direct3d9") return L"Direct3D 9";
  for (const Preset& p : presets())
    if (owner == p.id) return p.label;
  return widen(owner);
}

struct Owned {
  std::string owner, written, prior;
  bool operator==(const Owned&) const = default;
};

std::wstring ledger_path(const Paths& paths) { return paths.data + L"\\root\\.config\\blox7\\fflags-owned.tsv"; }

std::map<std::string, Owned> read_ledger(const Paths& paths) {
  std::map<std::string, Owned> ledger;
  for (const std::string& line : split_lines(read_text(ledger_path(paths)))) {
    const size_t a = line.find('\t');
    const size_t b = a == std::string::npos ? a : line.find('\t', a + 1);
    const size_t d = b == std::string::npos ? b : line.find('\t', b + 1);
    if (d == std::string::npos || a == 0) continue;
    ledger[line.substr(0, a)] = {line.substr(a + 1, b - a - 1), line.substr(b + 1, d - b - 1), line.substr(d + 1)};
  }
  return ledger;
}

bool write_ledger(const Paths& paths, const std::map<std::string, Owned>& ledger) {
  const std::wstring path = ledger_path(paths);
  if (ledger.empty()) return DeleteFileW(path.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND;
  std::string text;
  for (const auto& [name, owned] : ledger) text += name + "\t" + owned.owner + "\t" + owned.written + "\t" + owned.prior + "\n";
  make_parent(path);
  return write_all(path, text);
}

void own_flags_now(const Paths& paths, const Settings& launch, SIZE client) {
  auto ini = read_ini(ini_path(paths));
  const std::wstring flags_file = fflags_path(paths);
  auto flags = read_flags(read_text(flags_file));
  auto ledger = read_ledger(paths);
  const auto old_flags = flags;
  const auto old_ledger = ledger;
  const auto entry = [&flags](const std::string& name) {
    return std::find_if(flags.begin(), flags.end(), [&name](const auto& flag) { return flag.first == name; });
  };
  flags.erase(std::remove_if(flags.begin(), flags.end(), [](const auto& f) { return forced_flag(f.first); }), flags.end());
  const struct {
    const char* marker;
    const char* owner;
    std::vector<const char*> names;
  } markers[] = {
      {"preset_flags", "superhq", {"FIntDebugForceMSAASamples", "DFIntTextureQualityOverride", "DFFlagTextureQualityOverrideEnabled"}},
      {"scale_flags", "resolution",
       {"DFIntDebugDynamicRenderKiloPixels", "FFlagRenderLoadExperimentalUpscalers", "DFFlagRenderLanczosUpsamplingNonRinging"}},
      {"capture_flags", "captures", {std::begin(kCaptureFlags), std::end(kCaptureFlags)}},
  };
  bool markers_cleared = false;
  for (const auto& group : markers) {
    if (ini[group.marker].empty()) continue;
    for (const char* name : group.names) {
      const auto found = entry(name);
      if (found != flags.end() && !ledger.count(name)) ledger[name] = {group.owner, found->second, ""};
    }
    ini[group.marker] = "";
    markers_cleared = true;
  }
  const std::vector<Wanted> wanted = wanted_flags(launch, client);
  for (auto it = ledger.begin(); it != ledger.end();) {
    if (std::any_of(wanted.begin(), wanted.end(), [&it](const Wanted& w) { return w.name == it->first; })) {
      ++it;
      continue;
    }
    const auto found = entry(it->first);
    if (found != flags.end() && found->second == it->second.written) {
      if (it->second.prior.empty()) flags.erase(found);
      else found->second = it->second.prior;
    }
    it = ledger.erase(it);
  }
  for (const Wanted& w : wanted) {
    const auto found = entry(w.name);
    const auto owned = ledger.find(w.name);
    const std::string prior = owned != ledger.end() ? owned->second.prior : found != flags.end() ? found->second : std::string();
    if (found == flags.end()) flags.emplace_back(w.name, w.raw);
    else found->second = w.raw;
    ledger[w.name] = {w.owner, w.raw, prior};
  }
  if (ledger != old_ledger && !write_ledger(paths, ledger)) return;
  if (flags != old_flags) {
    make_parent(flags_file);
    if (!write_all(flags_file, write_flags(flags))) {
      if (ledger != old_ledger) write_ledger(paths, old_ledger);
      return;
    }
  }
  if (markers_cleared) write_ini(ini_path(paths), ini);
}

const struct {
  const char* tag;
  const char* name;
} kQualityKeys[] = {{"token", "SavedQualityLevel"}, {"int", "GraphicsQualityLevel"}, {"bool", "MaxQualityEnabled"}};

std::wstring quality_loan_path(const Paths& paths) { return paths.data + L"\\root\\.local\\state\\blox7\\roblox-quality-loan"; }

std::optional<std::string> xml_value(const std::string& xml, const char* name) {
  const std::string needle = std::string("name=\"") + name + "\">";
  const size_t at = xml.find(needle);
  if (at == std::string::npos) return std::nullopt;
  const size_t start = at + needle.size(), end = xml.find('<', start);
  if (end == std::string::npos) return std::nullopt;
  return xml.substr(start, end - start);
}

std::string xml_with(std::string xml, const char* tag, const char* name, const std::string& value) {
  if (xml_value(xml, name)) return set_xml_value(xml, name, value);
  const size_t properties = xml.find("<Properties>");
  const size_t line = properties == std::string::npos ? std::string::npos : xml.find('\n', properties);
  if (line == std::string::npos) return xml;
  const size_t indent_end = xml.find_first_not_of(" \t", line + 1);
  const std::string indent = xml.substr(line + 1, indent_end == std::string::npos ? 0 : indent_end - line - 1);
  xml.insert(line + 1, indent + "<" + tag + " name=\"" + name + "\">" + value + "</" + tag + ">\n");
  return xml;
}

std::string xml_without(std::string xml, const char* name) {
  const size_t at = xml.find(std::string("name=\"") + name + "\">");
  if (at == std::string::npos) return xml;
  const size_t newline = xml.rfind('\n', at);
  const size_t begin = newline == std::string::npos ? 0 : newline + 1;
  const size_t end = xml.find('\n', at);
  return xml.erase(begin, end == std::string::npos ? std::string::npos : end + 1 - begin);
}

using QualityLoan = std::map<std::string, std::pair<std::string, std::string>>;

QualityLoan read_quality_loan(const Paths& paths) {
  QualityLoan loan;
  for (const std::string& line : split_lines(read_all(quality_loan_path(paths)))) {
    const size_t a = line.find(' '), b = a == std::string::npos ? a : line.find(' ', a + 1);
    if (b != std::string::npos) loan[line.substr(0, a)] = {line.substr(a + 1, b - a - 1), line.substr(b + 1)};
  }
  return loan;
}

void apply_quality(const Paths& paths, const Settings& s) {
  const std::wstring xml_path = basic_settings_path(paths);
  if (xml_path.empty()) return;
  std::string xml = read_all(xml_path);
  if (xml.empty()) return;
  const std::wstring loan_path = quality_loan_path(paths);
  const QualityLoan loan = read_quality_loan(paths);
  const Preset& preset = preset_of(s.quality);
  if (!preset.saved) {
    if (loan.empty()) return;
    for (const auto& key : kQualityKeys) {
      const auto lent = loan.find(key.name);
      const auto current = xml_value(xml, key.name);
      if (lent == loan.end() || !current || *current != lent->second.first) continue;
      xml = lent->second.second == "-" ? xml_without(xml, key.name) : xml_with(xml, key.tag, key.name, lent->second.second);
    }
    if (write_all(xml_path, xml)) DeleteFileW(loan_path.c_str());
    return;
  }
  const std::string values[] = {std::to_string(preset.saved), std::to_string(preset.graphics),
                                preset.max_quality ? "true" : "false"};
  QualityLoan next;
  bool changed = false;
  for (size_t i = 0; i < std::size(kQualityKeys); ++i) {
    const auto& key = kQualityKeys[i];
    const auto current = xml_value(xml, key.name);
    const auto lent = loan.find(key.name);
    std::string replaced = current ? *current : "-";
    if (lent != loan.end() && current && *current == lent->second.first) replaced = lent->second.second;
    next[key.name] = {values[i], replaced};
    if (current != values[i]) {
      xml = xml_with(xml, key.tag, key.name, values[i]);
      changed = true;
    }
  }
  if (next != loan) {
    std::string text;
    for (const auto& [name, pair] : next) text += name + " " + pair.first + " " + pair.second + "\n";
    make_parent(loan_path);
    if (!write_all(loan_path, text)) return;
  }
  if (changed) write_all(xml_path, xml);
}

enum class FlagKind { kNone, kFlag, kInt, kString, kLog };

FlagKind flag_kind(const std::wstring& name) {
  const size_t at = name.size() > 1 && (name[0] == L'D' || name[0] == L'S') && name[1] == L'F' ? 1 : 0;
  if (name.size() <= at || name[at] != L'F') return FlagKind::kNone;
  for (const wchar_t ch : name)
    if (ch > 127 || !(iswalnum(ch) || ch == L'_')) return FlagKind::kNone;
  const struct {
    const wchar_t* word;
    FlagKind kind;
  } kinds[] = {{L"Flag", FlagKind::kFlag}, {L"Int", FlagKind::kInt}, {L"String", FlagKind::kString}, {L"Log", FlagKind::kLog}};
  for (const auto& kind : kinds) {
    const size_t length = wcslen(kind.word);
    if (name.compare(at + 1, length, kind.word) == 0 && name.size() > at + 1 + length) return kind.kind;
  }
  return FlagKind::kNone;
}

std::string json_string(const std::wstring& value) {
  std::string out = "\"";
  for (const char ch : narrow(value)) {
    if (ch == '"' || ch == '\\') {
      out += '\\';
      out += ch;
    } else {
      out += ch;
    }
  }
  return out + "\"";
}

std::wstring shown_value(const std::string& raw) {
  if (raw.size() < 2 || raw.front() != '"') return widen(raw);
  std::string out;
  for (size_t i = 1; i + 1 < raw.size(); ++i) {
    if (raw[i] == '\\' && i + 2 < raw.size()) ++i;
    out += raw[i];
  }
  return widen(out);
}

std::wstring trimmed_wide(const std::wstring& s) {
  const size_t start = s.find_first_not_of(L" \t");
  if (start == std::wstring::npos) return {};
  return s.substr(start, s.find_last_not_of(L" \t") - start + 1);
}

std::wstring short_gpu_name(std::wstring name) {
  for (const wchar_t* junk : {L"(R)", L"(r)", L"(TM)", L"(tm)"})
    for (size_t at; (at = name.find(junk)) != std::wstring::npos;) name.erase(at, wcslen(junk));
  for (const wchar_t* vendor : {L"NVIDIA GeForce ", L"NVIDIA ", L"AMD "})
    if (name.rfind(vendor, 0) == 0) {
      name.erase(0, wcslen(vendor));
      break;
    }
  for (size_t at; (at = name.find(L"  ")) != std::wstring::npos;) name.erase(at, 1);
  while (!name.empty() && name.back() == L' ') name.pop_back();
  return name;
}

int windows_gpu_preference(const std::wstring& id) {
  HMODULE dxgi = system_library(L"dxgi.dll");
  using CreateFactory = HRESULT(WINAPI*)(REFIID, void**);
  const auto create = dxgi ? reinterpret_cast<CreateFactory>(GetProcAddress(dxgi, "CreateDXGIFactory1")) : nullptr;
  IDXGIFactory6* factory = nullptr;
  if (!create || FAILED(create(__uuidof(IDXGIFactory6), reinterpret_cast<void**>(&factory)))) return 0;
  int preference = 0;
  for (const auto& [order, value] : {std::pair{DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, 2}, std::pair{DXGI_GPU_PREFERENCE_MINIMUM_POWER, 1}}) {
    IDXGIAdapter1* adapter = nullptr;
    if (FAILED(factory->EnumAdapterByGpuPreference(0, order, __uuidof(IDXGIAdapter1), reinterpret_cast<void**>(&adapter))))
      continue;
    DXGI_ADAPTER_DESC1 desc{};
    wchar_t found[16] = L"";
    if (SUCCEEDED(adapter->GetDesc1(&desc))) std::swprintf(found, 16, L"%04x:%04x", desc.VendorId, desc.DeviceId);
    adapter->Release();
    if (id == found) {
      preference = value;
      break;
    }
  }
  factory->Release();
  return preference;
}

void set_windows_gpu_preference(const Paths& paths, int preference, std::map<std::string, std::string>& ini) {
  const std::wstring written = widen(ini["gpu_preference"]);
  if (!preference && written.empty()) return;
  HKEY key = nullptr;
  if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\DirectX\\UserGpuPreferences", 0, nullptr, 0, KEY_SET_VALUE,
                      nullptr, &key, nullptr) != ERROR_SUCCESS)
    return;
  if (!written.empty() && (!preference || written != paths.exe)) {
    RegDeleteValueW(key, written.c_str());
    ini["gpu_preference"] = "";
  }
  if (preference) {
    const std::wstring value = L"GpuPreference=" + std::to_wstring(preference) + L";";
    if (RegSetValueExW(key, paths.exe.c_str(), 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                       static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS)
      ini["gpu_preference"] = narrow(paths.exe);
  }
  RegCloseKey(key);
}

// HKCU so no admin, whoever had the links before gets parked till we let go
constexpr const wchar_t* kLinkSchemes[] = {L"roblox", L"roblox-player"};

std::wstring link_key(const wchar_t* scheme) { return std::wstring(L"Software\\Classes\\") + scheme; }
std::wstring parked_key(const wchar_t* scheme) { return std::wstring(L"Software\\Blox7\\Replaced links\\") + scheme; }
std::wstring link_command(const std::wstring& exe) { return L"\"" + exe + L"\" \"%1\""; }

bool key_exists(const std::wstring& path) {
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) return false;
  RegCloseKey(key);
  return true;
}

bool links_to(const wchar_t* scheme, const std::wstring& exe) {
  wchar_t command[2048];
  DWORD size = sizeof command;
  return !exe.empty() &&
         RegGetValueW(HKEY_CURRENT_USER, (link_key(scheme) + L"\\shell\\open\\command").c_str(), nullptr, RRF_RT_REG_SZ,
                      nullptr, command, &size) == ERROR_SUCCESS &&
         _wcsicmp(command, link_command(exe).c_str()) == 0;
}

LSTATUS copy_key(const std::wstring& from, const std::wstring& to) {
  HKEY source = nullptr, target = nullptr;
  LSTATUS status = RegOpenKeyExW(HKEY_CURRENT_USER, from.c_str(), 0, KEY_READ, &source);
  if (status == ERROR_SUCCESS)
    status = RegCreateKeyExW(HKEY_CURRENT_USER, to.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &target, nullptr);
  if (status == ERROR_SUCCESS) status = RegCopyTreeW(source, nullptr, target);
  if (target) RegCloseKey(target);
  if (source) RegCloseKey(source);
  if (status != ERROR_SUCCESS) RegDeleteTreeW(HKEY_CURRENT_USER, to.c_str());
  return status;
}

LSTATUS take_link(const wchar_t* scheme, const std::wstring& exe, bool ours) {
  const std::wstring key = link_key(scheme), parked = parked_key(scheme);
  const bool parking = !ours && key_exists(key);
  if (!ours) RegDeleteTreeW(HKEY_CURRENT_USER, parked.c_str());
  if (parking) {
    const LSTATUS status = copy_key(key, parked);
    if (status != ERROR_SUCCESS) return status;
  }
  RegDeleteTreeW(HKEY_CURRENT_USER, key.c_str());
  const auto set = [&key](const wchar_t* sub, const wchar_t* name, const std::wstring& value) {
    return RegSetKeyValueW(HKEY_CURRENT_USER, (key + sub).c_str(), name, REG_SZ, value.c_str(),
                           static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
  };
  LSTATUS status = set(L"\\shell\\open\\command", nullptr, link_command(exe));
  if (status == ERROR_SUCCESS) status = set(L"\\DefaultIcon", nullptr, exe + L",0");
  if (status == ERROR_SUCCESS) status = set(L"", nullptr, L"URL: Roblox Protocol");
  if (status == ERROR_SUCCESS) status = set(L"", L"URL Protocol", L"");
  if (status != ERROR_SUCCESS) {
    RegDeleteTreeW(HKEY_CURRENT_USER, key.c_str());
    if (parking && copy_key(parked, key) == ERROR_SUCCESS) RegDeleteTreeW(HKEY_CURRENT_USER, parked.c_str());
  }
  return status;
}

void give_back_link(const wchar_t* scheme, bool ours) {
  const std::wstring key = link_key(scheme), parked = parked_key(scheme);
  if (ours) {
    RegDeleteTreeW(HKEY_CURRENT_USER, key.c_str());
    if (key_exists(parked) && copy_key(parked, key) != ERROR_SUCCESS) return;
  }
  RegDeleteTreeW(HKEY_CURRENT_USER, parked.c_str());
}

void drop_if_empty(const wchar_t* path) {
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, path, 0, KEY_READ, &key) != ERROR_SUCCESS) return;
  DWORD subkeys = 1, values = 1;
  RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, &subkeys, nullptr, nullptr, &values, nullptr, nullptr, nullptr, nullptr);
  RegCloseKey(key);
  if (!subkeys && !values) RegDeleteKeyW(HKEY_CURRENT_USER, path);
}

const GUID kShellLink = {0x00021401, 0x0000, 0x0000, {0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
const GUID kDesktop = {0xb4bfcc3a, 0xdb2c, 0x424c, {0xb0, 0x29, 0x7f, 0xe9, 0x9a, 0x87, 0xc6, 0x41}};
constexpr wchar_t kShortcutArgument[] = L"--roblox";

bool with_shell_link(const std::function<bool(IShellLinkW*, IPersistFile*)>& use) {
  HMODULE ole = system_library(L"ole32.dll");
  using InitFn = HRESULT(WINAPI*)(LPVOID, DWORD);
  using UninitFn = void(WINAPI*)();
  using CreateFn = HRESULT(WINAPI*)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID*);
  const auto init = ole ? reinterpret_cast<InitFn>(GetProcAddress(ole, "CoInitializeEx")) : nullptr;
  const auto uninit = ole ? reinterpret_cast<UninitFn>(GetProcAddress(ole, "CoUninitialize")) : nullptr;
  const auto create = ole ? reinterpret_cast<CreateFn>(GetProcAddress(ole, "CoCreateInstance")) : nullptr;
  if (!init || !uninit || !create) return false;
  const HRESULT com = init(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
  IShellLinkW* link = nullptr;
  IPersistFile* file = nullptr;
  const bool done =
      SUCCEEDED(create(kShellLink, nullptr, CLSCTX_INPROC_SERVER, __uuidof(IShellLinkW),
                       reinterpret_cast<void**>(&link))) &&
      SUCCEEDED(link->QueryInterface(__uuidof(IPersistFile), reinterpret_cast<void**>(&file))) && use(link, file);
  release(file);
  release(link);
  if (SUCCEEDED(com)) uninit();
  return done;
}

std::wstring shortcut_target(const std::wstring& path) {
  std::wstring target;
  with_shell_link([&](IShellLinkW* link, IPersistFile* file) {
    wchar_t exe[MAX_PATH] = {}, arguments[MAX_PATH] = {};
    if (SUCCEEDED(file->Load(path.c_str(), STGM_READ)) &&
        SUCCEEDED(link->GetPath(exe, MAX_PATH, nullptr, SLGP_RAWPATH)) &&
        SUCCEEDED(link->GetArguments(arguments, MAX_PATH)) && wcscmp(arguments, kShortcutArgument) == 0)
      target = exe;
    return true;
  });
  return target;
}

bool make_shortcut(const std::wstring& path, const std::wstring& exe) {
  const std::wstring folder = exe.substr(0, exe.find_last_of(L'\\'));
  return with_shell_link([&](IShellLinkW* link, IPersistFile* file) {
    return SUCCEEDED(link->SetPath(exe.c_str())) && SUCCEEDED(link->SetArguments(kShortcutArgument)) &&
           SUCCEEDED(link->SetWorkingDirectory(folder.c_str())) && SUCCEEDED(link->SetIconLocation(exe.c_str(), 0)) &&
           SUCCEEDED(link->SetDescription(L"Starts Roblox with Blox7")) && SUCCEEDED(file->Save(path.c_str(), TRUE));
  });
}

std::wstring new_shortcut_path() {
  using FreeFn = void(WINAPI*)(LPVOID);
  static const auto free_memory =
      reinterpret_cast<FreeFn>(GetProcAddress(system_library(L"ole32.dll"), "CoTaskMemFree"));
  PWSTR known = nullptr;
  std::wstring desktop;
  if (SUCCEEDED(SHGetKnownFolderPath(kDesktop, 0, nullptr, &known)) && known) desktop = known;
  if (known && free_memory) free_memory(known);
  if (desktop.empty()) return L"";
  const std::wstring plain = desktop + L"\\Roblox.lnk";
  return GetFileAttributesW(plain.c_str()) == INVALID_FILE_ATTRIBUTES || !shortcut_target(plain).empty()
             ? plain
             : desktop + L"\\Roblox (Blox7).lnk";
}

std::wstring set_roblox_shortcut(const Paths& paths, bool on, std::map<std::string, std::string>& ini) {
  std::wstring path = widen(ini["roblox_shortcut"]);
  if (!on) {
    if (!path.empty() && !shortcut_target(path).empty()) DeleteFileW(path.c_str());
    ini["roblox_shortcut"] = "";
    return L"";
  }
  if (path.empty()) path = new_shortcut_path();
  if (path.empty()) return L"cannot find the desktop";
  if (_wcsicmp(shortcut_target(path).c_str(), paths.exe.c_str()) != 0 && !make_shortcut(path, paths.exe))
    return L"cannot put the Roblox shortcut on the desktop";
  ini["roblox_shortcut"] = narrow(path);
  return L"";
}

std::wstring set_join_links(const Paths& paths, bool on, std::map<std::string, std::string>& ini) {
  const std::wstring linked = widen(ini["join_links"]);
  std::wstring error;
  bool changed = false;
  for (const wchar_t* scheme : kLinkSchemes) {
    const bool current = links_to(scheme, paths.exe), ours = current || links_to(scheme, linked);
    changed = changed || (on ? !current : ours);
    if (!on) {
      if (ours || key_exists(parked_key(scheme))) give_back_link(scheme, ours);
    } else if (!current) {
      const LSTATUS status = take_link(scheme, paths.exe, ours);
      if (status != ERROR_SUCCESS && error.empty())
        error = L"cannot register the " + std::wstring(scheme) + L" links (error " + std::to_wstring(status) + L")";
    }
  }
  drop_if_empty(L"Software\\Blox7\\Replaced links");
  drop_if_empty(L"Software\\Blox7");
  if (changed) SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
  ini["join_links"] = on ? narrow(paths.exe) : "";
  return error;
}

const GUID kIcoContainer = {0xa3a860c4, 0x338f, 0x4c17, {0x91, 0x9a, 0xfb, 0xa4, 0xb5, 0x62, 0x8f, 0x21}};
const GUID kBgra = {0x6fddc324, 0x4e03, 0x4bfe, {0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x0f}};
const UINT kIconSizes[] = {16, 20, 24, 32, 40, 48, 64, 256};

constexpr wchar_t kUnreadable[] = L"Windows can't read this image.";

std::wstring with_image(const std::wstring& file,
                        const std::function<std::wstring(IWICImagingFactory*, IWICBitmapDecoder*)>& use,
                        const std::function<std::wstring(const Picture&)>& use_picture) {
  HMODULE ole = system_library(L"ole32.dll");
  using InitFn = HRESULT(WINAPI*)(LPVOID, DWORD);
  using UninitFn = void(WINAPI*)();
  using CreateFn = HRESULT(WINAPI*)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID*);
  const auto init = ole ? reinterpret_cast<InitFn>(GetProcAddress(ole, "CoInitializeEx")) : nullptr;
  const auto uninit = ole ? reinterpret_cast<UninitFn>(GetProcAddress(ole, "CoUninitialize")) : nullptr;
  const auto create = ole ? reinterpret_cast<CreateFn>(GetProcAddress(ole, "CoCreateInstance")) : nullptr;
  if (!init || !uninit || !create) return L"Windows can't read images here.";
  const HRESULT com = init(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
  IWICImagingFactory* wic = nullptr;
  IWICBitmapDecoder* decoder = nullptr;
  std::wstring error = kUnreadable;
  Picture picture;
  if (FAILED(create(kWicFactory, nullptr, CLSCTX_INPROC_SERVER, __uuidof(IWICImagingFactory), reinterpret_cast<void**>(&wic)))) {
    if (read_picture(file, &picture)) error = use_picture(picture);
  } else if (SUCCEEDED(wic->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder))) {
    error = use(wic, decoder);
  }
  release(decoder);
  release(wic);
  if (SUCCEEDED(com)) uninit();
  return error;
}

bool square(IWICImagingFactory* wic, IWICBitmapSource* picture, UINT size, std::vector<uint8_t>* pixels) {
  UINT w = 0, h = 0;
  if (FAILED(picture->GetSize(&w, &h)) || !w || !h) return false;
  const double fit = static_cast<double>(size) / std::max(w, h);
  const UINT fw = std::clamp<UINT>(static_cast<UINT>(std::lround(w * fit)), 1, size);
  const UINT fh = std::clamp<UINT>(static_cast<UINT>(std::lround(h * fit)), 1, size);
  IWICFormatConverter* premultiplied = nullptr;
  IWICBitmapScaler* scaler = nullptr;
  IWICFormatConverter* straight = nullptr;
  std::vector<uint8_t> fitted(static_cast<size_t>(fw) * fh * 4);
  const bool ok = SUCCEEDED(wic->CreateFormatConverter(&premultiplied)) &&
                  SUCCEEDED(premultiplied->Initialize(picture, kPremultipliedBgra, WICBitmapDitherTypeNone, nullptr, 0,
                                                      WICBitmapPaletteTypeCustom)) &&
                  SUCCEEDED(wic->CreateBitmapScaler(&scaler)) &&
                  SUCCEEDED(scaler->Initialize(premultiplied, fw, fh, WICBitmapInterpolationModeFant)) &&
                  SUCCEEDED(wic->CreateFormatConverter(&straight)) &&
                  SUCCEEDED(straight->Initialize(scaler, kBgra, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) &&
                  SUCCEEDED(straight->CopyPixels(nullptr, fw * 4, static_cast<UINT>(fitted.size()), fitted.data()));
  release(straight);
  release(scaler);
  release(premultiplied);
  if (!ok) return false;
  pixels->assign(static_cast<size_t>(size) * size * 4, 0);
  const UINT left = (size - fw) / 2, top = (size - fh) / 2;
  for (UINT y = 0; y < fh; ++y)
    std::memcpy(pixels->data() + (static_cast<size_t>(top + y) * size + left) * 4, fitted.data() + static_cast<size_t>(y) * fw * 4,
                static_cast<size_t>(fw) * 4);
  return true;
}

void put16(std::string* out, uint16_t value) { out->append(reinterpret_cast<const char*>(&value), 2); }
void put32(std::string* out, uint32_t value) { out->append(reinterpret_cast<const char*>(&value), 4); }

std::string icon_file(const std::function<bool(UINT size, std::vector<uint8_t>* pixels)>& square_of) {
  const size_t count = std::size(kIconSizes);
  std::string directory, images;
  put16(&directory, 0);
  put16(&directory, 1);
  put16(&directory, static_cast<uint16_t>(count));
  for (const UINT size : kIconSizes) {
    std::vector<uint8_t> pixels;
    if (!square_of(size, &pixels)) return {};
    const uint32_t mask_row = ((size + 31) / 32) * 4;
    std::string image;
    put32(&image, 40);
    put32(&image, size);
    put32(&image, size * 2);
    put16(&image, 1);
    put16(&image, 32);
    for (int i = 0; i < 6; ++i) put32(&image, 0);
    for (UINT y = size; y-- > 0;) image.append(reinterpret_cast<const char*>(pixels.data()) + static_cast<size_t>(y) * size * 4, size * 4);
    image.append(static_cast<size_t>(mask_row) * size, '\0');
    directory.push_back(static_cast<char>(size == 256 ? 0 : size));
    directory.push_back(static_cast<char>(size == 256 ? 0 : size));
    put16(&directory, 0);
    put16(&directory, 1);
    put16(&directory, 32);
    put32(&directory, static_cast<uint32_t>(image.size()));
    put32(&directory, static_cast<uint32_t>(6 + count * 16 + images.size()));
    images += image;
  }
  return directory + images;
}

constexpr wchar_t kIconNotSaved[] = L"Blox7 couldn't save the window icon.";

SIZE fitting(int width, int height, UINT side) {
  const double fit = static_cast<double>(side) / std::max(width, height);
  return {std::clamp<LONG>(std::lround(width * fit), 1, static_cast<LONG>(side)), std::clamp<LONG>(std::lround(height * fit), 1, static_cast<LONG>(side))};
}

std::wstring save_picture_as_icon(const Picture& picture, const std::wstring& source, const std::wstring& stem) {
  const std::wstring png = stem + L".png", fresh = png + L".new";
  const SIZE size = fitting(picture.width, picture.height, static_cast<UINT>(std::min(256, std::max(picture.width, picture.height))));
  const bool saved = write_png(fresh, scaled(picture, size.cx, size.cy).pixels.data(), size.cx, size.cy, true);
  std::string ico = saved ? read_all(source) : std::string();
  if (saved && ico.rfind(std::string("\0\0\1\0", 4), 0) != 0)
    ico = icon_file([&](UINT side, std::vector<uint8_t>* pixels) {
      const SIZE inside = fitting(picture.width, picture.height, side);
      const Picture small = scaled(picture, inside.cx, inside.cy);
      pixels->assign(static_cast<size_t>(side) * side * 4, 0);
      const size_t left = (side - inside.cx) / 2, top = (side - inside.cy) / 2;
      for (size_t y = 0; y < static_cast<size_t>(inside.cy); ++y)
        std::memcpy(pixels->data() + ((top + y) * side + left) * 4, &small.pixels[y * static_cast<size_t>(inside.cx)], static_cast<size_t>(inside.cx) * 4);
      return true;
    });
  if (!ico.empty() && MoveFileExW(fresh.c_str(), png.c_str(), MOVEFILE_REPLACE_EXISTING) && write_all(stem + L".ico", ico)) return {};
  DeleteFileW(fresh.c_str());
  return kIconNotSaved;
}

std::wstring save_window_icon(const std::wstring& source, const std::wstring& stem) {
  return with_image(source, [&](IWICImagingFactory* wic, IWICBitmapDecoder* decoder) -> std::wstring {
    UINT frames = 0, best = 0, best_area = 0;
    decoder->GetFrameCount(&frames);
    for (UINT i = 0; i < frames; ++i) {
      IWICBitmapFrameDecode* frame = nullptr;
      UINT w = 0, h = 0;
      if (SUCCEEDED(decoder->GetFrame(i, &frame)) && SUCCEEDED(frame->GetSize(&w, &h)) && w * h > best_area) {
        best = i;
        best_area = w * h;
      }
      release(frame);
    }
    if (best_area == 0) return kUnreadable;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICBitmapScaler* scaler = nullptr;
    IWICFormatConverter* converter = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapEncoder* encoder = nullptr;
    IWICBitmapFrameEncode* out = nullptr;
    UINT w = 0, h = 0;
    bool ok = SUCCEEDED(decoder->GetFrame(best, &frame)) && SUCCEEDED(frame->GetSize(&w, &h));
    const double fit = std::min(1.0, 256.0 / std::max(w, h));
    const UINT fw = std::max(1L, std::lround(w * fit)), fh = std::max(1L, std::lround(h * fit));
    const std::wstring png = stem + L".png", fresh = png + L".new";
    ok = ok && SUCCEEDED(wic->CreateBitmapScaler(&scaler)) &&
         SUCCEEDED(scaler->Initialize(frame, fw, fh, WICBitmapInterpolationModeFant)) &&
         SUCCEEDED(wic->CreateFormatConverter(&converter)) &&
         SUCCEEDED(converter->Initialize(scaler, kBgra, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) &&
         SUCCEEDED(wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(fresh.c_str(), GENERIC_WRITE)) &&
         SUCCEEDED(wic->CreateEncoder(kPngContainer, nullptr, &encoder)) &&
         SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) && SUCCEEDED(encoder->CreateNewFrame(&out, nullptr)) &&
         SUCCEEDED(out->Initialize(nullptr)) && SUCCEEDED(out->WriteSource(converter, nullptr)) && SUCCEEDED(out->Commit()) &&
         SUCCEEDED(encoder->Commit());
    release(out);
    release(encoder);
    release(stream);
    release(converter);
    release(scaler);
    GUID format{};
    std::string ico;
    if (ok) ico = SUCCEEDED(decoder->GetContainerFormat(&format)) && format == kIcoContainer
                       ? read_all(source)
                       : icon_file([&](UINT size, std::vector<uint8_t>* pixels) { return square(wic, frame, size, pixels); });
    release(frame);
    if (!ico.empty() && MoveFileExW(fresh.c_str(), png.c_str(), MOVEFILE_REPLACE_EXISTING) && write_all(stem + L".ico", ico)) return {};
    DeleteFileW(fresh.c_str());
    return kIconNotSaved;
  }, [&](const Picture& picture) { return save_picture_as_icon(picture, source, stem); });
}

}  // namespace

std::map<std::string, std::string> read_ini(const std::wstring& path) {
  std::map<std::string, std::string> values;
  std::string text = read_text(path);
  if (text.rfind("\xEF\xBB\xBF", 0) == 0) text.erase(0, 3);
  for (const std::string& line : split_lines(text)) {
    const std::string t = trimmed(line);
    if (t.empty() || t[0] == '#' || t[0] == ';' || t[0] == '[') continue;
    const size_t eq = t.find('=');
    if (eq != std::string::npos) values[trimmed(t.substr(0, eq))] = trimmed(t.substr(eq + 1));
  }
  return values;
}

void forget_boosters(const Paths& paths) {
  auto ini = read_ini(ini_path(paths));
  if (ini["boosters"].empty() && ini["gpu_preference_booster"].empty()) return;
  const std::wstring dir = paths.home + L"\\booster";
  DeleteFileW((dir + L"\\RobloxPlayerBeta.exe.old").c_str());
  DeleteFileW((dir + L"\\RobloxPlayerBeta.exe").c_str());
  if (!RemoveDirectoryW(dir.c_str()) && GetFileAttributesW(dir.c_str()) != INVALID_FILE_ATTRIBUTES) return;
  const std::wstring written = widen(ini["gpu_preference_booster"]);
  HKEY key = nullptr;
  if (!written.empty() && RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\DirectX\\UserGpuPreferences", 0, KEY_SET_VALUE,
                                        &key) == ERROR_SUCCESS) {
    RegDeleteValueW(key, written.c_str());
    RegCloseKey(key);
  }
  ini["boosters"] = "";
  ini["gpu_preference_booster"] = "";
  write_ini(ini_path(paths), ini);
}

Settings load_settings(const Paths& paths) {
  Settings s;
  const std::string config = read_text(config_path(paths));
  const auto pick = [&](const char* section, const char* key, const std::wstring& fallback) {
    const std::string value = yaml_get(config, section, key);
    return value.empty() ? fallback : widen(value);
  };
  const auto flag = [&](const char* section, const char* key, bool fallback) {
    const std::string value = yaml_get(config, section, key);
    if (value == "true" || value == "yes" || value == "on" || value == "1") return true;
    if (value == "false" || value == "no" || value == "off" || value == "0") return false;
    return fallback;
  };
  s.backend = pick("graphics", "backend", s.backend);
  if (!kDirect3D9Included && s.backend == L"direct3d9") s.backend = Settings().backend;
  s.frame_rate_limit = pick("graphics", "frame_rate_limit", s.frame_rate_limit);
  s.vsync = pick("graphics", "vsync", s.vsync);
  s.worker_mode = pick("performance", "physics_worker_mode", s.worker_mode);
  s.threaded_rendering = flag("performance", "multithreaded_rendering", s.threaded_rendering);
  const int ui_scale = _wtoi(pick("window", "ui_scale", L"auto").c_str());
  s.ui_scale = ui_scale >= 100 && ui_scale <= 400 ? ui_scale : 0;
  const int width = _wtoi(pick("window", "width", L"0").c_str());
  const int height = _wtoi(pick("window", "height", L"0").c_str());
  if (width > 0 && height > 0) {
    s.width = width;
    s.height = height;
  }
  const auto ini = read_ini(ini_path(paths));
  if (const auto device = yaml_top(config, "device")) {
    s.device = widen(*device);
    const auto profile = ini.find("profile");
    if (device->empty()) s.device = profile != ini.end() ? widen(profile->second) : std::wstring();
  }

  const std::string state = read_all(window_state_path(paths));
  const size_t full = state.find("\"fullscreen\"");
  s.fullscreen = full != std::string::npos && state.find("true", full) < state.find_first_of(",}", full);
  const std::string picked = read_all(fullscreen_pick_path(paths));
  if (picked == "on" || picked == "off") s.fullscreen = picked == "on";

  if (const auto quality = ini.find("quality"); quality != ini.end() && !quality->second.empty())
    s.quality = widen(preset_of(widen(quality->second)).id);
  if (const auto gpu = ini.find("gpu"); gpu != ini.end()) s.gpu = widen(gpu->second);
  if (const auto vulkan = ini.find("vulkan_on_modded_driver"); vulkan != ini.end()) s.vulkan_on_modded_driver = vulkan->second == "on";
  if (const auto angle = ini.find("angle"); angle != ini.end()) {
    s.angle = angle->second == "on" || angle->second == "warp";
    s.warp = angle->second == "warp";
  }
  if (const auto textures = ini.find("textures");
      textures != ini.end() && (textures->second == "compressed" || textures->second == "uncompressed"))
    s.textures = widen(textures->second);
  if (const auto links = ini.find("join_links"); links != ini.end()) s.join_links = !links->second.empty();
  if (const auto shortcut = ini.find("roblox_shortcut"); shortcut != ini.end())
    s.roblox_shortcut = !shortcut->second.empty();
  if (const auto resolution = ini.find("resolution"); resolution != ini.end() && !resolution->second.empty()) {
    const std::string& value = resolution->second;
    const int tenths = atoi(value.c_str());
    s.resolution = value == "dynamic" ? -1 : value == "native" ? 10 : tenths >= 2 && tenths <= 8 ? tenths : 0;
  } else if (const auto scale = ini.find("render_scale"); scale != ini.end() && !scale->second.empty()) {
    const int percent = atoi(scale->second.c_str());
    s.resolution = percent == 90 ? 8 : percent == 80 ? 6 : percent == 70 ? 5 : percent == 60 ? 4 : percent == 50 ? 3 : 0;
  }
  for (const Control& control : controls()) {
    const auto found = ini.find(std::string("adv_") + control.id);
    if (found != ini.end() && !found->second.empty() && option_of(control, found->second)) s.advanced[control.id] = found->second;
  }
  if (const auto refresh = ini.find("refresh_rate"); refresh != ini.end()) s.refresh_rate = std::max(0, atoi(refresh->second.c_str()));
  const auto number = [&ini](const char* key, float fallback) {
    const auto found = ini.find(key);
    return found == ini.end() ? fallback : static_cast<float>(atof(found->second.c_str()));
  };
  if (const auto effects = ini.find("effects"); effects != ini.end()) s.effects = widen(effects->second);
  s.sharpen = std::clamp(number("fx_sharpen", 0), 0.0f, 1.0f);
  s.vibrance = std::clamp(number("fx_vibrance", 0), -1.0f, 1.0f);
  s.contrast = std::clamp(number("fx_contrast", 1), 0.5f, 1.5f);
  s.brightness = std::clamp(number("fx_brightness", 0), -0.25f, 0.25f);
  s.fxaa = number("fx_fxaa", 0) > 0.5f;
  if (const auto shader = ini.find("shader"); shader != ini.end()) s.shader = widen(shader->second);
  if (s.effects != L"custom") effects_preset(&s, s.effects);
  const auto text = [&ini](const char* key) {
    const auto found = ini.find(key);
    return found == ini.end() ? std::string() : found->second;
  };
  const std::string size = text("capture_size"), quality = text("capture_quality");
  if (size == "1080" || size == "1440") s.capture_size = atoi(size.c_str());
  else if (size == "game") s.capture_size = 0;
  if (text("capture_fps") == "60") s.capture_fps = 60;
  if (quality == "high" || quality == "highest") s.capture_quality = widen(quality);
  s.capture_processor = text("capture_encoder") == "processor";
  s.screenshots_dir = widen(text("screenshots_dir"));
  s.videos_dir = widen(text("videos_dir"));
  s.cursor_arrow = widen(text("cursor_arrow"));
  s.cursor_hand = widen(text("cursor_hand"));
  s.font = widen(text("font"));
  s.window_title = widen(text("window_title"));
  s.window_icon = widen(text("window_icon"));
  s.self_update = text("updates") != "off";
  s.aero_off = text("aero") == "off";
  if (const std::string theme = text("theme"); theme == "light" || theme == "dark") s.theme = widen(theme);
  return s;
}

void effects_preset(Settings* s, const std::wstring& preset) {
  s->effects = preset;
  if (preset == L"custom") return;
  s->sharpen = 0;
  s->vibrance = 0;
  s->contrast = 1;
  s->brightness = 0;
  if (preset == L"crisp") {
    s->sharpen = 0.6f;
  } else if (preset == L"vivid") {
    s->sharpen = 0.4f;
    s->vibrance = 0.35f;
    s->contrast = 1.08f;
  } else if (preset == L"cinematic") {
    s->sharpen = 0.3f;
    s->vibrance = 0.15f;
    s->contrast = 1.15f;
    s->brightness = -0.02f;
  }
}

std::wstring save_settings(const Paths& paths, const Settings& s) {
  const std::wstring path = config_path(paths);
  std::string config = read_text(path);
  if (config.empty()) config = kDefaultConfig;
  config = yaml_set(config, "graphics", "backend", narrow(s.backend));
  config = yaml_set(config, "graphics", "frame_rate_limit", narrow(s.frame_rate_limit));
  config = yaml_set(config, "graphics", "vsync", narrow(s.vsync));
  config = yaml_set(config, "performance", "physics_worker_mode", narrow(s.worker_mode));
  config = yaml_set(config, "performance", "multithreaded_rendering", s.threaded_rendering ? "true" : "false");
  config = yaml_set(config, "window", "width", std::to_string(s.width));
  config = yaml_set(config, "window", "height", std::to_string(s.height));
  config = yaml_set(config, "window", "ui_scale", s.ui_scale > 0 ? std::to_string(s.ui_scale) : "auto");
  std::string profile;
  if (const Phone* phone = find_phone(s.device)) {
    const std::string code = phone->code;
    const std::string sku = std::string(phone->brand) == "samsung" ? code + "xeea" : code;
    config = yaml_set_block(config, "device",
                            {"type: mobile-s22-ultra", "platform: Android", "name: " + narrow(phone->name),
                             std::string("manufacturer: ") + phone->manufacturer, std::string("model: ") + phone->model,
                             std::string("brand: ") + phone->brand, "code: " + code, "sku: " + sku,
                             std::string("soc_model: ") + phone->soc});
    profile = narrow(s.device);
  } else if (s.device == L"pc-windows-11" && windows_name() != "Windows 11") {
    const std::string name = windows_name() + " PC";
    std::string code = windows_name(), sku = windows_name();
    for (char& ch : code) ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
    code.erase(std::remove(code.begin(), code.end(), ' '), code.end());
    for (char& ch : sku) ch = ch == ' ' ? '-' : static_cast<char>(tolower(static_cast<unsigned char>(ch)));
    config = yaml_set_block(config, "device",
                            {"type: pc-windows-11", "platform: Windows", "name: " + name, "manufacturer: Microsoft",
                             "model: " + name, "brand: Microsoft", "code: " + code, "sku: " + sku + "-x86_64",
                             "soc_model: x86_64"});
    profile = "pc-windows-11";
  } else if (!s.device.empty() && s.device.find(L'\n') == std::wstring::npos) {
    config = yaml_set_top(config, "device", narrow(s.device));
  }
  make_parent(path);
  if (!write_all(path, config)) return L"cannot write " + path;

  auto ini = read_ini(ini_path(paths));
  ini["quality"] = s.quality == L"auto" ? "" : narrow(s.quality);
  ini["gpu"] = narrow(s.gpu);
  ini["vulkan_on_modded_driver"] = s.vulkan_on_modded_driver ? "on" : "";
  if (s.renderer_picked) forget_direct3d9_failure(&ini);
  ini["angle"] = !s.angle ? "" : s.warp ? "warp" : "on";
  ini["textures"] = s.textures == L"auto" ? "" : narrow(s.textures);
  ini["refresh_rate"] = s.refresh_rate > 0 ? std::to_string(s.refresh_rate) : "";
  ini["render_scale"] = "";
  ini["resolution"] = s.resolution == -1 ? "dynamic" : s.resolution == 10 ? "native" : s.resolution > 0 ? std::to_string(s.resolution) : "";
  for (const Control& control : controls()) {
    const auto found = s.advanced.find(control.id);
    ini[std::string("adv_") + control.id] = found == s.advanced.end() ? "" : found->second;
  }
  ini["profile"] = profile;
  const auto decimal = [](float value) {
    char text[32];
    std::snprintf(text, sizeof text, "%.2f", value);
    return std::string(text);
  };
  ini["effects"] = s.effects == L"off" ? "" : narrow(s.effects);
  ini["fx_sharpen"] = s.effects == L"custom" ? decimal(s.sharpen) : "";
  ini["fx_vibrance"] = s.effects == L"custom" ? decimal(s.vibrance) : "";
  ini["fx_contrast"] = s.effects == L"custom" ? decimal(s.contrast) : "";
  ini["fx_brightness"] = s.effects == L"custom" ? decimal(s.brightness) : "";
  ini["fx_fxaa"] = s.fxaa ? "1" : "";
  ini["shader"] = narrow(s.shader);
  ini["capture_size"] = s.capture_size == 0 ? "game" : s.capture_size == 720 ? "" : std::to_string(s.capture_size);
  ini["capture_fps"] = s.capture_fps == 30 ? "" : std::to_string(s.capture_fps);
  ini["capture_quality"] = s.capture_quality == L"auto" ? "" : narrow(s.capture_quality);
  ini["capture_encoder"] = s.capture_processor ? "processor" : "";
  ini["screenshots_dir"] = narrow(s.screenshots_dir);
  ini["videos_dir"] = narrow(s.videos_dir);
  ini["cursor_arrow"] = narrow(s.cursor_arrow);
  ini["cursor_hand"] = narrow(s.cursor_hand);
  ini["font"] = narrow(s.font);
  ini["window_title"] = narrow(s.window_title);
  ini["window_icon"] = narrow(s.window_icon);
  ini["updates"] = s.self_update ? "" : "off";
  ini["aero"] = s.aero_off ? "off" : "";
  ini["theme"] = narrow(s.theme);
  const bool vulkan = uses_vulkan(s.backend);
  set_windows_gpu_preference(paths, !vulkan && !s.gpu.empty() ? windows_gpu_preference(s.gpu) : 0, ini);
  std::wstring links = set_join_links(paths, s.join_links, ini);
  const std::wstring shortcut = set_roblox_shortcut(paths, s.roblox_shortcut, ini);
  if (!write_ini(ini_path(paths), ini)) return L"cannot write launcher.ini";
  return links.empty() ? shortcut : links;
}

bool pick_fullscreen(const Paths& paths, bool on) {
  const std::wstring path = fullscreen_pick_path(paths);
  make_parent(path);
  return write_all(path, on ? "on" : "off");
}

void refresh_join_links(const Paths& paths) {
  auto ini = read_ini(ini_path(paths));
  const std::wstring linked = widen(ini["join_links"]);
  if (linked.empty()) return;
  bool current = _wcsicmp(linked.c_str(), paths.exe.c_str()) == 0;
  for (const wchar_t* scheme : kLinkSchemes) current = current && links_to(scheme, paths.exe);
  if (current) return;
  set_join_links(paths, true, ini);
  write_ini(ini_path(paths), ini);
}

void refresh_roblox_shortcut(const Paths& paths) {
  auto ini = read_ini(ini_path(paths));
  const std::wstring path = widen(ini["roblox_shortcut"]);
  if (path.empty()) return;
  const std::wstring target = shortcut_target(path);
  if (_wcsicmp(target.c_str(), paths.exe.c_str()) == 0) return;
  if (target.empty() || !make_shortcut(path, paths.exe)) ini["roblox_shortcut"] = "";
  write_ini(ini_path(paths), ini);
}

namespace {

void request_gpu(const std::wstring& gpu) {
  NvOptimusEnablement = gpu.empty() || gpu.rfind(L"10de:", 0) == 0;
  AmdPowerXpressRequestHighPerformance = gpu.empty() || gpu.rfind(L"1002:", 0) == 0;
}

std::wstring direct3d9_failure_path(const Paths& paths) {
  return paths.data + L"\\root\\.local\\state\\blox7\\d3d9-failure.txt";
}

bool in_system32(const wchar_t* name) {
  wchar_t dir[MAX_PATH];
  const UINT n = GetSystemDirectoryW(dir, MAX_PATH);
  return n && n < MAX_PATH && GetFileAttributesW((std::wstring(dir, n) + L"\\" + name).c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool opengl_backend(const std::wstring& backend) { return backend == L"opengl" || backend == L"gles" || backend == L"system"; }

std::wstring forced_backend() {
  wchar_t value[32] = L"";
  const DWORD n = GetEnvironmentVariableW(L"BLOX7_GRAPHICS_BACKEND", value, 32);
  const std::wstring forced = n > 0 && n < 32 ? std::wstring(value, n) : std::wstring();
  return os_info().xp() && forced != L"direct3d9" && !(opengl_backend(forced) && opengl_es_known()) ? std::wstring() : forced;
}

bool backend_forced() { return !forced_backend().empty(); }

const std::vector<GraphicsCard>& known_cards() {
  static const std::vector<GraphicsCard> cards = remembered_cards(resolve_paths());
  return cards;
}

bool opengl_es_runs() {
  return os_info().xp() ? opengl_es_known()
                        : in_system32(L"dxgi.dll") && std::any_of(known_cards().begin(), known_cards().end(), [](const GraphicsCard& card) {
                            return card.has_driver && !card.too_old;
                          });
}

std::atomic<int> g_opengl_es{-1};

bool append_direct3d9_record(const Paths& paths, const Direct3D9Failure& failure, const FILETIME& launched) {
  FILETIME written{};
  const std::wstring log = newest_session_log(paths, &written);
  if (log.empty()) return false;
  std::vector<std::string> said;
  for (const std::wstring& line : session_log_lines(paths)) said.push_back(narrow(line));
  const std::string pid = " pid=" + std::to_string(failure.pid);
  const auto head = said.begin() + static_cast<long>(std::min<size_t>(10, said.size()));
  const bool same_run = std::any_of(said.begin(), head, [&pid](const std::string& line) {
    return line.size() >= pid.size() && line.compare(line.size() - pid.size(), pid.size(), pid) == 0;
  });
  if (!same_run && CompareFileTime(&written, &launched) < 0) return false;
  for (const std::string& line : direct3d9_log_lines(failure, said)) append_line(log, widen(line));
  refresh_log_sizes(paths);
  return true;
}

void remember_direct3d9_failure(const Paths& paths, const Direct3D9Failure& failure) {
  const std::string gpu = failure.driver.empty() ? std::string() : failure.gpu;
  auto ini = read_ini(ini_path(paths));
  forget_direct3d9_failure(&ini);
  ini["d3d9_failed_gpu"] = gpu;
  ini["d3d9_failed_cards"] = direct3d9_cards(listed_cards(), gpu);
  ini["d3d9_failed_build"] = roblox_build(paths);
  ini["d3d9_failed_kind"] = failure.kind;
  ini["d3d9_failed_reason"] = failure.reason;
  write_ini(ini_path(paths), ini);
}

std::wstring built_shader(const Paths& paths, bool direct3d9) {
  return paths.home + (direct3d9 ? L"\\shader.b9fx" : L"\\shader.spv");
}

std::wstring built_shader_note(const Paths& paths) { return paths.home + L"\\shader.txt"; }

std::string built_shader_from(const std::wstring& source, const FILETIME& saved, bool direct3d9) {
  return (direct3d9 ? "b9fx " + std::to_string(B9FX_VERSION) : "spv") + " " + std::to_string(saved.dwHighDateTime) + "." +
         std::to_string(saved.dwLowDateTime) + " " + narrow(source);
}

}  // namespace

std::vector<GraphicsCard> remembered_cards(const Paths& paths) {
  std::vector<GraphicsCard> cards = listed_cards();
  const std::string now = direct3d9_cards(cards, "");
  auto ini = read_ini(ini_path(paths));
  if (!now.empty() && ini["directx10_cards"] == now) {
    recall_cards_without_directx10(&cards, ini["directx10_missing"]);
    return cards;
  }
  ini["directx10_cards"] = now;
  ini["directx10_missing"] = "";
  write_ini(ini_path(paths), ini);
  mark_cards_without_directx10(&cards);
  if (const std::string missing = cards_without_directx10(cards); !missing.empty()) {
    ini = read_ini(ini_path(paths));
    ini["directx10_missing"] = missing;
    write_ini(ini_path(paths), ini);
  }
  return cards;
}

bool opengl_es_known() {
  if (g_opengl_es < 0) {
    auto ini = read_ini(ini_path(resolve_paths()));
    const std::string cards = direct3d9_cards(listed_cards(), "");
    g_opengl_es = !cards.empty() && ini["opengl_es_cards"] == cards && ini["opengl_es"] == "yes";
  }
  return g_opengl_es > 0;
}

bool opengl_es_asked(const Paths& paths) {
  return read_ini(ini_path(paths))["opengl_es_cards"] == direct3d9_cards(listed_cards(), "");
}

void remember_opengl_es(const Paths& paths, bool runs) {
  auto ini = read_ini(ini_path(paths));
  ini["opengl_es_cards"] = direct3d9_cards(listed_cards(), "");
  ini["opengl_es"] = runs ? "yes" : "";
  write_ini(ini_path(paths), ini);
  g_opengl_es = runs;
}

void ask_opengl_es(const Paths& paths) {
  if (!opengl_es_asked(paths)) remember_opengl_es(paths, opengl_es3_driver(paths.exe));
}

bool no_directx10_card() {
  static const bool none = every_card_lacks_directx10(known_cards(), in_system32(L"dxgi.dll"));
  return none;
}

std::wstring direct3d9_held_back(const Paths& paths) {
  auto ini = read_ini(ini_path(paths));
  if (ini["d3d9_failed_kind"].empty() || ini["d3d9_failed_build"] != roblox_build(paths) ||
      !direct3d9_same_cards(ini["d3d9_failed_cards"], ini["d3d9_failed_gpu"], listed_cards()))
    return {};
  const std::string reason = ini["d3d9_failed_reason"];
  return reason.empty() ? L"Direct3D 9 failed" : widen(reason);
}

bool runs_direct3d9(const Settings& launch) {
  if (!kDirect3D9Included) return false;
  const std::wstring forced = forced_backend();
  if (!forced.empty()) return forced == L"direct3d9";
  if (os_info().xp()) return !opengl_backend(launch.backend) || launch.angle || !opengl_es_known();
  return launch.backend == L"direct3d9" ||
         (!uses_vulkan(launch.backend) && !(launch.angle && launch.warp) && no_directx10_card());
}

bool direct3d9_chosen(const Paths& paths) {
  return !backend_forced() && runs_direct3d9(launch_settings(load_settings(paths), vulkan_installed()));
}

Settings without_direct3d9(const Settings& launch) {
  Settings s = launch;
  const bool warp = !opengl_es_runs() && in_system32(L"d3d11.dll");
  if (opengl_es_runs() || warp) s.backend = L"opengl";
  if (os_info().xp()) s.angle = s.warp = false;
  if (warp) s.angle = s.warp = true;
  return s;
}

void direct3d9_worked(const Paths& paths) {
  if (direct3d9_held_back(paths).empty() || !direct3d9_chosen(paths) ||
      without_direct3d9(launch_settings(load_settings(paths), vulkan_installed())).backend != L"direct3d9")
    return;
  auto ini = read_ini(ini_path(paths));
  forget_direct3d9_failure(&ini);
  write_ini(ini_path(paths), ini);
}

Direct3D9Next direct3d9_after_exit(const Paths& paths, DWORD pid, bool window_seen, const FILETIME& launched,
                                   std::wstring* message) {
  const std::wstring path = direct3d9_failure_path(paths);
  Direct3D9Failure failure;
  const bool found = parse_direct3d9_failure(read_all(path), &failure) && failure.pid == pid;
  if (found) {
    append_direct3d9_record(paths, failure, launched);
    DeleteFileW(path.c_str());
  }
  if (!found) {
    failure = {};
    failure.kind = "unknown";
    failure.reason = "it stopped without a failure record";
  }
  if (found && direct3d9_failure_lasts(failure.kind, window_seen)) remember_direct3d9_failure(paths, failure);
  if (os_info().xp()) ask_opengl_es(paths);
  *message = direct3d9_message(failure, os_info().xp() && !opengl_es_runs());
  return direct3d9_next(failure.kind, opengl_es_runs(), in_system32(L"d3d11.dll"));
}

bool direct3d9_crashed(const Paths& paths, DWORD pid) {
  Direct3D9Failure failure;
  return parse_direct3d9_failure(read_all(direct3d9_failure_path(paths)), &failure) && failure.pid == pid && failure.kind == "crash";
}

bool show_direct3d9_record(const Paths& paths, DWORD pid, const FILETIME& launched, std::wstring* message) {
  const std::wstring path = direct3d9_failure_path(paths);
  Direct3D9Failure failure;
  if (!parse_direct3d9_failure(read_all(path), &failure) || failure.pid != pid) return false;
  if (message) *message = direct3d9_message(failure, false);
  if (!append_direct3d9_record(paths, failure, launched)) return false;
  DeleteFileW(path.c_str());
  return true;
}

void apply_launch_settings(const Paths& paths, bool vulkan_driver) {
  const Settings saved = load_settings(paths);
  const std::wstring pick = fullscreen_pick_path(paths), claimed = pick + L".applying";
  if (MoveFileExW(pick.c_str(), claimed.c_str(), MOVEFILE_REPLACE_EXISTING)) {
    const std::string picked = read_all(claimed);
    if ((picked != "on" && picked != "off") || write_fullscreen(paths, picked == "on", saved.width, saved.height))
      DeleteFileW(claimed.c_str());
    else
      MoveFileExW(claimed.c_str(), pick.c_str(), 0);
  }
  const bool xp = os_info().xp();
  if (xp && opengl_backend(saved.backend) && !saved.angle) ask_opengl_es(paths);
  Settings s = launch_settings(saved, vulkan_driver);
  request_gpu(s.gpu);
  const bool forced = backend_forced();
  if (!forced && runs_direct3d9(s)) s.backend = L"direct3d9";
  if (!forced && s.backend == L"direct3d9" && !direct3d9_held_back(paths).empty()) s = without_direct3d9(s);
  if (!forced && (s.backend != saved.backend || !kDirect3D9Included || xp)) SetEnvironmentVariableW(L"BLOX7_GRAPHICS_BACKEND", s.backend.c_str());
  const bool angle_forced = GetEnvironmentVariableW(L"BLOX7_ANGLE", nullptr, 0) > 1;
  if (xp) SetEnvironmentVariableW(L"BLOX7_ANGLE", L"off");
  else if (s.angle && !angle_forced && (s.backend == L"opengl" || s.backend == L"gles"))
    SetEnvironmentVariableW(L"BLOX7_ANGLE", s.warp ? L"warp" : L"on");
  SetEnvironmentVariableW(L"BLOX7_ETC2_STORAGE", s.textures == L"uncompressed" ? L"decoded" : s.textures == L"compressed" ? L"bc" : L"auto");
  own_flags(paths, s);
  apply_quality(paths, s);
  bool chosen = false;
  const bool no_ssao = uses_vulkan(s.backend) && chosen_option(s, *control_of("ssao"), &chosen) == "off";
  SetEnvironmentVariableW(L"BLOX7_CLIENT_SETTINGS_PATCHES_JSON",
                          no_ssao ? L"{\"FStringFRMLockstepProfileOverride\":{\"SSAO\":{\"0-21\":0}}}" : nullptr);
  SetEnvironmentVariableW(L"BLOX7_VULKAN_DEVICE", s.gpu.empty() ? nullptr : s.gpu.c_str());
  SetEnvironmentVariableW(L"BLOX7_SCREENSHOTS_DIR", s.screenshots_dir.empty() && !xp ? nullptr : capture_folder(s, false).c_str());
  SetEnvironmentVariableW(L"BLOX7_VIDEOS_DIR", s.videos_dir.empty() && !xp ? nullptr : capture_folder(s, true).c_str());
  SetEnvironmentVariableW(L"BLOX7_VIDEO_ENCODER", s.capture_processor || xp ? L"software" : nullptr);
  const wchar_t* driver = nullptr;
  if (s.gpu.rfind(L"10de:", 0) == 0) driver = L"*nv-vk*";
  else if (s.gpu.rfind(L"8086:", 0) == 0) driver = L"*igvk*";
  else if (s.gpu.rfind(L"1002:", 0) == 0) driver = L"*amd*";
  SetEnvironmentVariableW(L"VK_LOADER_DRIVERS_SELECT", driver);
  SetEnvironmentVariableW(L"BLOX7_FULLSCREEN_REFRESH",
                          s.refresh_rate > 0 ? std::to_wstring(s.refresh_rate).c_str() : nullptr);
  const Phone* phone = find_phone(s.device);
  SetEnvironmentVariableW(L"BLOX7_USER_AGENT", phone ? widen(phone_user_agent(*phone)).c_str() : nullptr);

  const bool direct3d9 = runs_direct3d9(s), effects = direct3d9 || uses_vulkan(s.backend);
  Settings fx = s;
  if (fx.effects != L"custom") effects_preset(&fx, fx.effects);
  const bool tuned = fx.sharpen > 0 || fx.vibrance != 0 || fx.contrast != 1 || fx.brightness != 0 || fx.fxaa;
  if (effects && (tuned || !fx.shader.empty())) {
    wchar_t value[160];
    std::swprintf(value, 160, L"sharpen=%.2f,vibrance=%.2f,contrast=%.2f,brightness=%.2f,fxaa=%d", fx.sharpen, fx.vibrance,
                  fx.contrast, fx.brightness, fx.fxaa ? 1 : 0);
    SetEnvironmentVariableW(L"BLOX7_POST_FX", value);
  } else {
    SetEnvironmentVariableW(L"BLOX7_POST_FX", nullptr);
  }
  std::wstring compiled;
  if (effects && !fx.shader.empty()) {
    bool rebuilt = false;
    if (refresh_shader(paths, fx.shader, direct3d9, &rebuilt).empty()) compiled = widen(posix_path(built_shader(paths, direct3d9)));
  }
  SetEnvironmentVariableW(L"BLOX7_POST_SHADER", compiled.empty() ? nullptr : compiled.c_str());

  const auto export_file = [](const wchar_t* variable, const std::wstring& file) {
    const std::string path = GetFileAttributesW(file.c_str()) == INVALID_FILE_ATTRIBUTES ? std::string() : posix_path(file);
    SetEnvironmentVariableW(variable, path.empty() ? nullptr : widen(path).c_str());
  };
  export_file(L"BLOX7_MODS_DIR", mods_folder(paths));
  export_file(L"BLOX7_CURSOR_ARROW_FILE", s.cursor_arrow);
  export_file(L"BLOX7_CURSOR_HAND_FILE", s.cursor_hand);
  export_file(L"BLOX7_FONT_FILE", s.font);
  SetEnvironmentVariableW(L"BLOX7_WIN_TITLE", s.window_title.empty() ? nullptr : s.window_title.c_str());
  const std::wstring icon = paths.home + L"\\window-icon";
  if (!s.window_icon.empty() && save_window_icon(s.window_icon, icon).empty())
    SetEnvironmentVariableW(L"BLOX7_WINDOW_ICON_FILE", widen(posix_path(icon + L".png")).c_str());
  if (s.aero_off && os_info().aero()) {
    using EnableComposition = HRESULT(WINAPI*)(UINT);
    HMODULE dwm = system_library(L"dwmapi.dll");
    const auto enable = dwm ? reinterpret_cast<EnableComposition>(GetProcAddress(dwm, "DwmEnableComposition")) : nullptr;
    if (enable) enable(0);
  }
}

std::wstring refresh_shader(const Paths& paths, const std::wstring& source, bool direct3d9, bool* rebuilt) {
  *rebuilt = false;
  WIN32_FILE_ATTRIBUTE_DATA from{};
  if (!GetFileAttributesExW(source.c_str(), GetFileExInfoStandard, &from)) return L"The shader file is gone.";
  if (GetFileAttributesW(built_shader(paths, direct3d9).c_str()) != INVALID_FILE_ATTRIBUTES &&
      read_all(built_shader_note(paths)) == built_shader_from(source, from.ftLastWriteTime, direct3d9))
    return {};
  const std::wstring error = compile_shader(paths, source, direct3d9);
  *rebuilt = error.empty();
  return error;
}

std::wstring compile_shader(const Paths& paths, const std::wstring& source, bool direct3d9) {
  const std::wstring name = direct3d9 ? L"b7shaders" : L"glslc", folder = paths.runtime + L"\\bin\\", compiler = folder + name + L".exe";
  if (GetFileAttributesW(compiler.c_str()) == INVALID_FILE_ATTRIBUTES) return name + L".exe is missing from the Blox7 runtime.";
  WIN32_FILE_ATTRIBUTE_DATA from{};
  if (!GetFileAttributesExW(source.c_str(), GetFileExInfoStandard, &from)) return L"The shader file is gone.";
  const std::wstring built = built_shader(paths, direct3d9), fresh = built + L".new", note = built_shader_note(paths);
  DeleteFileW(note.c_str());
  std::wstring command = L"\"" + compiler + L"\" ";
  command += direct3d9 ? L"effect \"" + source + L"\" \"" + fresh + L"\" \"" + folder + L"d3dcompiler_47.dll\""
                       : L"-O --target-env=vulkan1.0 -fshader-stage=frag \"" + source + L"\" -o \"" + fresh + L"\"";
  SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
  HANDLE reader = nullptr, writer = nullptr;
  if (!CreatePipe(&reader, &writer, &inherit, 0)) return L"Blox7 couldn't start " + name + L".";
  SetHandleInformation(reader, HANDLE_FLAG_INHERIT, 0);
  STARTUPINFOW startup{};
  startup.cb = sizeof startup;
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdOutput = writer;
  startup.hStdError = writer;
  PROCESS_INFORMATION process{};
  const BOOL started =
      CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
  CloseHandle(writer);
  if (!started) {
    CloseHandle(reader);
    return L"Blox7 couldn't start " + name + L".";
  }
  std::string output;
  char buffer[4096];
  DWORD got = 0;
  while (ReadFile(reader, buffer, sizeof buffer, &got, nullptr) && got) output.append(buffer, got);
  CloseHandle(reader);
  WaitForSingleObject(process.hProcess, 30000);
  DWORD code = 1;
  GetExitCodeProcess(process.hProcess, &code);
  CloseHandle(process.hProcess);
  CloseHandle(process.hThread);
  if (code == 0)
    return MoveFileExW(fresh.c_str(), built.c_str(), MOVEFILE_REPLACE_EXISTING) &&
                   write_all(note, built_shader_from(source, from.ftLastWriteTime, direct3d9))
               ? std::wstring()
               : L"Blox7 couldn't save the compiled shader.";
  DeleteFileW(fresh.c_str());
  if (code == 0xC0000135) return name + L" needs the Universal C Runtime (Windows Update KB2999226).";
  std::string first;
  for (const std::string& line : split_lines(output))
    if (line.find("error") != std::string::npos) {
      first = line;
      break;
    }
  if (first.empty()) first = output.empty() ? narrow(name) + " failed." : split_lines(output).front();
  const std::string file = narrow(source);
  if (first.rfind(file + ":", 0) == 0) first = "line " + first.substr(file.size() + 1);
  return widen(first);
}

std::vector<int> refresh_rates() {
  std::vector<int> rates;
  DEVMODEW current{};
  current.dmSize = sizeof current;
  if (!EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &current)) return rates;
  DEVMODEW mode{};
  mode.dmSize = sizeof mode;
  for (DWORD i = 0; EnumDisplaySettingsW(nullptr, i, &mode); ++i) {
    if (mode.dmPelsWidth != current.dmPelsWidth || mode.dmPelsHeight != current.dmPelsHeight || mode.dmDisplayFrequency <= 1)
      continue;
    const int hz = static_cast<int>(mode.dmDisplayFrequency);
    if (std::find(rates.begin(), rates.end(), hz) == rates.end()) rates.push_back(hz);
  }
  std::sort(rates.begin(), rates.end());
  return rates;
}

std::vector<FastFlag> load_fast_flags(const Paths& paths) {
  const auto ledger = read_ledger(paths);
  std::vector<FastFlag> flags;
  for (const auto& [name, raw] : read_flags(read_text(fflags_path(paths)))) {
    const auto owned = ledger.find(name);
    const bool managed = owned != ledger.end();
    flags.push_back({widen(name), shown_value(raw), managed, managed ? owner_label(owned->second.owner) : L"",
                     managed && !owned->second.prior.empty()});
  }
  return flags;
}

std::wstring capture_folder(const Settings& s, bool videos) {
  const std::wstring& chosen = videos ? s.videos_dir : s.screenshots_dir;
  if (!chosen.empty()) return chosen;
  static const GUID kPictures = {0x33E28130, 0x4E1E, 0x4676, {0x83, 0x5A, 0x98, 0x39, 0x5C, 0x3B, 0xC3, 0xBB}};
  static const GUID kVideos = {0x18989B1D, 0x99B5, 0x455B, {0x84, 0x1C, 0xAB, 0x7C, 0x74, 0xE4, 0xDD, 0xFC}};
  using FreeFn = void(WINAPI*)(LPVOID);
  static const auto free_memory = reinterpret_cast<FreeFn>(GetProcAddress(system_library(L"ole32.dll"), "CoTaskMemFree"));
  PWSTR known = nullptr;
  std::wstring folder;
  if (SUCCEEDED(SHGetKnownFolderPath(videos ? kVideos : kPictures, 0, nullptr, &known)) && known) folder = std::wstring(known) + L"\\Roblox";
  if (known && free_memory) free_memory(known);
  return folder;
}

SIZE capture_frame(SIZE game, const Settings& s) {
  const CaptureBox box = capture_box(s.capture_size);
  const double longer = std::max(game.cx, game.cy), shorter = std::min(game.cx, game.cy);
  if (longer <= 0 || shorter <= 0) return {0, 0};
  const double scale = std::min({1.0, box.longer / longer, box.shorter / shorter});
  return {static_cast<LONG>(std::lround(game.cx * scale)) & ~1L, static_cast<LONG>(std::lround(game.cy * scale)) & ~1L};
}

double capture_megabytes(SIZE game, const Settings& s) {
  const SIZE frame = capture_frame(game, s);
  const double area = static_cast<double>(frame.cx) * frame.cy;
  if (area <= 0) return 0;
  const double bits = s.capture_fps * std::pow(8294400.0 / area, 0.5) * capture_bits(s.capture_quality) / 1000.0 * area;
  return bits * 30 / 8 / 1e6;
}

std::wstring mods_folder(const Paths& paths) { return paths.home + L"\\mods"; }

std::wstring check_cursor(const std::wstring& file) {
  static constexpr wchar_t kPngOnly[] = L"Roblox only reads PNG cursors.";
  return with_image(file, [](IWICImagingFactory*, IWICBitmapDecoder* decoder) -> std::wstring {
    GUID format{};
    if (FAILED(decoder->GetContainerFormat(&format)) || format != kPngContainer) return kPngOnly;
    return {};
  }, [](const Picture& picture) -> std::wstring { return picture.png ? L"" : kPngOnly; });
}

std::wstring check_font(const std::wstring& file) {
  HANDLE handle = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  if (handle == INVALID_HANDLE_VALUE) return L"Blox7 can't open this file.";
  char head[4] = {};
  DWORD got = 0;
  ReadFile(handle, head, sizeof head, &got, nullptr);
  CloseHandle(handle);
  const bool font = got == sizeof head && (memcmp(head, "\0\1\0\0", 4) == 0 || memcmp(head, "OTTO", 4) == 0 ||
                                           memcmp(head, "true", 4) == 0);
  return font ? std::wstring() : L"That isn't a .ttf or .otf font.";
}

std::wstring check_icon(const std::wstring& file) {
  return with_image(file, [](IWICImagingFactory*, IWICBitmapDecoder* decoder) -> std::wstring {
    UINT frames = 0;
    return SUCCEEDED(decoder->GetFrameCount(&frames)) && frames > 0 ? std::wstring() : kUnreadable;
  }, [](const Picture&) { return std::wstring(); });
}

std::wstring hardware_video_encoder() {
  static const std::wstring found = [] {
    static const GUID kEncoders = {0xF79EAC7D, 0xE545, 0x4387, {0xBD, 0xEE, 0xD6, 0x47, 0xD7, 0xBD, 0xE4, 0x2A}};
    static const GUID kVideo = {0x73646976, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
    static const GUID kNv12 = {0x3231564E, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
    static const GUID kH264 = {0x34363248, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
    static const GUID kFriendlyName = {0x314FFBAE, 0x5B41, 0x4C95, {0x9C, 0x19, 0x4E, 0x7D, 0x58, 0x6F, 0xAC, 0xE3}};
    HMODULE mfplat = system_library(L"mfplat.dll");
    HMODULE ole = system_library(L"ole32.dll");
    using StartupFn = HRESULT(WINAPI*)(ULONG, DWORD);
    using ShutdownFn = HRESULT(WINAPI*)();
    using EnumFn = HRESULT(WINAPI*)(GUID, UINT32, const MFT_REGISTER_TYPE_INFO*, const MFT_REGISTER_TYPE_INFO*, IMFActivate***, UINT32*);
    using FreeFn = void(WINAPI*)(LPVOID);
    using InitFn = HRESULT(WINAPI*)(LPVOID, DWORD);
    using UninitFn = void(WINAPI*)();
    const auto startup = mfplat ? reinterpret_cast<StartupFn>(GetProcAddress(mfplat, "MFStartup")) : nullptr;
    const auto shutdown = mfplat ? reinterpret_cast<ShutdownFn>(GetProcAddress(mfplat, "MFShutdown")) : nullptr;
    const auto enumerate = mfplat ? reinterpret_cast<EnumFn>(GetProcAddress(mfplat, "MFTEnumEx")) : nullptr;
    const auto free_memory = ole ? reinterpret_cast<FreeFn>(GetProcAddress(ole, "CoTaskMemFree")) : nullptr;
    const auto init = ole ? reinterpret_cast<InitFn>(GetProcAddress(ole, "CoInitializeEx")) : nullptr;
    const auto uninit = ole ? reinterpret_cast<UninitFn>(GetProcAddress(ole, "CoUninitialize")) : nullptr;
    std::wstring name;
    if (!startup || !shutdown || !enumerate || !free_memory || !init || !uninit) return name;
    const HRESULT com = init(nullptr, COINIT_APARTMENTTHREADED);
    if (SUCCEEDED(startup(MF_VERSION, MFSTARTUP_LITE))) {
      const MFT_REGISTER_TYPE_INFO in{kVideo, kNv12}, out{kVideo, kH264};
      IMFActivate** activates = nullptr;
      UINT32 count = 0;
      if (SUCCEEDED(enumerate(kEncoders, MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER, &in, &out, &activates, &count)) && activates) {
        for (UINT32 i = 0; i < count; ++i) {
          LPWSTR text = nullptr;
          UINT32 length = 0;
          if (name.empty() && SUCCEEDED(activates[i]->GetAllocatedString(kFriendlyName, &text, &length)) && text) name = text;
          if (text) free_memory(text);
          activates[i]->Release();
        }
        free_memory(activates);
      }
      shutdown();
    }
    if (SUCCEEDED(com)) uninit();
    return name;
  }();
  return found;
}

namespace {

long json_number(const std::string& text, size_t from, size_t to, const char* key) {
  const std::string needle = std::string("\"") + key + "\":";
  const size_t at = text.find(needle, from);
  return at == std::string::npos || at >= to ? 0 : atol(text.c_str() + at + needle.size());
}

bool json_true(const std::string& text, size_t from, size_t to, const char* key) {
  const std::string needle = std::string("\"") + key + "\":";
  const size_t at = text.find(needle, from);
  return at != std::string::npos && at < to && text.compare(at + needle.size(), 4, "true") == 0;
}

}  // namespace

SIZE startup_client_size(const Paths& paths, const Settings& s) {
  const std::string state = read_all(window_state_path(paths));
  const size_t configured = state.find("\"configured\"");
  const size_t configured_end = configured == std::string::npos ? configured : state.find('}', configured);
  const size_t windowed = state.find("\"windowed\"");
  const size_t windowed_end = windowed == std::string::npos ? windowed : state.find('}', windowed);
  const bool restored = configured != std::string::npos &&
                        json_number(state, configured, configured_end, "width") == s.width &&
                        json_number(state, configured, configured_end, "height") == s.height;
  LONG width = s.width, height = s.height;
  bool maximized = false;
  RECT where{};
  bool placed = false;
  if (restored && windowed != std::string::npos) {
    const long w = json_number(state, windowed, windowed_end, "width"), h = json_number(state, windowed, windowed_end, "height");
    if (w > 0 && h > 0) {
      width = w;
      height = h;
    }
    maximized = json_true(state, 0, state.size(), "maximized");
    if (json_true(state, windowed, windowed_end, "has_position")) {
      const long x = json_number(state, windowed, windowed_end, "x"), y = json_number(state, windowed, windowed_end, "y");
      where = {static_cast<LONG>(x), static_cast<LONG>(y), static_cast<LONG>(x + width), static_cast<LONG>(y + height)};
      placed = true;
    }
  }
  if (!s.fullscreen && !maximized) return {width, height};
  MONITORINFO info{};
  info.cbSize = sizeof info;
  const POINT origin{0, 0};
  const HMONITOR monitor = placed ? MonitorFromRect(&where, MONITOR_DEFAULTTOPRIMARY) : MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
  if (!GetMonitorInfoW(monitor, &info)) return {width, height};
  if (s.fullscreen) return {info.rcMonitor.right - info.rcMonitor.left, info.rcMonitor.bottom - info.rcMonitor.top};
  RECT frame{};
  AdjustWindowRectEx(&frame, WS_OVERLAPPEDWINDOW, FALSE, 0);
  const LONG caption = -frame.top - frame.bottom;
  return {info.rcWork.right - info.rcWork.left, info.rcWork.bottom - info.rcWork.top - caption};
}

SIZE scene_size(SIZE client, int tenths) {
  const double share = std::sqrt(std::clamp(tenths, 1, 10) / 10.0);
  return {std::max(1L, std::lround(client.cx * share)), std::max(1L, std::lround(client.cy * share))};
}

Settings launch_settings(const Settings& saved, bool vulkan_driver) {
  Settings s = saved;
  if (kDirect3D9Included && os_info().xp() && uses_vulkan(s.backend)) s.backend = L"direct3d9";
  else if ((!vulkan_driver && uses_vulkan(s.backend)) || vulkan_held_back(s)) s.backend = L"opengl";
  if (const auto filter = s.advanced.find("filter");
      filter != s.advanced.end() && lanczos_option(filter->second) && lanczos_too_slow(s.gpu))
    s.advanced.erase(filter);
  return s;
}

void own_flags(const Paths& paths, const Settings& launch) {
  HANDLE lock = CreateMutexW(nullptr, FALSE, L"Local\\Blox7.Flags");
  if (lock) WaitForSingleObject(lock, 10000);
  own_flags_now(paths, launch, startup_client_size(paths, launch));
  if (lock) {
    ReleaseMutex(lock);
    CloseHandle(lock);
  }
}

std::vector<PresetChoice> preset_choices() {
  std::vector<PresetChoice> choices;
  for (const Preset& p : presets()) choices.push_back({widen(p.id), p.label});
  return choices;
}

std::wstring preset_label(const std::wstring& id) { return preset_of(id).label; }

std::vector<AdvancedControl> advanced_controls(const Settings& s) {
  const bool no_lanczos = lanczos_too_slow(s.gpu);
  std::vector<AdvancedControl> views;
  for (const Control& control : controls()) {
    AdvancedControl view{control.id, control.group, control.label, control.renderers == kOnVulkan, {}};
    for (const Option& option : control.options)
      if (!no_lanczos || std::string(control.id) != "filter" || !lanczos_option(option.id))
        view.options.push_back({option.id, option.label});
    views.push_back(std::move(view));
  }
  return views;
}

std::wstring advanced_default(const Settings& s, const std::string& id) {
  const Control* control = control_of(id);
  if (!control) return {};
  if (id == "filter") return effective_resolution(s) >= 2 && effective_resolution(s) <= 8 ? L"Crisp" : L"";
  for (const auto& [name, option] : preset_of(s.quality).defaults)
    if (name == id)
      if (const Option* found = option_of(*control, option)) return found->label;
  return {};
}

int effective_resolution(const Settings& s) { return s.resolution != 0 ? s.resolution : preset_of(s.quality).resolution; }

bool quality_locked(const Settings& s) {
  bool chosen = false;
  return !chosen_option(s, *control_of("quality"), &chosen).empty();
}

bool advanced_in_use(const Settings& s) {
  return std::any_of(s.advanced.begin(), s.advanced.end(), [](const auto& entry) { return !entry.second.empty(); });
}

std::wstring owner_message(const std::wstring& owner) {
  if (owner == L"Resolution") return L"Resolution sets this flag. Change it under Graphics.";
  if (owner == L"Advanced") return L"Advanced graphics sets this flag. Set it to Auto first.";
  if (owner == L"Captures") return L"Captures sets this flag. Change it on the Captures tab.";
  if (owner == L"Direct3D 9") return L"Direct3D 9 sets this flag while it runs Roblox.";
  return owner + L" sets this flag. Change the preset first.";
}

std::wstring check_fast_flag(const std::wstring& name, std::wstring* value, const Settings& pending) {
  const FlagKind kind = flag_kind(name);
  if (kind == FlagKind::kNone) return L"Flag names start with FFlag, FInt, FString or FLog.";
  const std::string plain = narrow(name);
  const Settings launch = launch_settings(pending, vulkan_installed());
  if (forced_flag(plain)) return L"Blox7 sets this flag itself, so it can't be added.";
  for (const Wanted& wanted : wanted_flags(launch, {1920, 1080}))
    if (wanted.name == plain) return owner_message(owner_label(wanted.owner));
  std::wstring v = trimmed_wide(*value);
  if (kind == FlagKind::kFlag) {
    std::wstring lower = v;
    for (wchar_t& ch : lower) ch = static_cast<wchar_t>(towlower(ch));
    if (lower == L"true" || lower == L"1" || lower == L"yes" || lower == L"on") v = L"True";
    else if (lower == L"false" || lower == L"0" || lower == L"no" || lower == L"off") v = L"False";
    else return L"This flag takes True or False.";
  } else if (kind == FlagKind::kInt || kind == FlagKind::kLog) {
    const size_t digits = v.size() - (!v.empty() && v[0] == L'-' ? 1 : 0);
    if (digits == 0 || digits > 18 || v.find_first_not_of(L"0123456789", v[0] == L'-' ? 1 : 0) != std::wstring::npos)
      return L"This flag takes a whole number.";
  } else {
    for (const wchar_t ch : v)
      if (ch < 0x20) return L"The value can't contain tabs or line breaks.";
  }
  *value = v;
  return {};
}

std::wstring save_fast_flags(const Paths& paths, const std::vector<FastFlag>& flags) {
  const std::wstring file = fflags_path(paths);
  const auto current = read_flags(read_text(file));
  auto ledger = read_ledger(paths);
  const auto old_ledger = ledger;
  std::vector<std::pair<std::string, std::string>> out;
  for (const FastFlag& flag : flags) {
    const std::string name = narrow(flag.name);
    if (flag.managed) {
      if (const auto owned = ledger.find(name); owned != ledger.end() && !flag.replaced) owned->second.prior.clear();
      for (const auto& entry : current)
        if (entry.first == name) out.push_back(entry);
      continue;
    }
    const FlagKind kind = flag_kind(flag.name);
    out.emplace_back(name, kind == FlagKind::kInt || kind == FlagKind::kLog ? narrow(flag.value) : json_string(flag.value));
  }
  if (ledger != old_ledger && !write_ledger(paths, ledger)) return L"cannot write " + ledger_path(paths);
  make_parent(file);
  return write_all(file, write_flags(out)) ? std::wstring() : L"cannot write " + file;
}

int reset_fast_flags(std::vector<FastFlag>* flags) {
  int own = 0;
  for (FastFlag& flag : *flags) {
    own += !flag.managed || flag.replaced;
    flag.replaced = false;
  }
  flags->erase(std::remove_if(flags->begin(), flags->end(), [](const FastFlag& flag) { return !flag.managed; }), flags->end());
  return own;
}

std::wstring import_fast_flags(const std::wstring& file, std::vector<FastFlag>* flags, const Settings& pending, bool* failed) {
  const auto entries = read_flags(read_text(file));
  *failed = entries.empty();
  if (entries.empty()) return L"No flags in that file.";
  int added = 0, changed = 0, skipped = 0;
  for (const auto& [name, raw] : entries) {
    const std::wstring wide_name = widen(name);
    std::wstring value = shown_value(raw);
    if (!check_fast_flag(wide_name, &value, pending).empty()) {
      ++skipped;
      continue;
    }
    auto found = std::find_if(flags->begin(), flags->end(), [&](const FastFlag& flag) { return flag.name == wide_name; });
    if (found == flags->end()) {
      flags->push_back({wide_name, value, false, {}});
      ++added;
    } else if (found->managed) {
      ++skipped;
    } else if (found->value != value) {
      found->value = value;
      ++changed;
    }
  }
  std::wstring summary = L"Imported " + std::to_wstring(added) + L" new, " + std::to_wstring(changed) + L" changed";
  if (skipped) summary += L", skipped " + std::to_wstring(skipped);
  return summary + L".";
}

std::wstring export_fast_flags(const std::wstring& file, const std::vector<FastFlag>& flags) {
  std::vector<std::pair<std::string, std::string>> out;
  for (const FastFlag& flag : flags) {
    if (flag.managed) continue;
    const FlagKind kind = flag_kind(flag.name);
    out.emplace_back(narrow(flag.name),
                     kind == FlagKind::kInt || kind == FlagKind::kLog ? narrow(flag.value) : json_string(flag.value));
  }
  return write_all(file, write_flags(out)) ? std::wstring() : L"Can't write " + file + L".";
}

std::vector<DeviceChoice> device_choices() {
  std::vector<DeviceChoice> choices{
      {L"mobile-s22-ultra", L"Samsung Galaxy S22 Ultra", L"Exynos 2200", DeviceKind::kPhone}};
  for (const Phone& phone : kPhones) {
    std::wstring soc = widen(phone.soc);
    if (const size_t cut = soc.find(L" for "); cut != std::wstring::npos) soc.erase(cut);
    choices.push_back({phone.id, phone.name, soc, DeviceKind::kPhone});
  }
  choices.push_back({L"pc-windows-11", widen(windows_name()) + L" PC", L"Mouse and keyboard", DeviceKind::kPc});
  return choices;
}

std::vector<GpuChoice> gpu_choices() {
  std::vector<GpuChoice> gpus;
  HDEVINFO set = SetupDiGetClassDevsW(&GUID_DEVCLASS_DISPLAY, nullptr, nullptr, DIGCF_PRESENT);
  if (set == INVALID_HANDLE_VALUE) return gpus;
  SP_DEVINFO_DATA device{};
  device.cbSize = sizeof device;
  for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &device); ++i) {
    ULONG status = 0, problem = 0;
    wchar_t hardware[512] = L"", description[256] = L"";
    unsigned vendor = 0, id = 0;
    if (CM_Get_DevNode_Status(&status, &problem, device.DevInst, 0) != CR_SUCCESS || !(status & DN_STARTED) ||
        !SetupDiGetDeviceRegistryPropertyW(set, &device, SPDRP_HARDWAREID, nullptr, reinterpret_cast<BYTE*>(hardware),
                                           sizeof hardware - sizeof(wchar_t), nullptr) ||
        std::swscanf(hardware, L"PCI\\VEN_%4x&DEV_%4x", &vendor, &id) != 2 ||
        !SetupDiGetDeviceRegistryPropertyW(set, &device, SPDRP_DEVICEDESC, nullptr, reinterpret_cast<BYTE*>(description),
                                           sizeof description - sizeof(wchar_t), nullptr))
      continue;
    wchar_t key[16];
    std::swprintf(key, 16, L"%04x:%04x", vendor, id);
    if (std::none_of(gpus.begin(), gpus.end(), [&](const GpuChoice& gpu) { return gpu.id == key; }))
      gpus.push_back({key, description, short_gpu_name(description)});
  }
  SetupDiDestroyDeviceInfoList(set);
  return gpus;
}

namespace {

struct AdapterDriver {
  std::wstring id;
  bool modded = false;
};

bool newer_than_windows7_drivers(UINT vendor, const LARGE_INTEGER& version) {
  const int major = HIWORD(version.HighPart), build = HIWORD(version.LowPart), revision = LOWORD(version.LowPart);
  if (vendor == 0x10de) return (build - 10) * 10000 + revision >= 48000;
  if (vendor == 0x1002) return major >= 30;
  return false;
}

std::vector<AdapterDriver> adapter_drivers() {
  std::vector<AdapterDriver> adapters;
  HMODULE dxgi = system_library(L"dxgi.dll");
  using CreateFactory = HRESULT(WINAPI*)(REFIID, void**);
  const auto create = dxgi ? reinterpret_cast<CreateFactory>(GetProcAddress(dxgi, "CreateDXGIFactory1")) : nullptr;
  IDXGIFactory1* factory = nullptr;
  if (!create || FAILED(create(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))) return adapters;
  IDXGIAdapter1* adapter = nullptr;
  for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
    DXGI_ADAPTER_DESC1 desc{};
    LARGE_INTEGER version{};
    if (SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
        (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &version)) ||
         SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(ID3D10Device), &version)))) {
      wchar_t id[16];
      std::swprintf(id, 16, L"%04x:%04x", desc.VendorId, desc.DeviceId);
      adapters.push_back({id, newer_than_windows7_drivers(desc.VendorId, version)});
    }
    adapter->Release();
  }
  factory->Release();
  return adapters;
}

std::vector<std::wstring> render_adapters() {
  std::vector<std::wstring> ids;
  HMODULE dxgi = system_library(L"dxgi.dll");
  using CreateFactory = HRESULT(WINAPI*)(REFIID, void**);
  const auto create = dxgi ? reinterpret_cast<CreateFactory>(GetProcAddress(dxgi, "CreateDXGIFactory1")) : nullptr;
  IDXGIFactory1* factory = nullptr;
  if (!create || FAILED(create(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))) return ids;
  IDXGIAdapter1* adapter = nullptr;
  for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
    DXGI_ADAPTER_DESC1 desc{};
    if (SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
      wchar_t id[16];
      std::swprintf(id, 16, L"%04x:%04x", desc.VendorId, desc.DeviceId);
      ids.push_back(id);
    }
    adapter->Release();
  }
  factory->Release();
  return ids;
}

bool shared_math_unit(const std::wstring& id) {
  static const unsigned kDevices[] = {0x2972, 0x2982, 0x2992, 0x29a2, 0x2a02, 0x2a12, 0x2a42, 0x2e02,
                                      0x2e12, 0x2e22, 0x2e32, 0x2e42, 0x2e92, 0x0042, 0x0046};
  unsigned vendor = 0, device = 0;
  return std::swscanf(id.c_str(), L"%4x:%4x", &vendor, &device) == 2 && vendor == 0x8086 &&
         std::find(std::begin(kDevices), std::end(kDevices), device) != std::end(kDevices);
}

}  // namespace

bool modded_driver(const std::wstring& gpu) {
  if (os_info().major != 6) return false;
  static const std::vector<AdapterDriver> adapters = adapter_drivers();
  const bool present = std::any_of(adapters.begin(), adapters.end(),
                                   [&gpu](const AdapterDriver& adapter) { return adapter.id == gpu; });
  return std::any_of(adapters.begin(), adapters.end(),
                     [&](const AdapterDriver& adapter) { return adapter.modded && (!present || adapter.id == gpu); });
}

bool lanczos_too_slow(const std::wstring& gpu, const std::vector<std::wstring>& adapters) {
  if (std::find(adapters.begin(), adapters.end(), gpu) != adapters.end()) return shared_math_unit(gpu);
  return !adapters.empty() && std::all_of(adapters.begin(), adapters.end(), shared_math_unit);
}

bool lanczos_too_slow(const std::wstring& gpu) {
  static const std::vector<std::wstring> adapters = render_adapters();
  return lanczos_too_slow(gpu, adapters);
}

bool uses_vulkan(const std::wstring& backend) {
  return backend == L"direct-vulkan" || backend == L"vulkan" || backend == L"native-vulkan";
}

bool vulkan_held_back(const Settings& s) {
  return uses_vulkan(s.backend) &&
         !s.vulkan_on_modded_driver && modded_driver(s.gpu);
}

}  // namespace blox7
