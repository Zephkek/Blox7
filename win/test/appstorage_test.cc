#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "runtime/environment.h"
#include "runtime/platform_cache_migration.h"
#include "runtime/roblox_desktop_app_policy.h"
#include "runtime/runtime_paths.h"

namespace {

using blox7::runtime::RememberKeyboardAndMouse;

int g_failed;

void check(bool ok, const char* what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) g_failed = 1;
}

std::string read(const std::filesystem::path& file) {
  std::ifstream in(file, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

void write(const std::filesystem::path& file, const std::string& text) {
  std::ofstream(file, std::ios::binary | std::ios::trunc) << text;
}

nlohmann::json parsed(const std::filesystem::path& file) {
  return nlohmann::json::parse(read(file), nullptr, false);
}

std::string flag(const nlohmann::json& storage) {
  const auto found = storage.find("SessionWithKeyboardAndMouse");
  return found != storage.end() && found->is_string() ? found->get<std::string>() : "";
}

class MapEnvironment final : public blox7::runtime::Environment {
 public:
  std::optional<std::string> Get(std::string_view name) const override {
    const auto found = values.find(std::string(name));
    if (found == values.end()) return std::nullopt;
    return found->second;
  }
  std::map<std::string, std::string> values;
};

void TornStorage(const std::filesystem::path& root) {
  std::error_code ignored;
  std::filesystem::remove_all(root, ignored);
  MapEnvironment environment;
  environment.values["HOME"] = root.string();
  environment.values["BLOX7_DATA_ROOT"] = (root / "data").string();
  const blox7::runtime::RuntimePaths paths = blox7::runtime::RuntimePaths::FromEnvironment(environment, root);
  const auto migrate = [&](const char* profile) {
    return blox7::runtime::MigratePlatformProfileCaches(environment, paths, profile);
  };
  const auto first = migrate("device-v1-pc-t0-m1-k1");
  const std::filesystem::path file = first.app_storage_file;
  const std::filesystem::path kept = file.string() + ".bad";
  const std::filesystem::path policy = root / "GuacDefaultPolicy-GlobalDist.json";
  std::filesystem::create_directories(file.parent_path(), ignored);
  write(policy, "{\"PlatformGroup\":\"Phone\"}");
  check(first && first.app_storage_kept.empty() && !std::filesystem::exists(file), "a first start keeps nothing aside");

  const std::string torn = "{\"UserId\":\"1\",\"AppConfiguration\":\"{\\\"GUAC:-1:app-pol";
  write(file, torn);
  const auto second = migrate("device-v1-pc-t0-m1-k1");
  check(second && second.app_storage_kept == kept && read(kept) == torn && !std::filesystem::exists(file),
        "a torn app storage is kept aside as appStorage.json.bad, byte for byte");
  const blox7::runtime::DesktopAppPolicyResult applied = blox7::runtime::ApplyDesktopAppPolicy(file, policy, -1, "roblox");
  check(applied && applied.updated && parsed(file).is_object(),
        ("the desktop app policy then starts from empty app storage instead of stopping the launch (" +
         applied.error + ")")
            .c_str());

  const std::string fresh = read(file);
  const auto third = migrate("device-v1-pc-t0-m1-k1");
  check(third && third.app_storage_kept.empty() && read(file) == fresh && read(kept) == torn,
        "a readable app storage is left alone");

  write(file, "");
  const auto emptied = migrate("device-v1-pc-t0-m1-k1");
  check(emptied && emptied.app_storage_kept == kept && read(kept).empty() && !std::filesystem::exists(file),
        "an empty one is kept aside too, the newest copy wins");

  write(file, "{\"UserId\":\"1\",\"PlayerHydrationBlob\":\"x\",\"AppConfiguration\":\"y\"}");
  const auto moved = migrate("device-v1-pc-t1-m0-k0");
  check(moved && moved.transitioned && moved.app_storage_kept.empty() && moved.app_storage_updated &&
            parsed(file) == nlohmann::json{{"UserId", "1"}},
        "a profile change still clears the cached identity and policy");

  write(file, "[1,");
  const auto torn_move = migrate("device-v1-pc-t0-m1-k1");
  check(torn_move && torn_move.transitioned && torn_move.app_storage_kept == kept && read(kept) == "[1," &&
            !std::filesystem::exists(file),
        "a profile change with a torn app storage keeps it aside instead of failing");

  const std::string held = "{\"UserId\":\"1\"}";
  write(file, held);
  std::filesystem::remove(kept, ignored);
  const int lock = open(file.c_str(), O_RDWR | O_CLOEXEC);
  const bool locked = lock >= 0 && flock(lock, LOCK_EX | LOCK_NB) == 0;
  const auto unreadable = migrate("device-v1-pc-t0-m1-k1");
  if (lock >= 0) close(lock);
  check(locked && !unreadable && unreadable.error.find("cannot read") != std::string::npos &&
            unreadable.app_storage_kept.empty() && !std::filesystem::exists(kept) && read(file) == held,
        ("an app storage that cannot be read right now is not kept aside, the start stops and says why (" +
         unreadable.error + ")")
            .c_str());

  std::filesystem::create_directories(kept / "in-use", ignored);
  write(file, "{\"UserId\":");
  const auto stuck = migrate("device-v1-pc-t0-m1-k1");
  check(!stuck && stuck.error.find("cannot be moved aside: ") != std::string::npos &&
            read(file) == "{\"UserId\":",
        ("a torn app storage that cannot be moved aside stops the start and says why (" + stuck.error + ")").c_str());
  std::filesystem::remove_all(root, ignored);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::printf("usage: appstorage_test <absolute scratch folder>\n");
    return 2;
  }
  const std::filesystem::path dir = std::filesystem::path(argv[1]) / "LocalStorage";
  const std::filesystem::path file = dir / "appStorage.json";
  std::error_code ignored;
  std::filesystem::remove_all(dir, ignored);
  bool written = false;
  std::string error;

  check(RememberKeyboardAndMouse(file, &written, &error) && written, "missing file is created");
  check(parsed(file) == nlohmann::json{{"SessionWithKeyboardAndMouse", "True"}}, "  it holds only the flag");

  const std::string done = "{\"UserId\":\"1\",\"SessionWithKeyboardAndMouse\":\"True\"}";
  write(file, done);
  written = true;
  check(RememberKeyboardAndMouse(file, &written, &error) && !written, "True is left alone");
  check(read(file) == done, "  the file is not rewritten");

  write(file, "{\"UserId\":\"1\",\"DeviceLevelTheme\":\"{\\\"1\\\":\\\"dark\\\"}\"}");
  check(RememberKeyboardAndMouse(file, &written, &error) && written, "a missing flag is added");
  const nlohmann::json kept = parsed(file);
  check(flag(kept) == "True" && kept.size() == 3 && kept.value("UserId", "") == "1" &&
            kept.value("DeviceLevelTheme", "") == "{\"1\":\"dark\"}",
        "  the other keys stay as they were");

  write(file, "{\"SessionWithKeyboardAndMouse\":\"False\",\"UserId\":\"1\"}");
  check(RememberKeyboardAndMouse(file, &written, &error) && written && flag(parsed(file)) == "True" &&
            parsed(file).size() == 2,
        "False becomes True");

  write(file, "{\"SessionWithKeyboardAndMouse\":true}");
  check(RememberKeyboardAndMouse(file, &written, &error) && written && flag(parsed(file)) == "True",
        "a non-string flag becomes the string True");

  const std::string broken = "{\"SessionWithKeyboardAndMouse\":";
  write(file, broken);
  error.clear();
  check(!RememberKeyboardAndMouse(file, &written, &error) && !error.empty() && read(file) == broken,
        "broken JSON is refused and left as it is");

  write(file, "[1,2]");
  check(!RememberKeyboardAndMouse(file, &written, &error) && read(file) == "[1,2]",
        "JSON that is not an object is refused and left as it is");

  check(!RememberKeyboardAndMouse("LocalStorage/appStorage.json", &written, &error), "a relative path is refused");

  int entries = 0;
  for (const auto& entry : std::filesystem::directory_iterator(dir, ignored)) {
    (void)entry;
    ++entries;
  }
  check(entries == 1, "no temporary files are left behind");

  std::filesystem::remove_all(dir, ignored);
  TornStorage(std::filesystem::path(argv[1]) / "migration");
  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
