#include <fcntl.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>

#include "runtime/environment.h"
#include "runtime/game_activity.h"
#include "runtime/payload_update_preflight.h"
#include "runtime/runtime_paths.h"
#include "update/game_pace.h"

extern "C" void* __w32_pe_open(const char* utf8_path);
extern "C" void* __w32_pe_symbol(void* module, const char* name);
extern char** environ;

namespace {

namespace fs = std::filesystem;

constexpr std::uint32_t kSynchronize = 0x00100000U;
constexpr std::uint32_t kTerminate = 0x0001U;
constexpr std::uint32_t kQueryLimitedInformation = 0x1000U;
constexpr std::uint32_t kWaitTimeout = 0x102U;

int g_failed;

void check(bool ok, const char* what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) g_failed = 1;
}

struct ProcessEntry {
  std::uint32_t size, usage, pid;
  std::uintptr_t heap;
  std::uint32_t module, threads, parent;
  std::int32_t priority;
  std::uint32_t flags;
  char16_t exe[260];
};

struct Kernel32 {
  using OpenProcessFn = void*(__attribute__((ms_abi)) *)(std::uint32_t, int, std::uint32_t);
  using OpenEventWFn = void*(__attribute__((ms_abi)) *)(std::uint32_t, int, const char16_t*);
  using WaitFn = std::uint32_t(__attribute__((ms_abi)) *)(void*, std::uint32_t);
  using ExitCodeFn = int(__attribute__((ms_abi)) *)(void*, std::uint32_t*);
  using TerminateFn = int(__attribute__((ms_abi)) *)(void*, std::uint32_t);
  using CloseFn = int(__attribute__((ms_abi)) *)(void*);
  using SnapshotFn = void*(__attribute__((ms_abi)) *)(std::uint32_t, std::uint32_t);
  using ProcessFn = int(__attribute__((ms_abi)) *)(void*, ProcessEntry*);
  using ModuleFileNameFn = std::uint32_t(__attribute__((ms_abi)) *)(void*, char16_t*, std::uint32_t);

  Kernel32() {
    void* module = __w32_pe_open("kernel32.dll");
    const auto symbol = [&](const char* name) { return __w32_pe_symbol(module, name); };
    open_process = reinterpret_cast<OpenProcessFn>(symbol("OpenProcess"));
    open_event = reinterpret_cast<OpenEventWFn>(symbol("OpenEventW"));
    wait = reinterpret_cast<WaitFn>(symbol("WaitForSingleObject"));
    exit_code = reinterpret_cast<ExitCodeFn>(symbol("GetExitCodeProcess"));
    terminate = reinterpret_cast<TerminateFn>(symbol("TerminateProcess"));
    close = reinterpret_cast<CloseFn>(symbol("CloseHandle"));
    snapshot = reinterpret_cast<SnapshotFn>(symbol("CreateToolhelp32Snapshot"));
    first = reinterpret_cast<ProcessFn>(symbol("Process32FirstW"));
    next = reinterpret_cast<ProcessFn>(symbol("Process32NextW"));
    module_file_name = reinterpret_cast<ModuleFileNameFn>(symbol("GetModuleFileNameW"));
  }

  fs::path runtime_updater() const {
    char16_t path[1024] = {};
    const std::uint32_t size = module_file_name(nullptr, path, 1024);
    if (size < 3 || size >= 1024 || path[1] != u':') return {};
    std::string linux_path = "/mnt/";
    linux_path += static_cast<char>(std::tolower(static_cast<unsigned char>(path[0])));
    for (std::uint32_t index = 2; index < size; ++index)
      linux_path += path[index] == u'\\' ? '/' : static_cast<char>(path[index]);
    return fs::path(linux_path).parent_path().parent_path() / "lib/blox7/blox7_updater";
  }

  std::uint32_t child_of(std::uint32_t parent) const {
    void* processes = snapshot(2, 0);
    if (processes == reinterpret_cast<void*>(static_cast<std::intptr_t>(-1))) return 0;
    ProcessEntry entry{};
    entry.size = sizeof entry;
    std::uint32_t child = 0;
    for (int more = first(processes, &entry); more && child == 0; more = next(processes, &entry)) {
      if (entry.parent == parent && std::u16string(entry.exe) == u"blox7.exe") child = entry.pid;
    }
    close(processes);
    return child;
  }

  OpenProcessFn open_process;
  OpenEventWFn open_event;
  WaitFn wait;
  ExitCodeFn exit_code;
  TerminateFn terminate;
  CloseFn close;
  SnapshotFn snapshot;
  ProcessFn first;
  ProcessFn next;
  ModuleFileNameFn module_file_name;
};

std::string self() {
  char path[4096] = {};
  const ssize_t size = readlink("/proc/self/exe", path, sizeof path - 1);
  return size > 0 ? std::string(path, static_cast<std::size_t>(size)) : std::string();
}

