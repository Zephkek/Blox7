#include "runtime/client_settings_patch.h"

#define JSON_NOEXCEPTION 1
#include <nlohmann/json.hpp>

#include <array>
#include <charconv>
#include <cstdint>
#include <optional>

namespace blox7 {
namespace runtime {
namespace {

using Json = nlohmann::ordered_json;

constexpr std::string_view kLockstep = "FStringFRMLockstepProfileOverride";
constexpr std::string_view kTextureBudget = "FStringRenderTextureBudgetByRam";
constexpr std::string_view kTextureShare =
    "FIntRenderTextureTargetPercentUsageOfRam";
constexpr std::string_view kKnownTextureBudget =
    "1024,32,2048,48,3072,72,4096,512,8192,680,16384,1536";
constexpr std::uint64_t kKnownTextureShare = 33;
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

std::optional<std::uint64_t> NextNumber(std::string_view *text) {
  const std::size_t comma = text->find(',');
  std::string_view part = text->substr(0, comma);
  text->remove_prefix(comma == std::string_view::npos ? text->size()
                                                      : comma + 1);
  while (!part.empty() && part.front() == ' ') {
    part.remove_prefix(1);
  }
  std::uint64_t value = 0;
  const auto parsed =
      std::from_chars(part.data(), part.data() + part.size(), value);
  if (parsed.ec != std::errc()) {
    return std::nullopt;
  }
  return value;
}

std::optional<std::uint64_t> BudgetFor(std::string_view table,
                                       std::uint64_t memory_mb) {
  while (!table.empty()) {
    const std::optional<std::uint64_t> memory = NextNumber(&table);
    const std::optional<std::uint64_t> budget = NextNumber(&table);
    if (!memory || !budget) {
      break;
    }
    if (*memory >= memory_mb) {
      return budget;
    }
  }
  return std::nullopt;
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

std::string LimitTextureBudget(std::string_view server_json,
                               std::string_view overrides_json,
                               std::uint64_t memory_mb, std::uint32_t most_mb,
                               std::string *note) {
  note->clear();
  const std::string unchanged(overrides_json);
  Json overrides = Json::parse(overrides_json.empty() ? "{}" : overrides_json,
                               nullptr, false, true);
  if (overrides.is_discarded() || !overrides.is_object() || most_mb == 0) {
    return unchanged;
  }
  if (overrides.contains(kTextureBudget)) {
    *note = "the texture budget from fflags.json stays";
    return unchanged;
  }
  std::string table = ServerValue(server_json, kTextureBudget);
  if (table.empty()) {
    table = kKnownTextureBudget;
  }
  std::string share = ServerValue(server_json, kTextureShare);
  if (const auto own = overrides.find(kTextureShare); own != overrides.end()) {
    share = own->is_string() ? own->get<std::string>() : own->dump();
  }
  std::string_view percent(share);
  const std::uint64_t budget = BudgetFor(table, memory_mb)
                                   .value_or(memory_mb *
                                             NextNumber(&percent).value_or(
                                                 kKnownTextureShare) /
                                             100U);
  if (memory_mb != 0 && budget <= most_mb) {
    return unchanged;
  }
  overrides[std::string(kTextureBudget)] =
      "1048576," + std::to_string(most_mb);
  *note = "Roblox streams at most " + std::to_string(most_mb) +
          " MB of textures instead of " + std::to_string(budget);
  return overrides.dump();
}

}  // namespace runtime
}  // namespace blox7
