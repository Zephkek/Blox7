#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>

#include <nlohmann/json.hpp>

#include "compat/guest_abi.h"
#include "direct3d9/table_file.h"
#include "update/payload_integrity.h"
#include "update/update_coordinator.h"

extern "C" void* __w32_pe_open(const char* utf8_path);
extern "C" void* __w32_pe_symbol(void* module, const char* name);

namespace {

namespace fs = std::filesystem;
using blox7::update::CanaryGraphicsBackend;
using blox7::update::RunUpdate;
using blox7::update::UpdatePaths;
using blox7::update::UpdateRequest;
using blox7::update::UpdateResult;

constexpr std::uint64_t kMiB = 1 << 20;

int g_failed;

void check(bool ok, const char* what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) g_failed = 1;
}

std::uint64_t ReadBytes() {
  struct IoCounters {
    std::uint64_t reads, writes, others, read_bytes, write_bytes, other_bytes;
  };
  using GetProcessIoCounters = int(__attribute__((ms_abi)) *)(void*, IoCounters*);
  static const auto get = reinterpret_cast<GetProcessIoCounters>(
      __w32_pe_symbol(__w32_pe_open("kernel32.dll"), "GetProcessIoCounters"));
  IoCounters counters{};
  get(reinterpret_cast<void*>(static_cast<std::intptr_t>(-1)), &counters);
  return counters.read_bytes;
}

std::string self() {
  char path[4096] = {};
  const ssize_t size = readlink("/proc/self/exe", path, sizeof path - 1);
  return size > 0 ? std::string(path, static_cast<std::size_t>(size)) : std::string();
}