std::string read(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

bool wait_for(const fs::path& file, int seconds) {
  for (int wait = 0; wait < seconds * 100; ++wait) {
    if (fs::exists(file)) return true;
    usleep(10000);
  }
  return false;
}

pid_t spawn_self(const char* role) {
  std::string me = self();
  std::string argument = role;
  char* arguments[] = {me.data(), argument.data(), nullptr};
  pid_t pid = -1;
  return posix_spawn(&pid, me.c_str(), nullptr, nullptr, arguments, environ) == 0 ? pid : -1;
}

fs::path data_root() { return std::getenv("BLOX7_DATA_ROOT"); }

int preflight_updater() {
  const fs::path data = data_root();
  std::ofstream(data / "first") << (blox7::update::InGame() ? "game" : "none");
  wait_for(data / "go", 30);
  std::ofstream(data / "second") << (blox7::update::InGame() ? "game" : "none");
  return 0;
}

[[noreturn]] void preflight_owner() {
  blox7::runtime::GameRunning game;
  const blox7::runtime::ProcessEnvironment environment;
  const blox7::runtime::RuntimePaths paths = blox7::runtime::RuntimePaths::FromEnvironment(environment);
  std::thread([&] { blox7::runtime::RunPayloadUpdatePreflight(environment, paths); }).detach();
  wait_for(data_root() / "first", 30);
  std::_Exit(0);
}

[[noreturn]] void background_owner() {
  blox7::runtime::GameRunning game;
  const blox7::runtime::ProcessEnvironment environment;
  blox7::runtime::BackgroundPayloadUpdate update;
  update.Start(environment, blox7::runtime::RuntimePaths::FromEnvironment(environment), std::chrono::milliseconds(10));
  wait_for(data_root() / "die", 30);
  std::_Exit(0);
}

void updater_after_owner_died() {
  const fs::path data = "/tmp/updaterorphan/preflight";
  fs::create_directories(data);
  setenv("BLOX7_DATA_ROOT", data.c_str(), 1);
  setenv("BLOX7_UPDATE_HELPER", self().c_str(), 1);
  const pid_t owner = spawn_self("preflight-owner");
  int status = -1;
  if (owner > 0) waitpid(owner, &status, 0);
  std::ofstream(data / "go") << "go";
  wait_for(data / "second", 30);
  const std::string seen = read(data / "first") + "," + read(data / "second");
  std::printf("     blox7 exited with status %d in a game; its updater saw %s\n",
              WIFEXITED(status) ? WEXITSTATUS(status) : -1, seen.c_str());
  check(WIFEXITED(status) && WEXITSTATUS(status) == 0 && seen == "game,none",
        "an updater stops pacing once the blox7 that started it is gone");
}

void background_update_after_owner_died(const Kernel32& kernel32) {
  const fs::path data = "/tmp/updaterorphan/background";
  fs::create_directories(data);
  const fs::path updater = kernel32.runtime_updater();
  check(fs::is_regular_file(updater), "the updater is next to the runtime that runs this test");
  setenv("BLOX7_DATA_ROOT", data.c_str(), 1);
  setenv("BLOX7_UPDATE_HELPER", updater.c_str(), 1);
  const int lock = open((data / ".native-update.lock").c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
  check(lock >= 0 && flock(lock, LOCK_EX) == 0, "the test holds the update lock, so the updater waits for it");
  const pid_t owner = spawn_self("background-owner");
  void* owner_process =
      owner > 0 ? kernel32.open_process(kSynchronize, 0, static_cast<std::uint32_t>(owner)) : nullptr;
  std::uint32_t updater_pid = 0;
  for (int wait = 0; wait < 1000 && owner_process != nullptr && updater_pid == 0; ++wait) {
    updater_pid = kernel32.child_of(static_cast<std::uint32_t>(owner));
    if (updater_pid == 0) usleep(10000);
  }
  const std::string event_name = "Local\\Blox7GameRunning-" + std::to_string(owner);
  const std::u16string wide_event(event_name.begin(), event_name.end());
  void* event = kernel32.open_event(kSynchronize, 0, wide_event.c_str());
  void* updater_process =
      updater_pid != 0 ? kernel32.open_process(kSynchronize | kTerminate | kQueryLimitedInformation, 0, updater_pid)
                       : nullptr;
  const bool waiting = updater_process != nullptr && kernel32.wait(updater_process, 0) == kWaitTimeout;
  std::ofstream(data / "die") << "die";
  const bool owner_died = owner_process != nullptr && kernel32.wait(owner_process, 30000) == 0;
  const auto died = std::chrono::steady_clock::now();
  const bool ended = updater_process != nullptr && kernel32.wait(updater_process, 5000) == 0;
  const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - died).count();
  std::uint32_t code = 0;
  if (updater_process != nullptr) kernel32.exit_code(updater_process, &code);
  if (!ended && updater_process != nullptr) kernel32.terminate(updater_process, 1);
  std::printf("     blox7 %s; its background updater %s, exit code %u after %.2f s\n",
              owner_died ? "died in a game" : "did not die", ended ? "ended" : "kept waiting for the update lock",
              code, seconds);
  check(event != nullptr && waiting, "the background updater was running before blox7 died");
  check(owner_died && ended && code == 128 + 15,
        "a background update ends when the blox7 that started it dies, even while it waits for the lock");
  for (void* handle : {updater_process, event, owner_process}) {
    if (handle != nullptr) kernel32.close(handle);
  }
  if (owner > 0) waitpid(owner, nullptr, 0);
  if (lock >= 0) close(lock);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 3 && std::strcmp(argv[1], "update") == 0 && std::strcmp(argv[2], "--startup-preflight") == 0)
    return preflight_updater();
  if (argc == 2 && std::strcmp(argv[1], "preflight-owner") == 0) preflight_owner();
  if (argc == 2 && std::strcmp(argv[1], "background-owner") == 0) background_owner();
  fs::remove_all("/tmp/updaterorphan");
  unsetenv("BLOX7_SKIP_UPDATE_CHECK");
  unsetenv("BLOX7_ISOLATED_CANARY");
  unsetenv("ROBLOX_LIB_PATH");
  const Kernel32 kernel32;
  updater_after_owner_died();
  background_update_after_owner_died(kernel32);
  fs::remove_all("/tmp/updaterorphan");
  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
