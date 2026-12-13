#include "runtime/client_settings_patch.h"

#define JSON_NOEXCEPTION 1
#include <nlohmann/json.hpp>

#include <array>
#include <charconv>
#include <optional>

namespace blox7 {
namespace runtime {
namespace {

using Json = nlohmann::ordered_json;

constexpr std::string_view kLockstep = "FStringFRMLockstepProfileOverride";
constexpr int kLevels = 22;
constexpr std::string_view kPerLevel[] = {
    "FrameTime",     "Distance",     "BlockCount",     "Anisotropy",
    "SSAO",          "StepHill",     "MaxStepHill",    "ParticleSprite",
    "CloudSamples",  "ViewportFrames"};

using Levels = std::array<std::optional<Json>, kLevels>;

bool ParseLevel(std::string_view text, int *level) {
  const auto parsed =
      std::from_chars(text.data(), text.data() + text.size(), *level);
  return parsed.ec == std::errc() &&
         parsed.ptr == text.data() + text.size() && *level >= 0 &&
         *level < kLevels;
}

bool Expand(const Json &map, Levels *levels) {
  if (!map.is_object()) {
    return false;
  }
  for (const auto &[range, value] : map.items()) {
    if (!value.is_number()) {
      return false;
    }
    const std::string_view text(range);
    const std::size_t dash = text.find('-');
    int low = 0;
    int high = 0;
    if (!ParseLevel(text.substr(0, dash), &low) ||
        !ParseLevel(dash == std::string_view::npos ? text.substr(0, dash)
                                                   : text.substr(dash + 1),
                    &high) ||
        high < low) {
      return false;
    }
    for (int level = low; level <= high; ++level) {
      (*levels)[level] = value;
    }
  }
  return true;
}

bool PerLevel(std::string_view key) {
  for (const std::string_view name : kPerLevel) {
    if (key == name) {
      return true;
    }
  }
  return false;
}

std::string Patched(const Json &base_table, const Json &patch,
                    std::string *reason) {
  Json table = base_table;
  for (const auto &[key, value] : patch.items()) {
    if (!PerLevel(key)) {
      *reason = "unsupported key " + key;
      return {};
    }
    Levels levels;
    const auto existing = table.find(key);
    if (existing != table.end() && !Expand(*existing, &levels)) {
      *reason = "the server's " + key + " table is unreadable";
      return {};
    }
    Levels wanted;
    if (!Expand(value, &wanted)) {
      *reason = "bad " + key + " patch";
      return {};
    }
    Json merged = Json::object();
    for (int level = 0; level < kLevels; ++level) {
      const std::optional<Json> &chosen =
          wanted[level] ? wanted[level] : levels[level];
      if (!chosen) {
        continue;
      }
      if (key == "SSAO" &&
          (!chosen->is_number_integer() || *chosen < 0 || *chosen > 2)) {
        *reason = "SSAO takes 0, 1 or 2";
        return {};
      }
      merged[std::to_string(level)] = *chosen;
    }
    table[key] = std::move(merged);
  }
  return table.dump();
}

std::string ServerValue(std::string_view server_json, std::string_view name) {
  const nlohmann::json server = nlohmann::json::parse(
      server_json,
      [name](int depth, nlohmann::json::parse_event_t event,
             nlohmann::json &parsed) {
        if (event != nlohmann::json::parse_event_t::key || depth > 2) {
          return true;
        }
        const std::string &key = parsed.get_ref<const std::string &>();
        return key == name || (depth == 1 && key == "applicationSettings");
      },
      false, true);
  if (server.is_discarded() || !server.is_object()) {
    return {};
  }
  const auto application = server.find("applicationSettings");
  const nlohmann::json &settings =
      application != server.end() && application->is_object() ? *application
                                                              : server;
  const auto value = settings.find(name);
  return value != settings.end() && value->is_string()
             ? value->get<std::string>()
             : std::string();
}

}  // namespace

std::string ApplyClientSettingsPatches(std::string_view server_json,
                                       std::string_view overrides_json,
                                       std::string_view patches_json,
                                       std::string *note) {
  const std::string unchanged(overrides_json);
  Json overrides = Json::parse(overrides_json.empty() ? "{}" : overrides_json,
                               nullptr, false, true);
  const Json patches = Json::parse(patches_json, nullptr, false, true);
  if (overrides.is_discarded() || !overrides.is_object() ||
      patches.is_discarded() || !patches.is_object()) {
    *note = "client-settings patches skipped: not JSON objects";
    return unchanged;
  }
  note->clear();
  for (const auto &[name, patch] : patches.items()) {
    std::string reason;
    if (name != kLockstep || !patch.is_object()) {
      reason = "not a supported flag";
    } else if (overrides.contains(name)) {
      reason = "fflags.json sets it";
    } else {
      const std::string base = ServerValue(server_json, name);
      if (base.empty()) {
        reason = "the server sends no table";
      } else {
        const Json table = Json::parse(base, nullptr, false, true);
        if (table.is_discarded() || !table.is_object()) {
          reason = "the server's table is unreadable";
        } else {
          const std::string merged = Patched(table, patch, &reason);
          if (!merged.empty()) {
            overrides[name] = merged;
            if (!overrides.contains("FFlagEnableFRMLockstepTableOverrides")) {
              overrides["FFlagEnableFRMLockstepTableOverrides"] = "True";
            }
          }
        }
      }
    }
    *note += (note->empty() ? "" : "; ") +
             (reason.empty() ? "patched " + name
                             : "skipped " + name + ": " + reason);
  }
  return overrides.dump();
}

std::string LimitForcedSamples(std::string_view overrides_json, int samples) {
  Json overrides = Json::parse(overrides_json, nullptr, false, true);
  if (overrides.is_discarded() || !overrides.is_object()) {
    return std::string(overrides_json);
  }
  const auto forced = overrides.find("FIntDebugForceMSAASamples");
  if (forced == overrides.end()) {
    return std::string(overrides_json);
  }
  const std::string text =
      forced->is_string() ? forced->get<std::string>() : forced->dump();
  int value = 0;
  const auto parsed =
      std::from_chars(text.data(), text.data() + text.size(), value);
  if (parsed.ec != std::errc() || value <= samples) {
    return std::string(overrides_json);
  }
  *forced = std::to_string(samples);
  return overrides.dump();
}

}  // namespace runtime
}  // namespace blox7