std::string read(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

void write(const fs::path& file, const std::string& text) {
  std::ofstream(file, std::ios::binary | std::ios::trunc) << text;
}

fs::path table_in(const fs::path& cache, const std::string& build) {
  return cache / B9SH_CACHE_DIR / (build + B9SH_FILE_SUFFIX);
}

int translator(char** arguments) {
  const std::string mode = read(self() + ".mode"), build = arguments[3];
  std::ofstream(self() + ".count", std::ios::app) << "x";
  for (int done = 0; done <= 3; done++) {
    std::printf("shaders %d 3\n", done);
    std::fflush(stdout);
    usleep(300000);
  }
  if (mode == "refuse") {
    std::printf("error this Roblox build has shaders Blox7 doesn't know\n");
    return 1;
  }
  if (mode == "die") return 3;
  std::uint64_t words[sizeof(B9ShFile) / 8 + 1] = {};
  auto* const header = reinterpret_cast<B9ShFile*>(words);
  header->magic = B9SH_MAGIC;
  header->version = B9SH_VERSION;
  header->header_bytes = sizeof(B9ShFile);
  header->layout = B9SH_LAYOUT;
  header->file_bytes = sizeof words;
  header->revision = B9SH_REVISION;
  build.copy(header->roblox_build_id, sizeof header->roblox_build_id - 1);
  header->content_hash = b9sh_xxh64(reinterpret_cast<const char*>(words) + B9SH_HASHED_FROM, sizeof words - B9SH_HASHED_FROM, 0);
  write(table_in(std::getenv("TEST_CACHE"), build), std::string(reinterpret_cast<const char*>(words), sizeof words));
  std::printf("made 1 of 1 shaders\n");
  return 0;
}

int canary() {
  const std::string exe = self();
  std::ofstream(exe + ".count", std::ios::app) << "x";
  const std::string damage = read(exe + ".damage");
  if (!damage.empty()) write(damage, std::string(read(damage).size(), 'x'));
  if (read(exe + ".mode") != "pass") {
    for (int line = 1; line < 30; line++) std::printf("canary line %d\n", line);
    std::printf("canary line 30%s\n", std::string(400, '.').c_str());
    return 5;
  }
  if (read(exe + ".mode") == "pass" && fs::exists(exe + ".fault")) {
    write(fs::path(std::getenv("BLOX7_STATE_ROOT")) / "d3d9-failure.txt",
          "blox7 direct3d9 failure 1\npid: 7\nkind: crash\ngpu: \ndriver: \n"
          "reason: exception 0xc0000005 reading 0x0 at nvd3dum.dll+0x1234 on thread 5\n\n");
    std::printf("[window] creating the window\n");
    return 139;
  }
  if (std::string(std::getenv("BLOX7_GRAPHICS_BACKEND")) == "direct3d9") {
    const fs::path payload = fs::path(std::getenv("ROBLOX_LIB_PATH")).parent_path();
    const std::string id = payload.filename().string();
    std::error_code error;
    const bool ready = fs::file_size(table_in(std::getenv("BLOX7_CACHE_ROOT"), id.substr(id.find('-') + 1)), error) > 0 && !error;
    std::printf("[compat] legacy binary patches: disabled\n"
                "[compat] signal-recovery handler disabled\n"
                "[compat] native allocator retained; host allocator bridges disabled\n");
    if (!ready) {
      std::printf("  [d3d9] Direct3D 9 can't run on this Roblox build: no shader table for it, exiting with code 0xD3D9\n");
      return 0xD9;
    }
    std::printf("[window] first Roblox Direct3D 9 frame presented\n"
                "[window] Direct3D 9 present #1 window=0x1\n"
                "[main] Roblox lifecycle shutdown: Stopped\n");
    return 0;
  }
  std::printf(
      "[compat] legacy binary patches: disabled\n"
      "[compat] signal-recovery handler disabled\n"
      "[compat] native allocator retained; host allocator bridges disabled\n"
      "[window] EGL context and surface initialized via SDL3\n"
      "[window] OpenGL ES context version=3.0\n"
      "[window] first Roblox frame presented\n"
      "[window] SwapBuffers #1\n"
      "[main] Roblox lifecycle shutdown: Stopped\n");
  return 0;
}

std::size_t canaries() { return read(self() + ".count").size(); }

void canary_mode(const char* mode) { write(self() + ".mode", mode); }

std::string id_of(std::uint64_t code, char build) {
  return std::to_string(code) + "-" + std::string(40, build);
}

std::string name_of(std::uint64_t code) { return "1.0." + std::to_string(code); }

void make_payload(const fs::path& data, std::uint64_t code, char build, std::uint64_t library,
                  std::uint64_t apk, bool linked_split) {
  const fs::path directory = data / "payloads" / id_of(code, build);
  const fs::path split = directory / "sober_apk" / blox7::compat::kGuestSplitApkFile;
  fs::create_directories(directory / "sober_apk");
  fs::create_directories(directory / "assets/content");
  write(directory / "libroblox.so", std::string(library, build));
  write(directory / "sober_apk/base.apk", std::string(apk, 'b'));
  if (linked_split) fs::create_hard_link(directory / "sober_apk/base.apk", split);
  else write(split, std::string(apk, 's'));
  write(directory / "assets/content/a.txt", "asset");
  std::size_t count = 0;
  const nlohmann::json metadata = {
      {"schema_version", 1},
      {"package", "com.roblox.client"},
      {"version_name", name_of(code)},
      {"version_code", code},
      {"elf_build_id", std::string(40, build)},
      {"voice_library", "missing"},
      {"sha256",
       {{"libroblox", blox7::update::HashRegularFile(directory / "libroblox.so")},
        {"base_apk", blox7::update::HashRegularFile(directory / "sober_apk/base.apk")},
        {std::string(blox7::compat::kGuestSplitApkHashKey), blox7::update::HashRegularFile(split)}}},
      {"assets",
       {{"sha256_tree", blox7::update::HashAssetTree(directory / "assets", &count)},
        {"file_count", count}}},
  };
  write(directory / "roblox_payload.json", metadata.dump(2));
}

nlohmann::json profile_of(std::uint64_t code, char build) {
  return {{"version_name", name_of(code)},
          {"version_code", code},
          {"elf_build_id", std::string(40, build)},
          {"status", "supported"},
          {"default_allowed", true},
          {"allow_legacy_binary_patches", false}};
}

UpdatePaths store(const fs::path& root, const nlohmann::json& profiles, const std::string& downloaded) {
  UpdatePaths paths;
  paths.config_file = root / "config.yaml";
  paths.data_root = root / "data";
  paths.cache_root = root / "cache";
  paths.state_root = root / "state";
  paths.compatibility_manifest = root / "catalog.json";
  paths.host_abi_reference_profile = root / "reference.json";
  paths.runtime_binary = self();
  paths.runtime_launcher = paths.runtime_binary;
  fs::create_directories(paths.data_root);
  write(paths.compatibility_manifest, nlohmann::json{{"schema_version", 1}, {"profiles", profiles}}.dump(2));
  write(paths.host_abi_reference_profile, nlohmann::json{{"schema_version", 1},
                                                         {"elf_build_id", std::string(40, 'c')},
                                                         {"payload_id", id_of(100, 'c')},
                                                         {"payload_path", "payloads/" + id_of(100, 'c')}}
                                              .dump(2));
  make_payload(paths.data_root, 100, 'c', kMiB, 1024, false);
  write(paths.data_root / "current.json", nlohmann::json{{"schema_version", 1},
                                                         {"payload_id", id_of(100, 'c')},
                                                         {"payload_path", "payloads/" + id_of(100, 'c')},
                                                         {"version_name", name_of(100)},
                                                         {"version_code", 100},
                                                         {"elf_build_id", std::string(40, 'c')}}
                                              .dump(2));
  if (!downloaded.empty()) {
    const std::uint64_t code = std::strtoull(downloaded.c_str(), nullptr, 10);
    write(paths.data_root / "update.json",
          nlohmann::json{{"latest_downloaded",
                          {{"payload_id", downloaded}, {"version_name", name_of(code)}, {"version_code", code}}}}
              .dump(2));
  }
  return paths;
}

UpdateResult run(const UpdatePaths& paths, UpdateRequest request) {
  const UpdateResult result = RunUpdate(paths, request);
  for (const std::string& warning : result.warnings) std::printf("     %s\n", warning.c_str());
  std::printf("     %s%s\n", result.error.c_str(), result.message.c_str());
  return result;
}

UpdateResult launch(const UpdatePaths& paths, CanaryGraphicsBackend backend = CanaryGraphicsBackend::kOpenGlEs) {
  UpdateRequest request;
  request.startup_preflight = true;
  request.canary_graphics_backend = backend;
  return run(paths, request);
}

UpdateResult background(const UpdatePaths& paths) {
  UpdateRequest request;
  request.download_only = true;
  return run(paths, request);
}

std::size_t files_in(const fs::path& directory) {
  std::error_code error;
  std::size_t count = 0;
  for (fs::directory_iterator it(directory, error), end; !error && it != end; it.increment(error)) ++count;
  return count;
}

bool only_marker_ends_with(const fs::path& directory, const std::string& suffix) {
  std::error_code error;
  fs::directory_iterator it(directory, error);
  if (error || it == fs::directory_iterator() || files_in(directory) != 1) return false;
  const std::string name = it->path().filename().string();
  return name.size() > suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0;
}

void age(const fs::path& directory, const char* extension, std::time_t seconds) {
  const timespec times[2] = {{std::time(nullptr) - seconds, 0}, {std::time(nullptr) - seconds, 0}};
  for (const auto& entry : fs::directory_iterator(directory))
    if (entry.path().extension() == extension) utimensat(AT_FDCWD, entry.path().c_str(), times, 0);
}

void failed_derivation_waits_an_hour(const fs::path& root) {
  const UpdatePaths paths = store(root, nlohmann::json::array({profile_of(100, 'c')}), id_of(200, 'd'));
  make_payload(paths.data_root, 200, 'd', 4 * kMiB, 1024, false);
  const UpdateResult first = launch(paths);
  check(first && first.message.find(name_of(200) + " (200) was rejected: ") != std::string::npos,
        "a downloaded update that cannot be derived is rejected");
  check(only_marker_ends_with(paths.data_root / "rejections", "-derivation.txt"),
        "the rejection is written down as a failed derivation");

  write(paths.data_root / "payloads" / id_of(200, 'd') / "assets/content/extra.txt", "x");
  std::uint64_t before = ReadBytes();
  const UpdateResult second = launch(paths, CanaryGraphicsBackend::kDirectVulkan);
  check(second && second.message == first.message, "the next launch reports the same rejection on any backend");
  check(ReadBytes() - before < 2 * kMiB, "the next launch does not hash the rejected update");

  before = ReadBytes();
  const UpdateResult checked = background(paths);
  check(checked && checked.message.find(name_of(200) + " (200) was rejected: ") != std::string::npos,
        "a background check reports the rejection");
  check(ReadBytes() - before < 2 * kMiB, "a background check does not hash the rejected update");

  age(paths.data_root / "rejections", ".txt", 59 * 60);
  before = ReadBytes();
  const UpdateResult soon = launch(paths);
  check(soon && soon.message == first.message && ReadBytes() - before < 2 * kMiB,
        "59 minutes later the rejection still holds");

  age(paths.data_root / "rejections", ".txt", 61 * 60);
  const UpdateResult later = launch(paths);
  check(later && later.message.find("remains installed") != std::string::npos,
        "an hour later the rejected update is checked again");
}

std::string told_by(const std::function<void()>& work) {
  const fs::path file = "/tmp/updatecoordinator/stderr.txt";
  std::fflush(stderr);
  const int kept = dup(2);
  const int told = open(file.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
  dup2(told, 2);
  close(told);
  work();
  std::fflush(stderr);
  dup2(kept, 2);
  close(kept);
  return read(file);
}

void failed_canary_tells_its_last_lines(const fs::path& root) {
  const UpdatePaths paths = store(root, nlohmann::json::array({profile_of(300, 'e')}), "");
  fs::remove(paths.data_root / "current.json");
  make_payload(paths.data_root, 300, 'e', kMiB, 2 * kMiB, false);
  canary_mode("fail");
  UpdateResult result;
  const std::string told = told_by([&] { result = launch(paths); });
  check(!result && told.find("  [update] the graphics canary failed, its last lines:\n  | canary line 6\n") !=
                       std::string::npos,
        "a failed canary leaves its last 25 lines in the log that people send");
  check(told.find("  | canary line 5\n") == std::string::npos &&
            told.find("  | canary line 30" + std::string(300 - 14, '.') + "\n") != std::string::npos,
        "older lines stay out and long ones are cut");
  canary_mode("pass");
  check(told_by([&] { result = launch(paths); }).find("graphics canary failed") == std::string::npos && result,
        "one that passes says nothing");
}

void failed_canary_waits_an_hour(const fs::path& root) {
  const UpdatePaths paths =
      store(root, nlohmann::json::array({profile_of(100, 'c'), profile_of(300, 'e')}), "");
  make_payload(paths.data_root, 300, 'e', 4 * kMiB, 2 * kMiB, false);
  canary_mode("fail");
  const std::size_t start = canaries();
  const UpdateResult first = launch(paths);
  check(canaries() == start + 1 &&
            first.message.find(name_of(300) + " (300) was rejected: graphics canary exited with status 5") !=
                std::string::npos,
        "a failing canary rejects the update");

  canary_mode("pass");
  const UpdateResult soon = launch(paths);
  check(canaries() == start + 1 && soon &&
            soon.message.find(name_of(300) + " (300) was rejected: graphics canary exited with status 5") !=
                std::string::npos,
        "within the hour the next launch reports the rejection without running the canary");
  launch(paths, CanaryGraphicsBackend::kDirectVulkan);
  check(canaries() == start + 2, "a canary on another backend still runs");
}

void failed_canary_retried_after_an_hour(const fs::path& root) {
  const UpdatePaths paths =
      store(root, nlohmann::json::array({profile_of(100, 'c'), profile_of(300, 'e')}), "");
  make_payload(paths.data_root, 300, 'e', 4 * kMiB, 2 * kMiB, false);
  canary_mode("fail");
  const std::size_t start = canaries();
  const UpdateResult first = launch(paths);
  check(canaries() == start + 1 && first.message.find("was rejected: graphics canary exited with status 5") !=
                                       std::string::npos,
        "a failing canary rejects the update");
  age(paths.data_root / "rejections", ".txt", 61 * 60);
  canary_mode("pass");
  const std::uint64_t before = ReadBytes();
  const UpdateResult later = launch(paths);
  check(canaries() == start + 2 && later.changed && later.payload_id == id_of(300, 'e'),
        "an hour later the canary runs again and installs the update");
  check(ReadBytes() - before < 12 * kMiB, "the installed update is hashed once");
}

void fresh_install_recovers(const fs::path& root) {
  const UpdatePaths paths = store(root, nlohmann::json::array({profile_of(300, 'e')}), "");
  fs::remove(paths.data_root / "current.json");
  make_payload(paths.data_root, 300, 'e', 4 * kMiB, 2 * kMiB, false);
  canary_mode("fail");
  const UpdateResult first = launch(paths);
  check(!first && first.error.find("was rejected: graphics canary exited with status 5") != std::string::npos,
        "a fresh install whose canary fails has no roblox yet");

  canary_mode("pass");
  const UpdateResult second = launch(paths);
  check(second && second.changed && second.payload_id == id_of(300, 'e'), "the next launch installs roblox");
}

void update_changed_after_its_check_is_refused(const fs::path& root) {
  const UpdatePaths paths =
      store(root, nlohmann::json::array({profile_of(100, 'c'), profile_of(600, 'a')}), "");
  make_payload(paths.data_root, 600, 'a', 4 * kMiB, 2 * kMiB, false);
  const fs::path base = paths.data_root / "payloads" / id_of(600, 'a') / "sober_apk/base.apk";
  canary_mode("pass");
  write(self() + ".damage", base.string());
  const UpdateResult launched = launch(paths);
  fs::remove(self() + ".damage");
  check(launched && !launched.changed &&
            launched.message.find(name_of(600) + " (600) was rejected: payload hash mismatch: sober_apk/base.apk") !=
                std::string::npos,
        "an update written to while its canary runs is not installed");
  const nlohmann::json current = nlohmann::json::parse(read(paths.data_root / "current.json"), nullptr, false);
  check(current.is_object() && current.value("payload_id", "") == id_of(100, 'c'), "the installed roblox stays");
}

void staged_download_is_hashed_once(const fs::path& root) {
  const UpdatePaths paths =
      store(root, nlohmann::json::array({profile_of(100, 'c'), profile_of(400, 'f')}), id_of(400, 'f'));
  make_payload(paths.data_root, 400, 'f', 4 * kMiB, 2 * kMiB, false);
  canary_mode("pass");
  const std::uint64_t before = ReadBytes();
  const UpdateResult installed = launch(paths);
  check(installed.changed && installed.payload_id == id_of(400, 'f'), "the downloaded update is installed");
  check(ReadBytes() - before < 12 * kMiB, "the downloaded update is hashed once per launch");
}

void shared_apk_is_hashed_once(const fs::path& root) {
  make_payload(root, 500, 'a', kMiB, 8 * kMiB, true);
  const fs::path directory = root / "payloads" / id_of(500, 'a');
  std::uint64_t before = ReadBytes();
  check(static_cast<bool>(blox7::update::VerifyPreparedPayload(directory)), "a payload with one shared apk passes");
  check(ReadBytes() - before < 12 * kMiB, "the shared apk is hashed once");

  const fs::path split = directory / "sober_apk" / blox7::compat::kGuestSplitApkFile;
  fs::remove(split);
  write(split, std::string(8 * kMiB - 1, 'b') + "x");
  const auto damaged = blox7::update::VerifyPreparedPayload(directory);
  check(!damaged && damaged.error == "payload hash mismatch: " + (fs::path("sober_apk") /
                                                                   blox7::compat::kGuestSplitApkFile).string(),
        "a split apk that is no longer the base apk is hashed and refused");
}

void activate(const UpdatePaths& paths, const char* manifest, std::uint64_t code, char build) {
  write(paths.data_root / manifest, nlohmann::json{{"schema_version", 1},
                                                   {"payload_id", id_of(code, build)},
                                                   {"payload_path", "payloads/" + id_of(code, build)},
                                                   {"version_name", name_of(code)},
                                                   {"version_code", code},
                                                   {"elf_build_id", std::string(40, build)}}
                                        .dump(2));
}

bool install_files_gone(const fs::path& payload) {
  std::error_code error;
  return fs::file_size(payload / "sober_apk/base.apk", error) == 0 &&
         fs::file_size(payload / "sober_apk" / blox7::compat::kGuestSplitApkFile, error) == 0 && !error;
}

void install_files_are_dropped(const fs::path& root) {
  const UpdatePaths paths =
      store(root, nlohmann::json::array({profile_of(100, 'c'), profile_of(300, 'e')}), id_of(300, 'e'));
  const fs::path payloads = paths.data_root / "payloads";
  const fs::path oldest = payloads / id_of(100, 'c'), previous = payloads / id_of(200, 'd'),
                 current = payloads / id_of(300, 'e');
  make_payload(paths.data_root, 200, 'd', kMiB, 2 * kMiB, true);
  make_payload(paths.data_root, 300, 'e', kMiB, 2 * kMiB, false);
  fs::create_directories(oldest / "assets/android/fonts");
  write(oldest / "assets/android/fonts/a.json", "font");
  activate(paths, "previous_good.json", 200, 'd');
  activate(paths, "current.json", 300, 'e');
  const UpdateResult first = launch(paths);
  check(first && !first.changed && first.message.find("; freed 6 MiB") != std::string::npos,
        "the next launch frees what only the install needed");
  check(install_files_gone(current) && install_files_gone(previous) && install_files_gone(oldest),
        "every kept version lets go of its apks");
  check(blox7::update::VerifyPreparedPayload(current) && blox7::update::VerifyPreparedPayload(previous),
        "the current and the previous version still pass a full check");
  check(files_in(oldest / "assets/content") == 0 && files_in(oldest / "assets") == 1 &&
            fs::file_size(oldest / "libroblox.so") == kMiB && blox7::update::InspectPreparedPayload(oldest),
        "the oldest one, only there to compare with, keeps its library");
  const std::uint64_t before = ReadBytes();
  const UpdateResult second = launch(paths);
  check(second && second.message.find("freed") == std::string::npos && ReadBytes() - before < 2 * kMiB,
        "after that a launch has nothing left to do");
}

void updated_version_drops_its_install_files(const fs::path& root) {
  const UpdatePaths paths =
      store(root, nlohmann::json::array({profile_of(100, 'c'), profile_of(700, 'b')}), id_of(700, 'b'));
  make_payload(paths.data_root, 700, 'b', kMiB, 2 * kMiB, false);
  canary_mode("pass");
  const UpdateResult installed = launch(paths);
  const fs::path payloads = paths.data_root / "payloads";
  check(installed.changed && install_files_gone(payloads / id_of(700, 'b')),
        "an update drops its apks once it is installed");
  check(install_files_gone(payloads / id_of(100, 'c')) && files_in(payloads / id_of(100, 'c') / "assets/content") == 1,
        "the version before it stays whole without them");
}

std::size_t translations() { return read(self() + ".dir/b7shaders.exe.count").size(); }

void direct3d9_gets_its_shaders(const fs::path& root) {
  UpdatePaths paths = store(root, nlohmann::json::array({profile_of(100, 'c'), profile_of(700, 'b')}), {});
  const fs::path programs = self() + ".dir", tool = programs / "b7shaders.exe";
  fs::remove_all(programs);
  fs::create_directories(programs);
  fs::copy_file(self(), tool);
  fs::copy_file(self(), programs / "blox7");
  const auto mode = [&](const char* text) { write(tool.string() + ".mode", text); };
  write(programs / "blox7.mode", "pass");
  paths.runtime_binary = paths.runtime_launcher = programs / "blox7";
  setenv("TEST_CACHE", paths.cache_root.c_str(), 1);
  const fs::path old = table_in(paths.cache_root, std::string(40, 'c')), next = table_in(paths.cache_root, std::string(40, 'b'));
  launch(paths);
  check(translations() == 0 && !fs::exists(old), "other renderers never make a shader table");
  mode("make");
  const UpdateResult first = launch(paths, CanaryGraphicsBackend::kDirect3D9);
  check(first && first.warnings.empty() && translations() == 1 && fs::file_size(old) > 256,
        "direct3d 9 gets the shaders of the installed Roblox before it starts");
  launch(paths, CanaryGraphicsBackend::kDirect3D9);
  check(translations() == 1, "the next launch has them already");
  std::string bytes = read(old);
  bytes[100] ^= 1;
  write(old, bytes);
  launch(paths, CanaryGraphicsBackend::kDirect3D9);
  check(translations() == 2 && read(old) != bytes, "a damaged table is made again");

  make_payload(paths.data_root, 700, 'b', kMiB, 2 * kMiB, false);
  write(paths.data_root / "update.json",
        nlohmann::json{{"latest_downloaded", {{"payload_id", id_of(700, 'b')}, {"version_name", name_of(700)}, {"version_code", 700}}}}.dump(2));
  mode("refuse");
  const UpdateResult refused = launch(paths, CanaryGraphicsBackend::kDirect3D9);
  check(refused && !refused.changed && !fs::exists(next) &&
            refused.message.find("was rejected: Direct3D 9 has no shaders for it: this Roblox build has shaders Blox7 doesn't know") !=
                std::string::npos,
        "an update whose shaders can't be made waits, the old Roblox stays");
  check(only_marker_ends_with(paths.data_root / "rejections", "-direct3d9.txt"), "and that holds for direct3d 9 only");
  const auto held = [&] { return nlohmann::json::parse(read(paths.data_root / "update.json")).value("renderer_rejected", ""); };
  check(refused.renderer_rejected && held() == name_of(700), "the launcher can say which Roblox waits for direct3d 9");
  const UpdateResult again = launch(paths, CanaryGraphicsBackend::kDirect3D9);
  check(again.renderer_rejected && held() == name_of(700) && translations() == 3, "and still can at the next launch, which doesn't try again yet");
  const fs::path current = paths.data_root / "current.json";
  fs::rename(current, self() + ".current");
  const UpdateResult fresh = launch(paths, CanaryGraphicsBackend::kDirect3D9);
  check(!fresh && fresh.renderer_rejected, "without a Roblox to keep, the updater says that direct3d 9 is the reason");
  fs::rename(self() + ".current", current);
  age(paths.data_root / "rejections", ".txt", 61 * 60);
  mode("die");
  const UpdateResult died = launch(paths, CanaryGraphicsBackend::kDirect3D9);
  check(died.message.find("the shader translator ended with code 3") != std::string::npos, "a translator that fails says how");
  age(paths.data_root / "rejections", ".txt", 61 * 60);
  mode("make");
  write(programs / "blox7.fault", "");
  const UpdateResult faulted = launch(paths, CanaryGraphicsBackend::kDirect3D9);
  check(faulted && !faulted.changed && faulted.renderer_rejected &&
            faulted.message.find("was rejected: Direct3D 9: exception 0xc0000005 reading 0x0 at nvd3dum.dll+0x1234") != std::string::npos,
        "a test start that crashes in the graphics driver says so");
  fs::remove(programs / "blox7.fault");
  age(paths.data_root / "rejections", ".txt", 61 * 60);
  const UpdateResult updated = launch(paths, CanaryGraphicsBackend::kDirect3D9);
  check(updated && updated.changed && fs::exists(next) && !updated.renderer_rejected && held().empty(),
        "the update's test start runs on direct3d 9 with the new shaders");
  const std::string state = read(paths.data_root / "update.json");
  check(state.find("\"shaders\"") == std::string::npos, "the state file doesn't stay at the shaders");
  fs::remove_all(programs);
}

nlohmann::json source_of(std::uint64_t code, char build) {
  nlohmann::json archives = nlohmann::json::array();
  for (const char* file : {"base.apk", "split_config.x86_64.apk"})
    archives.push_back({{"filename", file},
                        {"url", "https://example.invalid/" + std::to_string(code) + "/" + file},
                        {"sha256", std::string(64, build)},
                        {"size", 1024}});
  return {{"package", "com.roblox.client"}, {"version_name", name_of(code)}, {"version_code", code}, {"abi", "x86_64"},
          {"elf_build_id", std::string(40, build)}, {"archives", archives}};
}

void first_direct3d9_takes_one_it_can_run(const fs::path& root) {
  UpdatePaths paths = store(root, nlohmann::json::array({profile_of(100, 'c'), profile_of(24086, 'd'), profile_of(25104, 'e')}), {});
  paths.download_sources_manifest = root / "sources.json";
  write(paths.download_sources_manifest,
        nlohmann::json{{"schema_version", 1}, {"sources", {source_of(100, 'c'), source_of(24086, 'd'), source_of(25104, 'e')}}}.dump(2));
  const fs::path current = paths.data_root / "current.json", programs = self() + ".dir", tool = programs / "b7shaders.exe";
  fs::remove_all(programs);
  fs::create_directories(programs);
  fs::copy_file(self(), tool);
  fs::copy_file(self(), programs / "blox7");
  write(tool.string() + ".mode", "make");
  write(programs / "blox7.mode", "pass");
  paths.runtime_binary = paths.runtime_launcher = programs / "blox7";
  setenv("TEST_CACHE", paths.cache_root.c_str(), 1);

  fs::remove(current);
  const UpdateResult nothing = launch(paths, CanaryGraphicsBackend::kDirect3D9);
  check(!nothing && nothing.error.find(name_of(24086) + " (24086) could not be prepared") != std::string::npos,
        "a first install on direct3d 9 ends at the oldest Roblox it can run");
  check(!fs::exists(current) && translations() == 0, "and leaves the older one alone, although it lies there already");

  make_payload(paths.data_root, 24086, 'd', kMiB, 2 * kMiB, false);
  const UpdateResult older = launch(paths, CanaryGraphicsBackend::kDirect3D9);
  check(older && older.changed && older.payload_id == id_of(24086, 'd') &&
            older.message.find(name_of(25104) + " (25104) could not be prepared") != std::string::npos,
        "it asks for the newest one first and takes the next one it can get");

  fs::remove(current);
  make_payload(paths.data_root, 25104, 'e', kMiB, 2 * kMiB, false);
  const UpdateResult newest = launch(paths, CanaryGraphicsBackend::kDirect3D9);
  check(newest && newest.changed && newest.payload_id == id_of(25104, 'e'), "and the newest one when it is there");
  fs::remove_all(programs);
}

}  // namespace

int main(int, char** arguments) {
  if (self().find("b7shaders.exe") != std::string::npos) return translator(arguments);
  if (const char* isolated = std::getenv("BLOX7_ISOLATED_CANARY"); isolated && std::strcmp(isolated, "1") == 0)
    return canary();
  for (const char* name : {"https_proxy", "HTTPS_PROXY", "http_proxy", "HTTP_PROXY", "all_proxy", "ALL_PROXY"})
    setenv(name, "http://0.0.0.0:9", 1);
  unsetenv("no_proxy");
  unsetenv("NO_PROXY");
  const fs::path root = "/tmp/updatecoordinator";
  fs::remove_all(root);
  fs::remove(self() + ".count");
  fs::remove(self() + ".damage");
  failed_derivation_waits_an_hour(root / "derive");
  failed_canary_tells_its_last_lines(root / "told");
  failed_canary_waits_an_hour(root / "canary");
  failed_canary_retried_after_an_hour(root / "canary-later");
  fresh_install_recovers(root / "fresh");
  update_changed_after_its_check_is_refused(root / "changed");
  staged_download_is_hashed_once(root / "staged");
  shared_apk_is_hashed_once(root / "shared");
  install_files_are_dropped(root / "dropped");
  updated_version_drops_its_install_files(root / "updated");
  direct3d9_gets_its_shaders(root / "shaders");
  first_direct3d9_takes_one_it_can_run(root / "first");
  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
