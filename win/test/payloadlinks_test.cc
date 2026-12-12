#include <sys/stat.h>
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

#include "compat/guest_abi.h"
#include "runtime/environment.h"
#include "runtime/runtime_paths.h"

namespace {

namespace fs = std::filesystem;

int g_failed;

void check(bool ok, const char* what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) g_failed = 1;
}

std::string read(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

void write(const fs::path& file, const std::string& text) {
  fs::create_directories(file.parent_path());
  std::ofstream(file, std::ios::binary | std::ios::trunc) << text;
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

}  // namespace

int main() {
  const fs::path root = "/tmp/links", data = root / "data", links = data / "rbx_bin";
  fs::remove_all(root);
  const std::string id = "100-" + std::string(40, '1');
  const fs::path payload = data / "payloads" / id;
  write(payload / "libroblox.so", "library");
  write(payload / "sober_apk/base.apk", "base");
  write(payload / "sober_apk" / blox7::compat::kGuestSplitApkFile, "split");
  write(payload / "assets/content/a.txt", "asset");
  write(payload / "roblox_payload.json", "{}");
  write(data / "current.json",
        nlohmann::json{{"schema_version", 1},
                       {"payload_id", id},
                       {"payload_path", "payloads/" + id},
                       {"version_name", "1.0.100"},
                       {"version_code", 100},
                       {"elf_build_id", std::string(40, '1')}}
            .dump());
  MapEnvironment environment;
  environment.values = {{"HOME", root.string()}, {"BLOX7_DATA_ROOT", data.string()}};
  const auto paths = blox7::runtime::RuntimePaths::FromEnvironment(environment, root);
  const auto active = paths.ResolveActivePayload();
  check(active && active.active, ("the payload is found (" + active.error + ")").c_str());
  const auto whole = [&] {
    return fs::is_symlink(links / "assets") && fs::is_symlink(links / "sober_apk") && fs::is_symlink(links / "libroblox.so") &&
           read(links / "assets/content/a.txt") == "asset" && read(links / "libroblox.so") == "library";
  };
  const auto prepare = [&](const char* what) {
    std::string error;
    const bool ok = blox7::runtime::PrepareManagedPayloadWorkingDirectory(paths, active, &error);
    check(ok && whole() && read(payload / "assets/content/a.txt") == "asset", (std::string(what) + " (" + error + ")").c_str());
  };
  prepare("a first start makes the links");
  prepare("a second one keeps them");

  for (const char* name : {"assets", "sober_apk", "libroblox.so"}) fs::remove(links / name);
  write(links / "assets/content/a.txt", "copied");
  write(links / "assets/content/b.txt", "copied");
  chmod((links / "assets/content/b.txt").c_str(), 0444);
  write(links / "sober_apk/base.apk", "copied");
  write(links / "libroblox.so", "copied");
  prepare("folders a file copy left in their place become links again");

  fs::remove(links / "assets");
  fs::create_directory_symlink(root / "gone", links / "assets");
  prepare("a link to a payload that is gone is replaced");
  fs::current_path("/");
  fs::remove_all(root);
  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
