#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include <nlohmann/json.hpp>

#include "compat/guest_abi.h"
#include "compat/host_abi_profile_loader.h"
#include "update/payload_integrity.h"
#include "update/payload_store.h"
#include "update/update_coordinator.h"

extern "C" void* __w32_pe_open(const char* utf8_path);
extern "C" void* __w32_pe_symbol(void* module, const char* name);
extern "C" int __w32_win32_path(const char* path, char* out, std::size_t capacity);

namespace {

namespace fs = std::filesystem;
using blox7::update::PayloadStore;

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

void* const kNoHandle = reinterpret_cast<void*>(static_cast<std::intptr_t>(-1));

void* hold_without_sharing_deletes(const fs::path& file) {
  using WidenFn = std::int32_t(__attribute__((ms_abi)) *)(std::uint32_t, std::uint32_t, const char*, std::int32_t,
                                                          std::uint16_t*, std::int32_t);
  using CreateFileFn = void*(__attribute__((ms_abi)) *)(const std::uint16_t*, std::uint32_t, std::uint32_t, void*,
                                                        std::uint32_t, std::uint32_t, void*);
  void* kernel32 = __w32_pe_open("kernel32.dll");
  const auto widen = reinterpret_cast<WidenFn>(__w32_pe_symbol(kernel32, "MultiByteToWideChar"));
  const auto create = reinterpret_cast<CreateFileFn>(__w32_pe_symbol(kernel32, "CreateFileW"));
  char path[1024];
  std::uint16_t wide[1024];
  if (!widen || !create || __w32_win32_path(file.c_str(), path, sizeof path) != 0 ||
      widen(65001, 0, path, -1, wide, 1024) <= 0) {
    return kNoHandle;
  }
  return create(wide, 0x80000000U, 0x3, nullptr, 3, 0x80, nullptr);
}

void let_go(void* handle) {
  using CloseHandleFn = std::int32_t(__attribute__((ms_abi)) *)(void*);
  const auto close_handle =
      reinterpret_cast<CloseHandleFn>(__w32_pe_symbol(__w32_pe_open("kernel32.dll"), "CloseHandle"));
  if (close_handle && handle != kNoHandle) close_handle(handle);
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

std::string stamp_in(const fs::path& current) {
  const nlohmann::json document = nlohmann::json::parse(read(current), nullptr, false);
  return document.is_object() ? document.value("payload_stamp", "") : "";
}

void make_payload(const fs::path& directory, const std::string& library) {
  fs::create_directories(directory / "sober_apk");
  fs::create_directories(directory / "assets/content");
  write(directory / "libroblox.so", library);
  write(directory / "sober_apk/base.apk", "base");
  write(directory / "sober_apk" / blox7::compat::kGuestSplitApkFile, "split");
  write(directory / "assets/content/a.txt", "asset");
  std::size_t count = 0;
  const nlohmann::json metadata = {
      {"schema_version", 1},
      {"package", "com.roblox.client"},
      {"version_name", "1.0.100"},
      {"version_code", 100},
      {"elf_build_id", std::string(40, '1')},
      {"sha256",
       {{"libroblox", blox7::update::HashRegularFile(directory / "libroblox.so")},
        {"base_apk", blox7::update::HashRegularFile(directory / "sober_apk/base.apk")},
        {std::string(blox7::compat::kGuestSplitApkHashKey),
         blox7::update::HashRegularFile(directory / "sober_apk" / blox7::compat::kGuestSplitApkFile)}}},
      {"assets",
       {{"sha256_tree", blox7::update::HashAssetTree(directory / "assets", &count)},
        {"file_count", count}}},
  };
  write(directory / "roblox_payload.json", metadata.dump(2));
}

void make_store(const fs::path& root, const std::string& library) {
  const std::string id = "100-" + std::string(40, '1');
  make_payload(root / "store/payloads" / id, library);
  write(root / "store/current.json",
        nlohmann::json{{"schema_version", 1},
                       {"payload_id", id},
                       {"payload_path", "payloads/" + id},
                       {"version_name", "1.0.100"},
                       {"version_code", 100},
                       {"elf_build_id", std::string(40, '1')},
                       {"payload_sha256", blox7::update::HashRegularFile(root / "store/payloads" / id / "libroblox.so")}}
            .dump(2));
  write(root / "catalog.json",
        nlohmann::json{{"schema_version", 1},
                       {"profiles",
                        {{{"version_name", "1.0.100"},
                          {"version_code", 100},
                          {"elf_build_id", std::string(40, '1')},
                          {"status", "supported"},
                          {"default_allowed", true},
                          {"allow_legacy_binary_patches", false}}}}}
            .dump(2));
}

void store_skips_unchanged_library(const fs::path& root) {
  const fs::path store = root / "store";
  const fs::path library = store / "payloads" / ("100-" + std::string(40, '1')) / "libroblox.so";
  const std::string bytes(16 << 20, 'r');
  make_store(root, bytes);
  PayloadStore payloads(store, root / "catalog.json");

  std::uint64_t before = ReadBytes();
  check(static_cast<bool>(payloads.VerifyCurrent()), "the first check passes");
  check(ReadBytes() - before >= bytes.size(), "the first check hashes the library");
  const std::string first = stamp_in(store / "current.json");
  check(!first.empty(), "current.json keeps the library's stamp");

  before = ReadBytes();
  check(static_cast<bool>(payloads.VerifyCurrent()), "an unchanged library passes");
  check(ReadBytes() - before < bytes.size() / 2, "an unchanged library is not hashed again");

  std::string damaged = bytes;
  damaged[damaged.size() / 2] = 'x';
  write(library, damaged);
  const auto changed = payloads.VerifyCurrent();
  check(!changed && changed.error == "current payload library hash mismatch",
        "a library written since the stamp is hashed and refused");

  write(library, bytes);
  before = ReadBytes();
  check(static_cast<bool>(payloads.VerifyCurrent()), "the restored library passes");
  check(ReadBytes() - before >= bytes.size(), "the restored library is hashed");
  const std::string second = stamp_in(store / "current.json");
  check(!second.empty() && second != first, "the stamp follows the restored library");

  struct stat status{};
  stat(library.c_str(), &status);
  fs::remove(library);
  write(library, bytes);
  const timespec times[2] = {status.st_atim, status.st_mtim};
  utimensat(AT_FDCWD, library.c_str(), times, 0);
  before = ReadBytes();
  check(static_cast<bool>(payloads.VerifyCurrent()), "a replaced library with the same bytes passes");
  check(ReadBytes() - before >= bytes.size(), "a replaced library is hashed even with the old mtime");
}

void held_manifest_keeps_roblox(const fs::path& root) {
  make_store(root, std::string(1 << 20, 'r'));
  const fs::path current = root / "store/current.json";
  void* held = hold_without_sharing_deletes(current);
  check(held != kNoHandle, "another program holds current.json open");
  PayloadStore payloads(root / "store", root / "catalog.json");
  const auto verified = payloads.VerifyCurrent();
  if (!verified) std::printf("     %s\n", verified.error.c_str());
  check(static_cast<bool>(verified), "the library passes while current.json cannot be replaced");

  blox7::update::UpdatePaths paths;
  paths.config_file = root / "config.yaml";
  paths.data_root = root / "store";
  paths.cache_root = root / "cache";
  paths.state_root = root / "state";
  paths.compatibility_manifest = root / "catalog.json";
  paths.host_abi_reference_profile = root / "reference.json";
  paths.runtime_binary = self();
  paths.runtime_launcher = paths.runtime_binary;
  blox7::update::UpdateRequest request;
  request.startup_preflight = true;
  request.canary_graphics_backend = blox7::update::CanaryGraphicsBackend::kOpenGlEs;
  const auto launched = blox7::update::RunUpdate(paths, request);
  std::printf("     %s%s\n", launched.error.c_str(), launched.message.c_str());
  check(launched && launched.message.find("remains installed") != std::string::npos,
        "a launch keeps the installed roblox while current.json cannot be replaced");
  check(stamp_in(current).empty(), "the stamp is not written while current.json is held");
  let_go(held);
  check(payloads.VerifyCurrent() && !stamp_in(current).empty(), "the stamp is written once current.json is free");
}

void loader_skips_verified_library(const fs::path& seed, const fs::path& root) {
  const fs::path store = "/root/.local/share/blox7";
  const fs::path owned = store / ".payloadstamp_test";
  const char* test_root = std::getenv("BLOX7_ROOT");
  if (test_root == nullptr || test_root[0] == '\0' || (fs::exists(store) && !fs::exists(owned))) {
    check(false, "the loader check runs in a test root named by BLOX7_ROOT");
    return;
  }
  fs::remove_all(store);
  fs::create_directories(store);
  write(owned, "");
  const nlohmann::json current = nlohmann::json::parse(read(seed / "current.json"), nullptr, false);
  const std::string id = current.value("payload_id", "");
  const std::string profile = current.value("host_abi_profile_path", "");
  const std::string compatibility = current.value("compatibility_manifest_path", "");
  const std::string receipt = current.value("approval_path", "");
  check(!id.empty() && !profile.empty(), "the seed holds a derived payload");
  fs::create_directories(store / "payloads" / id / "sober_apk");
  fs::create_directories(store / "payloads" / id / "assets/content");
  fs::copy_file(seed / "payloads" / id / "libroblox.so", store / "payloads" / id / "libroblox.so");
  fs::copy_file(seed / "payloads" / id / "roblox_payload.json", store / "payloads" / id / "roblox_payload.json");
  write(store / "payloads" / id / "sober_apk/base.apk", "");
  write(store / "payloads" / id / "sober_apk" / blox7::compat::kGuestSplitApkFile, "");
  for (const char* directory : {"approvals", "host_abi_profiles", "compatibility_profiles"}) {
    fs::create_directories(store / directory);
    for (const auto& entry : fs::directory_iterator(seed / directory)) {
      if (entry.path().filename().string().rfind(id, 0) != 0) continue;
      fs::copy_file(entry.path(), store / directory / entry.path().filename());
      chmod((store / directory / entry.path().filename()).c_str(), 0444);
    }
  }
  write(store / "current.json", current.dump(2));
  PayloadStore payloads(store, root / "catalog.json");
  check(static_cast<bool>(payloads.VerifyCurrent()), "the derived payload passes the updater");

  const fs::path library = store / "payloads" / id / "libroblox.so";
  const std::uintmax_t size = fs::file_size(library);
  setenv("BLOX7_HOST_ABI_PROFILE_FILE", (store / profile).c_str(), 1);
  setenv("BLOX7_HOST_ABI_APPROVAL_RECEIPT", (store / receipt).c_str(), 1);
  const auto load = [&](const char* what) {
    const std::uint64_t before = ReadBytes();
    const auto loaded = blox7::compat::InitializeHostAbiProfileFromEnvironment(
        library.string(), (store / compatibility).string(), current.value("elf_build_id", ""), false);
    if (!loaded) std::printf("     %s\n", loaded.error.c_str());
    check(static_cast<bool>(loaded), what);
    return ReadBytes() - before;
  };

  unsetenv("BLOX7_HOST_ABI_PAYLOAD_STAMP");
  check(load("the runtime loads the profile without a stamp") >= size, "without a stamp the runtime hashes the library");
  setenv("BLOX7_HOST_ABI_PAYLOAD_STAMP", stamp_in(store / "current.json").c_str(), 1);
  check(load("the runtime loads the profile with the stamp") < size / 2, "with the updater's stamp the runtime skips the hash");
  chmod(library.c_str(), 0644);
  const timespec now[2] = {{0, UTIME_NOW}, {0, UTIME_NOW}};
  utimensat(AT_FDCWD, library.c_str(), now, 0);
  check(load("the runtime loads the profile with a stale stamp") >= size, "a stale stamp makes the runtime hash again");
}

}  // namespace

int main(int argc, char** argv) {
  if (const char* isolated = std::getenv("BLOX7_ISOLATED_CANARY"); isolated && std::strcmp(isolated, "1") == 0)
    return 5;
  const char* usage =
      "usage: payloadstamp_test [SEED]\n"
      "  SEED, a copy of a Blox7 data root whose current Roblox is derived (current.json, its payload,\n"
      "  approvals, host_abi_profiles and compatibility_profiles), adds the runtime loader check.\n"
      "  That check writes /root/.local/share/blox7, so BLOX7_ROOT must name a test root.\n";
  if (argc > 2) {
    std::printf("%s", usage);
    return 2;
  }
  const fs::path root = "/tmp/payloadstamp";
  fs::remove_all(root);
  fs::create_directories(root);
  store_skips_unchanged_library(root);
  held_manifest_keeps_roblox(root / "held");
  if (argc > 1)
    loader_skips_verified_library(argv[1], root);
  else
    std::printf("%s", usage);
  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
