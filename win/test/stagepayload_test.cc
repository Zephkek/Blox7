#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>

#include <nlohmann/json.hpp>

#include "compat/guest_abi.h"
#include "update/payload_integrity.h"
#include "update/payload_store.h"

extern "C" void* __w32_pe_open(const char* utf8_path);
extern "C" void* __w32_pe_symbol(void* module, const char* name);
extern "C" int __w32_win32_path(const char* path, char* out, std::size_t capacity);

namespace {

namespace fs = std::filesystem;
using blox7::update::PayloadIntegrityResult;
using blox7::update::PayloadStore;

int g_failed;

void check(bool ok, const char* what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) g_failed = 1;
}

void* kernel(const char* name) { return __w32_pe_symbol(__w32_pe_open("kernel32.dll"), name); }

struct IoCounters {
  std::uint64_t reads, writes, others, read_bytes, write_bytes, other_bytes;
};

IoCounters counters() {
  using Get = int(__attribute__((ms_abi)) *)(void*, IoCounters*);
  static const auto get = reinterpret_cast<Get>(kernel("GetProcessIoCounters"));
  IoCounters now{};
  get(reinterpret_cast<void*>(static_cast<std::intptr_t>(-1)), &now);
  return now;
}

void* scan(const fs::path& file) {
  using Widen = std::int32_t(__attribute__((ms_abi)) *)(std::uint32_t, std::uint32_t, const char*, std::int32_t,
                                                        std::uint16_t*, std::int32_t);
  using Create = void*(__attribute__((ms_abi)) *)(const std::uint16_t*, std::uint32_t, std::uint32_t, void*, std::uint32_t,
                                                  std::uint32_t, void*);
  static const auto widen = reinterpret_cast<Widen>(kernel("MultiByteToWideChar"));
  static const auto create = reinterpret_cast<Create>(kernel("CreateFileW"));
  char path[1024];
  std::uint16_t wide[1024];
  if (__w32_win32_path(file.c_str(), path, sizeof path) != 0 || widen(65001, 0, path, -1, wide, 1024) <= 0) return nullptr;
  void* handle = create(wide, 0x80000000U, 7, nullptr, 3, 0x80, nullptr);
  return handle == reinterpret_cast<void*>(static_cast<std::intptr_t>(-1)) ? nullptr : handle;
}

void done_scanning(void* handle) {
  using Close = std::int32_t(__attribute__((ms_abi)) *)(void*);
  reinterpret_cast<Close>(kernel("CloseHandle"))(handle);
}

std::string read(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

void write(const fs::path& file, const std::string& text) {
  std::ofstream(file, std::ios::binary | std::ios::trunc) << text;
}

struct stat status_of(const fs::path& file) {
  struct stat status{};
  lstat(file.c_str(), &status);
  return status;
}

const std::string kId = "100-" + std::string(40, '1');
constexpr int kAssets = 600;
const std::string kLibrary(24 << 20, 'r'), kApk(8 << 20, 'a');

void prepare(const fs::path& directory, const fs::path& apk) {
  fs::create_directories(directory / "sober_apk");
  fs::create_directories(directory / "assets/content/textures");
  write(directory / "libroblox.so", kLibrary);
  fs::create_hard_link(apk, directory / "sober_apk/base.apk");
  fs::create_hard_link(directory / "sober_apk/base.apk", directory / "sober_apk" / blox7::compat::kGuestSplitApkFile);
  for (int i = 0; i < kAssets; i++)
    write(directory / "assets/content/textures" / (std::to_string(i) + ".tex"), std::string(1000 + i * 97, static_cast<char>('A' + i % 26)));
  std::size_t count = 0;
  const std::string apk_hash = blox7::update::HashRegularFile(apk);
  const std::string tree = blox7::update::HashAssetTree(directory / "assets", &count);
  write(directory / "roblox_payload.json",
        nlohmann::json{{"schema_version", 1},
                       {"package", "com.roblox.client"},
                       {"version_name", "1.0.100"},
                       {"version_code", 100},
                       {"elf_build_id", std::string(40, '1')},
                       {"sha256",
                        {{"libroblox", blox7::update::HashRegularFile(directory / "libroblox.so")},
                         {"base_apk", apk_hash},
                         {std::string(blox7::compat::kGuestSplitApkHashKey), apk_hash}}},
                       {"assets", {{"sha256_tree", tree}, {"file_count", count}}}}
            .dump(2));
}

bool staging_left(const fs::path& payloads) {
  for (const auto& entry : fs::directory_iterator(payloads))
    if (entry.path().filename().string().rfind(".stage-", 0) == 0) return true;
  return false;
}

}  // namespace

