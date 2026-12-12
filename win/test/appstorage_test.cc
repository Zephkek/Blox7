#include <dlfcn.h>
#include <fcntl.h>

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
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

extern "C" void* __w32_pe_open(const char* utf8_path);
extern "C" void* __w32_pe_symbol(void* module, const char* name);
extern "C" int __w32_win32_path(const char* path, char* out, std::size_t capacity);

namespace {

int g_failed;
int g_storage_reads;

void check(bool ok, const char* what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) g_failed = 1;
}

void count_read(const char* path, int flags) {
  const std::size_t length = std::strlen(path);
  if ((flags & O_ACCMODE) == O_RDONLY && length >= 15 && std::strcmp(path + length - 15, "appStorage.json") == 0)
    ++g_storage_reads;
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

struct Root {
  explicit Root(const std::filesystem::path& root)
      : paths([&] {
          std::error_code ignored;
          std::filesystem::remove_all(root, ignored);
          environment.values["HOME"] = root.string();
          environment.values["BLOX7_DATA_ROOT"] = (root / "data").string();
          return blox7::runtime::RuntimePaths::FromEnvironment(environment, root);
        }()) {}

  blox7::runtime::PlatformCacheMigrationResult Migrate(const char* profile, bool keyboard_and_mouse) const {
    return blox7::runtime::MigratePlatformProfileCaches(environment, paths, profile, keyboard_and_mouse);
  }

  MapEnvironment environment;
  blox7::runtime::RuntimePaths paths;
};

void* kernel(const char* name) { return __w32_pe_symbol(__w32_pe_open("kernel32.dll"), name); }

void* hold_alone(const std::filesystem::path& file) {
  using Widen = std::int32_t(__attribute__((ms_abi)) *)(std::uint32_t, std::uint32_t, const char*, std::int32_t,
                                                        std::uint16_t*, std::int32_t);
  using Create = void*(__attribute__((ms_abi)) *)(const std::uint16_t*, std::uint32_t, std::uint32_t, void*, std::uint32_t,
                                                  std::uint32_t, void*);
  char path[1024];
  std::uint16_t wide[1024];
  if (__w32_win32_path(file.c_str(), path, sizeof path) != 0 ||
      reinterpret_cast<Widen>(kernel("MultiByteToWideChar"))(65001, 0, path, -1, wide, 1024) <= 0) {
    return nullptr;
  }
  void* const handle =
      reinterpret_cast<Create>(kernel("CreateFileW"))(wide, 0x80000000U, 0, nullptr, 3, 0x80, nullptr);
  return handle == reinterpret_cast<void*>(static_cast<std::intptr_t>(-1)) ? nullptr : handle;
}

void let_go(void* handle) {
  using Close = std::int32_t(__attribute__((ms_abi)) *)(void*);
  reinterpret_cast<Close>(kernel("CloseHandle"))(handle);
}

constexpr char kDesktop[] = "device-v1-pc-t0-m1-k1";

void KeyboardAndMouse(const std::filesystem::path& root) {
  const Root at(root);
  const auto first = at.Migrate(kDesktop, true);
  const std::filesystem::path file = first.app_storage_file;
  check(first && first.keyboard_and_mouse_remembered && parsed(file) == nlohmann::json{{"SessionWithKeyboardAndMouse", "True"}},
        "a missing app storage is created with only the keyboard and mouse flag");

  const std::string done = "{\"UserId\":\"1\",\"SessionWithKeyboardAndMouse\":\"True\"}";
  write(file, done);
  g_storage_reads = 0;
  const auto steady = at.Migrate(kDesktop, true);
  const int reads = g_storage_reads;
  check(steady && !steady.keyboard_and_mouse_remembered && read(file) == done, "True is left alone, nothing is rewritten");
  check(reads == 1, ("a keyboard and mouse start reads app storage once (" + std::to_string(reads) + " reads)").c_str());

  write(file, "{\"UserId\":\"1\",\"DeviceLevelTheme\":\"{\\\"1\\\":\\\"dark\\\"}\"}");
  const auto added = at.Migrate(kDesktop, true);
  const nlohmann::json kept = parsed(file);
  check(added && added.keyboard_and_mouse_remembered && flag(kept) == "True" && kept.size() == 3 &&
            kept.value("UserId", "") == "1" && kept.value("DeviceLevelTheme", "") == "{\"1\":\"dark\"}",
        "a missing flag is added and the other keys stay as they were");

  write(file, "{\"SessionWithKeyboardAndMouse\":\"False\",\"UserId\":\"1\"}");
  const auto flipped = at.Migrate(kDesktop, true);
  check(flipped && flipped.keyboard_and_mouse_remembered && flag(parsed(file)) == "True" && parsed(file).size() == 2,
        "False becomes True");

  write(file, "{\"SessionWithKeyboardAndMouse\":true}");
  check(at.Migrate(kDesktop, true) && flag(parsed(file)) == "True", "a non-string flag becomes the string True");

  write(file, "{\"UserId\":\"1\"}");
  const auto touch = at.Migrate(kDesktop, false);
  check(touch && !touch.keyboard_and_mouse_remembered && read(file) == "{\"UserId\":\"1\"}",
        "a start without keyboard and mouse leaves the flag out");

  const std::string broken = "{\"SessionWithKeyboardAndMouse\":";
  write(file, broken);
  const auto torn = at.Migrate(kDesktop, true);
  check(torn && torn.app_storage_kept == file.string() + ".bad" && read(torn.app_storage_kept) == broken &&
            parsed(file) == nlohmann::json{{"SessionWithKeyboardAndMouse", "True"}},
        "broken JSON is kept aside and the fresh app storage gets the flag in the same start");

  std::error_code ignored;
  int entries = 0;
  for (const auto& entry : std::filesystem::directory_iterator(file.parent_path(), ignored)) {
    (void)entry;
    ++entries;
  }
  check(entries == 2, "no temporary files are left behind");
  std::filesystem::remove_all(root, ignored);
}

void TornStorage(const std::filesystem::path& root) {
  const Root at(root);
  const auto migrate = [&](const char* profile) { return at.Migrate(profile, false); };
  const auto first = migrate(kDesktop);
  const std::filesystem::path file = first.app_storage_file;
  const std::filesystem::path kept = file.string() + ".bad";
  const std::filesystem::path policy = root / "GuacDefaultPolicy-GlobalDist.json";
  std::error_code ignored;
  std::filesystem::create_directories(file.parent_path(), ignored);
  write(policy, "{\"PlatformGroup\":\"Phone\"}");
  check(first && first.app_storage_kept.empty() && !std::filesystem::exists(file), "a first start keeps nothing aside");

  const std::string torn = "{\"UserId\":\"1\",\"AppConfiguration\":\"{\\\"GUAC:-1:app-pol";
  write(file, torn);
  const auto second = migrate(kDesktop);
  check(second && second.app_storage_kept == kept && read(kept) == torn && !std::filesystem::exists(file),
        "a torn app storage is kept aside as appStorage.json.bad, byte for byte");
  const blox7::runtime::DesktopAppPolicyResult applied = blox7::runtime::ApplyDesktopAppPolicy(file, policy, -1, "roblox");
  check(applied && applied.updated && parsed(file).is_object(),
        ("the desktop app policy then starts from empty app storage instead of stopping the launch (" +
         applied.error + ")")
            .c_str());

  const std::string fresh = read(file);
  const auto third = migrate(kDesktop);
  check(third && third.app_storage_kept.empty() && read(file) == fresh && read(kept) == torn,
        "a readable app storage is left alone");

  write(file, "");
  const auto emptied = migrate(kDesktop);
  check(emptied && emptied.app_storage_kept == kept && read(kept).empty() && !std::filesystem::exists(file),
        "an empty one is kept aside too, the newest copy wins");

  write(file, "{\"UserId\":\"1\",\"PlayerHydrationBlob\":\"x\",\"AppConfiguration\":\"y\"}");
  const auto moved = migrate("device-v1-pc-t1-m0-k0");
  check(moved && moved.transitioned && moved.app_storage_kept.empty() && moved.app_storage_updated &&
            parsed(file) == nlohmann::json{{"UserId", "1"}},
        "a profile change still clears the cached identity and policy");

  write(file, "[1,");
  const auto torn_move = migrate(kDesktop);
  check(torn_move && torn_move.transitioned && torn_move.app_storage_kept == kept && read(kept) == "[1," &&
            !std::filesystem::exists(file),
        "a profile change with a torn app storage keeps it aside instead of failing");

  const std::string held = "{\"UserId\":\"1\"}";
  write(file, held);
  std::filesystem::remove(kept, ignored);
  void* const alone = hold_alone(file);
  const auto unreadable = migrate(kDesktop);
  if (alone != nullptr) let_go(alone);
  check(alone != nullptr && !unreadable && unreadable.error.find("cannot safely open") != std::string::npos &&
            unreadable.app_storage_kept.empty() && !std::filesystem::exists(kept) && read(file) == held,
        ("an app storage that cannot be read right now is not kept aside, the start stops and says why (" +
         unreadable.error + ")")
            .c_str());

  std::filesystem::create_directories(kept / "in-use", ignored);
  write(file, "{\"UserId\":");
  const auto stuck = migrate(kDesktop);
  check(!stuck && stuck.error.find("cannot be moved aside: ") != std::string::npos &&
            read(file) == "{\"UserId\":",
        ("a torn app storage that cannot be moved aside stops the start and says why (" + stuck.error + ")").c_str());
  std::filesystem::remove_all(root, ignored);
}

void TornFingerprint(const std::filesystem::path& root) {
  const Root at(root);
  const auto first = at.Migrate(kDesktop, true);
  const std::string fingerprint = read(first.fingerprint_file);
  for (const std::string& torn : {std::string(), std::string(200, '\0'), std::string("{\"schema")}) {
    write(first.fingerprint_file, torn);
    const auto again = at.Migrate(kDesktop, true);
    check(again && again.transitioned && read(first.fingerprint_file) == fingerprint,
          ("a damaged platform profile is written anew instead of stopping the launch (" + again.error + ")").c_str());
  }
  std::error_code ignored;
  std::filesystem::remove_all(root, ignored);
}

void OddPolicies(const std::filesystem::path& root) {
  std::error_code ignored;
  std::filesystem::remove_all(root, ignored);
  std::filesystem::create_directories(root, ignored);
  const std::filesystem::path file = root / "appStorage.json", policy = root / "GuacDefaultPolicy-GlobalDist.json";
  write(policy, "{\"PlatformGroup\":\"Phone\",\"Extra\":1}");
  const auto desktop = [](const blox7::runtime::DesktopAppPolicyResult& applied) {
    const nlohmann::json made = nlohmann::json::parse(applied.policy_json, nullptr, false);
    return made.is_object() && made.value("PlatformGroup", "") == "Desktop";
  };
  for (const char* odd : {"7", "\"not json\"", "{\"a\":1}", "\"[1]\""}) {
    write(file, std::string("{\"UserId\":\"1\",\"AppConfiguration\":") + odd + "}");
    const auto applied = blox7::runtime::ApplyDesktopAppPolicy(file, policy, 1, "roblox");
    check(applied && desktop(applied) && applied.dropped == "AppConfiguration" && parsed(file).value("UserId", "") == "1",
          (std::string("an AppConfiguration of ") + odd + " is replaced, the rest of app storage stays").c_str());
  }
  write(file,
        nlohmann::json{{"AppConfiguration",
                        nlohmann::json{{"GUAC:1:app-policy", 5}, {"GUAC:-1:app-policy", "{\"Mine\":2}"}, {"Other", "kept"}}.dump()}}
            .dump());
  const auto one = blox7::runtime::ApplyDesktopAppPolicy(file, policy, 1, "roblox");
  const nlohmann::json stored = nlohmann::json::parse(parsed(file).value("AppConfiguration", ""), nullptr, false);
  check(one && one.dropped == "GUAC:1:app-policy" && desktop(one) && one.policy_json.find("Mine") != std::string::npos &&
            stored.value("Other", "") == "kept" && stored.value("GUAC:1:app-policy", "") == one.policy_json,
        "one unreadable policy is replaced by the others' copy");
  write(file, "{}");
  std::filesystem::remove(policy, ignored);
  const auto bare = blox7::runtime::ApplyDesktopAppPolicy(file, policy, 1, "roblox");
  check(bare && desktop(bare) && bare.dropped == "GuacDefaultPolicy-GlobalDist.json",
        "a Roblox without its default policy file still starts");
  std::filesystem::remove(file, ignored);
  std::filesystem::create_directories(file / "in-the-way", ignored);
  const auto unsaved = blox7::runtime::ApplyDesktopAppPolicy(root / "in-the-way" / "x" / "appStorage.json", policy, 1, "roblox");
  check(unsaved && desktop(unsaved), "a missing folder is made");
  write(root / "blocked", "a file");
  const auto refused = blox7::runtime::ApplyDesktopAppPolicy(root / "blocked" / "appStorage.json", policy, 1, "roblox");
  check(!refused && desktop(refused), ("one that can't be saved still applies to the session (" + refused.error + ")").c_str());
  std::filesystem::remove_all(root, ignored);
}

}  // namespace

extern "C" int __open_2(const char* path, int flags) {
  count_read(path, flags);
  static const auto real = reinterpret_cast<int (*)(const char*, int)>(dlsym(RTLD_NEXT, "__open_2"));
  return real != nullptr ? real(path, flags) : -1;
}

extern "C" int open(const char* path, int flags, ...) {
  va_list arguments;
  va_start(arguments, flags);
  const int mode = (flags & O_CREAT) != 0 ? va_arg(arguments, int) : 0;
  va_end(arguments);
  count_read(path, flags);
  static const auto real = reinterpret_cast<int (*)(const char*, int, ...)>(dlsym(RTLD_NEXT, "open"));
  return real != nullptr ? real(path, flags, mode) : -1;
}

int main(int argc, char** argv) {
  if (argc < 2) {
    std::printf("usage: appstorage_test <absolute scratch folder>\n");
    return 2;
  }
  KeyboardAndMouse(std::filesystem::path(argv[1]) / "input");
  TornStorage(std::filesystem::path(argv[1]) / "migration");
  TornFingerprint(std::filesystem::path(argv[1]) / "fingerprint");
  OddPolicies(std::filesystem::path(argv[1]) / "policies");
  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
