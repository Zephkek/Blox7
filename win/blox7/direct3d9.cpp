#include "blox7.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <iterator>

#include "forced_flags.h"

namespace blox7 {
namespace {

constexpr char kHeader[] = "blox7 direct3d9 failure 1";

bool take(const std::string& line, const char* key, std::string* value) {
  const size_t n = std::char_traits<char>::length(key);
  if (line.size() < n + 1 || line.compare(0, n, key) != 0 || line[n] != ':') return false;
  const size_t from = line.find_first_not_of(' ', n + 1);
  *value = from == std::string::npos ? std::string() : line.substr(from);
  return true;
}

std::wstring wide(const std::string& text) {
  if (text.empty()) return {};
  const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  std::wstring out(static_cast<size_t>(size > 0 ? size : 0), L'\0');
  if (size > 0) MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
  return out;
}

}  // namespace

bool parse_direct3d9_failure(const std::string& text, Direct3D9Failure* failure) {
  *failure = {};
  bool header = false;
  size_t at = 0;
  while (at < text.size()) {
    const size_t end = text.find('\n', at);
    std::string line = text.substr(at, end == std::string::npos ? std::string::npos : end - at);
    at = end == std::string::npos ? text.size() : end + 1;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (!header) {
      if (line != kHeader) return false;
      header = true;
      continue;
    }
    if (line.empty()) {
      failure->detail = text.substr(at);
      break;
    }
    std::string value;
    if (take(line, "pid", &value)) failure->pid = static_cast<DWORD>(std::strtoul(value.c_str(), nullptr, 10));
    else if (take(line, "kind", &value)) failure->kind = value;
    else if (take(line, "gpu", &value)) failure->gpu = value;
    else if (take(line, "driver", &value)) failure->driver = value;
    else if (take(line, "reason", &value)) failure->reason = value;
  }
  return header && !failure->kind.empty();
}

bool forced_flag(const std::string& name) {
  return std::find(std::begin(kForcedFlags), std::end(kForcedFlags), name) != std::end(kForcedFlags);
}

bool every_card_lacks_directx10(const std::vector<GraphicsCard>& cards, bool dxgi_present) {
  return !cards.empty() && std::all_of(cards.begin(), cards.end(), [&](const GraphicsCard& card) {
    return card.has_driver && (card.too_old || !dxgi_present);
  });
}

Direct3D9Next direct3d9_next(const std::string& kind, bool directx10_card, bool direct3d11_runtime) {
  if (kind == "lost") return Direct3D9Next::kMessage;
  if (directx10_card) return Direct3D9Next::kOpenGlEs;
  if (kind == "memory") return Direct3D9Next::kMessage;
  if (direct3d11_runtime) return Direct3D9Next::kWarp;
  return Direct3D9Next::kMessage;
}

bool direct3d9_failure_lasts(const std::string& kind, bool window_seen) {
  if (kind == "bridge" || kind == "refused" || kind == "create") return true;
  return !window_seen && (kind == "terminate" || kind == "abort" || kind == "crash");
}

std::string direct3d9_cards(const std::vector<GraphicsCard>& cards, const std::string& gpu) {
  std::vector<std::string> named, all;
  for (const GraphicsCard& card : cards) {
    char id[16];
    std::snprintf(id, sizeof id, "%04x:%04x", card.vendor, card.device);
    all.push_back(card.version.empty() ? id : std::string(id) + " " + narrow(card.version));
    if (gpu == id) named.push_back(all.back());
  }
  std::vector<std::string>& list = named.empty() ? all : named;
  std::sort(list.begin(), list.end());
  std::string text;
  for (const std::string& card : list) text += (text.empty() ? "" : ", ") + card;
  return text;
}

bool direct3d9_same_cards(const std::string& remembered, const std::string& gpu, const std::vector<GraphicsCard>& cards) {
  return !remembered.empty() && remembered == direct3d9_cards(cards, gpu);
}

std::vector<std::string> direct3d9_log_lines(const Direct3D9Failure& failure, const std::vector<std::string>& session_lines) {
  std::vector<std::string> said;
  for (const std::string& line : session_lines)
    if (line.find("[d3d9] previous run") == std::string::npos) said.push_back(line);
  const auto shown = [&](const std::string& text) {
    return std::any_of(said.begin(), said.end(), [&](const std::string& line) { return line.find(text) != std::string::npos; });
  };
  std::vector<std::string> lines;
  if (!failure.reason.empty() && !shown(failure.reason)) lines.push_back("[d3d9] " + failure.kind + ": " + failure.reason);
  size_t at = 0;
  while (at < failure.detail.size()) {
    const size_t end = failure.detail.find('\n', at);
    std::string line = failure.detail.substr(at, end == std::string::npos ? std::string::npos : end - at);
    at = end == std::string::npos ? failure.detail.size() : end + 1;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line == "log:") break;
    for (const char* key : {"last call:", "last hresult:", "in call:", "thread:", "session:"}) {
      if (line.rfind(key, 0) != 0) continue;
      if (!shown(line)) lines.push_back("[d3d9] " + line);
      break;
    }
  }
  return lines;
}