int main(int argc, char** argv) {
  const fs::path root = "/tmp/stage";
  const fs::path payload = root / "store/payloads" / kId;
  if (argc > 2 && std::string(argv[1]) == "check") {
    int whole = 0;
    for (const auto& entry : fs::directory_iterator(argv[2])) {
      const auto kept = blox7::update::VerifyPreparedPayload(entry.path());
      std::printf("%s %s %s\n", kept ? "ok  " : "FAIL", entry.path().filename().c_str(), kept.error.c_str());
      whole += static_cast<bool>(kept);
    }
    return whole == 1 ? 0 : 1;
  }
  fs::remove_all(root);
  fs::create_directories(root / "store");
  const fs::path apk = root / "mine.apk";
  write(apk, kApk);
  PayloadStore store(root / "store", root / "catalog.json");

  prepare(root / "one", apk);
  const ino_t library = status_of(root / "one/libroblox.so").st_ino;
  const ino_t asset = status_of(root / "one/assets/content/textures/5.tex").st_ino;
  PayloadIntegrityResult verified;
  const IoCounters before = counters();
  const auto started = std::chrono::steady_clock::now();
  const auto staged = store.Stage(root / "one", &verified);
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
  const std::uint64_t wrote = counters().write_bytes - before.write_bytes;
  std::printf("     staged in %.0f ms, %.1f MB written\n", ms, static_cast<double>(wrote) / 1048576);
  if (!staged) std::printf("     %s\n", staged.error.c_str());
  check(staged && staged.payload_directory == payload, "a prepared payload is staged");
  check(status_of(payload / "libroblox.so").st_ino == library &&
            status_of(payload / "assets/content/textures/5.tex").st_ino == asset && wrote < kApk.size() * 3 / 2,
        "what was unpacked is moved, not written again");
  check(read(payload / "libroblox.so") == kLibrary && read(payload / "sober_apk/base.apk") == kApk, "it has the same bytes");
  check(status_of(payload / "sober_apk/base.apk").st_ino != status_of(apk).st_ino && (status_of(apk).st_mode & 0200) != 0,
        "an apk that someone else owns is copied and left alone");
  check(status_of(payload / "sober_apk/base.apk").st_nlink == 2, "an apk that is base and split is kept once");
  check((status_of(payload / "libroblox.so").st_mode & 0222) == 0 &&
            (status_of(payload / "assets/content/textures/5.tex").st_mode & 0222) == 0,
        "its files are read-only");
  check(!staging_left(root / "store/payloads"), "nothing is left behind");
  const std::uint64_t read_before = counters().read_bytes;
  check(blox7::update::VerifyPreparedPayload(payload, verified) && counters().read_bytes - read_before < (1 << 20),
        "promoting it does not hash it again");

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
  for (const std::string& damaged : {std::string(400, '\0'), std::string("{\"schema_ver"), std::string()}) {
    write(root / "store/current.json", damaged);
    check(!store.VerifyCurrent(), "a damaged current.json is noticed");
    const auto promoted = store.Promote(kId, verified);
    if (!promoted) std::printf("     %s\n", promoted.error.c_str());
    check(promoted && store.VerifyCurrent() && !fs::exists(root / "store/previous_good.json"),
          "and the next promotion writes it anew");
  }

  prepare(root / "two", apk);
  check(static_cast<bool>(store.Stage(root / "two")), "the same payload is kept");
  const std::string library_path = (payload / "libroblox.so").string();
  chmod(library_path.c_str(), 0600);
  write(library_path, std::string(1 << 20, '\0'));
  const auto repaired = store.Stage(root / "two");
  check(repaired && read(library_path) == kLibrary, "a damaged one is replaced");

  fs::remove_all(root / "store");
  fs::create_directories(root / "store");
  prepare(root / "three", apk);
  bool scanned = false;
  std::thread antivirus([&] {
    const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    void* handle = nullptr;
    while (handle == nullptr && std::chrono::steady_clock::now() < give_up) {
      std::error_code gone;
      for (const auto& entry : fs::directory_iterator(root / "store/payloads", gone))
        if (handle == nullptr && entry.path().filename().string().rfind(".stage-", 0) == 0)
          handle = scan(entry.path() / "libroblox.so");
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    scanned = handle != nullptr;
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    if (handle != nullptr) done_scanning(handle);
  });
  const auto waited = store.Stage(root / "three");
  antivirus.join();
  if (!waited) std::printf("     %s\n", waited.error.c_str());
  check(scanned && waited, "a payload waits for a program that reads one of its files");

  fs::remove_all(root / "store");
  fs::create_directories(root / "store");
  prepare(root / "four", apk);
  void* scanner = scan(root / "four/assets/content/textures/7.tex");
  const auto copied = store.Stage(root / "four");
  done_scanning(scanner);
  if (!copied) std::printf("     %s\n", copied.error.c_str());
  check(copied && blox7::update::VerifyPreparedPayload(payload), "one that keeps reading it only costs a copy");

  fs::remove_all(root / "store");
  fs::create_directories(root / "store");
  prepare(root / "five", apk);
  for (const fs::path& archive : {fs::path("base.apk"), fs::path(blox7::compat::kGuestSplitApkFile)}) {
    fs::remove(root / "five/sober_apk" / archive);
    write(root / "five/sober_apk" / archive, "");
  }
  const std::uint64_t written = counters().write_bytes;
  const auto light = store.Stage(root / "five");
  if (!light) std::printf("     %s\n", light.error.c_str());
  check(light && blox7::update::VerifyPreparedPayload(payload) && counters().write_bytes - written < kApk.size() / 4,
        "a payload without its apks is staged without writing them");
  const std::string base_path = (payload / "sober_apk/base.apk").string();
  chmod(base_path.c_str(), 0600);
  write(base_path, kApk.substr(0, kApk.size() / 2));
  check(!blox7::update::VerifyPreparedPayload(payload), "half an apk is still refused");
  write(base_path, "");
  chmod(library_path.c_str(), 0600);
  write(library_path, "");
  check(!blox7::update::VerifyPreparedPayload(payload), "an empty library is refused");

  fs::remove_all(root / "store");
  fs::create_directories(root / "store");
  prepare(root / "six", apk);
  check(static_cast<bool>(store.Stage(root / "six")), "a payload whose voice library was never looked at");
  const std::string marked = kLibrary.substr(0, 1 << 20) + "librobloxwebrtc.so";
  chmod(library_path.c_str(), 0600);
  write(library_path, marked);
  const auto waiting = store.CollectGarbage({kId});
  check(waiting && waiting.freed_bytes == 0 && fs::file_size(base_path) == kApk.size(),
        "keeps the apk it would come from");
  write(library_path, kLibrary);
  const auto settled = store.CollectGarbage({kId});
  check(settled && settled.freed_bytes == kApk.size() && fs::file_size(base_path) == 0 &&
            blox7::update::VerifyPreparedPayload(payload) && (status_of(base_path).st_mode & 0222) == 0,
        "one that needs none lets go of it");

  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