std::string direct3d9_plain_reason(std::string said) {
  for (bool again = true; again;) {
    again = false;
    for (const std::string lead : {"Roblox couldn't start Direct3D 9: ", "Direct3D 9 device creation failed: ", "Direct3D 9 refused: "})
      if (said.starts_with(lead)) {
        said.erase(0, lead.size());
        again = true;
      }
    const size_t colon = said.find(": ");
    const std::string call = said.substr(0, said.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_"));
    if (call.find('_') != std::string::npos && colon != std::string::npos) {
      said.erase(0, colon + 2);
      again = true;
    }
  }
  for (const char* lacking : {"the graphics card lacks ", "the graphics card only runs vertex shaders in software"})
    if (said.starts_with(lacking)) return kCardTooOld;
  for (const char* none : {"the graphics driver has no 3D acceleration", "Direct3D 9 gave a reference or software device",
                           "Direct3D 9 sees no display adapter"})
    if (said.starts_with(none)) return kDriverHasNo3d;
  const std::string twice = "building the device again failed: ";
  if (const size_t at = said.find(twice); at != std::string::npos) said.erase(at, twice.size());
  const size_t scope = said.find("::");
  const size_t in = scope == std::string::npos ? scope : said.rfind(" in ", scope);
  if (in != std::string::npos && said.find(" at ", scope) != std::string::npos) said.erase(in);
  for (size_t at; (at = said.find("Exception: ")) != std::string::npos;) {
    const size_t word = said.rfind(' ', at) + 1;
    said.erase(word, at + 11 - word);
  }
  while (!said.empty() && (said.back() == '.' || said.back() == '!' || said.back() == ' ')) said.pop_back();
  if (const size_t at = said.find("Cannot create device"); at != std::string::npos)
    said.replace(at, 20, "the graphics driver can't make a device");
  return said;
}

std::string crashed_module(const std::string& reason) {
  const size_t plus = reason.find("+0x");
  const size_t at = plus == std::string::npos ? plus : reason.rfind(" at ", plus);
  return at == std::string::npos ? std::string() : reason.substr(at + 4, plus - at - 4);
}

std::wstring direct3d9_message(const Direct3D9Failure& failure, bool windows_xp) {
  const std::string& kind = failure.kind;
  const std::wstring reason = wide(direct3d9_plain_reason(failure.reason));
  std::wstring message;
  if (kind == "lost") return L"Windows was locked while Direct3D 9 started. Start Roblox again.";
  if (kind == "memory") return L"The graphics card ran out of memory. A lower quality or resolution needs less of it.";
  const std::string module = kind == "crash" ? crashed_module(failure.reason) : std::string();
  if (!module.empty() && module != "b7d3d9.dll") message = L"Direct3D 9 crashed in " + wide(module) + L".";
  else if (kind == "terminate" || kind == "abort" || kind == "crash") message = L"Direct3D 9 crashed.";
  else if (kind == "build") message = L"Direct3D 9 can't run this version of Roblox yet.";
  else if (kind == "shaders") message = L"Direct3D 9 couldn't prepare the shaders for this version of Roblox.";
  else if (kind == "unknown" || reason.empty()) message = L"Direct3D 9 stopped without saying why.";
  else if (reason.starts_with(L"Direct3D 9 ")) message = reason + L".";
  else if (kind == "losses" || kind == "recreate") message = L"Direct3D 9 stopped: " + reason + L".";
  else message = L"Direct3D 9 can't run Roblox here: " + reason + L".";
  return windows_xp ? message + L" Windows XP has no other renderer." : message;
}

}  // namespace blox7
