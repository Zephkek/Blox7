#include "update/readiness_canary.h"

#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "blox7/graphics/roblox_renderer_checks.h"
#include "direct3d9/table_file.h"

extern char** environ;

namespace blox7::update {
namespace {

bool IsEnvironmentEntry(std::string_view entry, std::string_view name) {
  return entry.size() > name.size() && entry[name.size()] == '=' &&
         entry.substr(0, name.size()) == name;
}

std::optional<std::string> EnvironmentValue(std::string_view name) {
  for (char** entry = environ; entry != nullptr && *entry != nullptr; ++entry) {
    if (IsEnvironmentEntry(*entry, name)) {
      return std::string(*entry + name.size() + 1U);
    }
  }
  return std::nullopt;
}

constexpr std::string_view kEngineStartLine =
    "[engine] creating startup thread";
constexpr std::string_view kOutOfMemory = "Windows ran out of memory";
constexpr std::string_view kDirect3D9End = ", exiting with code 0xD3D9";
constexpr std::string_view kDirect3D9Tag = "[d3d9] ";
constexpr std::string_view kDirect3D9Record = "d3d9-failure.txt";
constexpr std::string_view kRecordedReason = "reason: ";
constexpr int kSlowStartFactor = 30;
constexpr int kLongestCanarySeconds = 600;
constexpr std::size_t kToldLines = 25;
constexpr std::size_t kToldLineBytes = 300;

void AddInherited(std::string_view name, std::vector<std::string>* output) {
  const auto value = EnvironmentValue(name);
  if (value.has_value() && value->find('\0') == std::string::npos) {
    output->push_back(std::string(name) + "=" + *value);
  }
}

std::filesystem::path UniqueDirectory(const std::filesystem::path& parent,
                                      std::string_view prefix,
                                      std::string* error) {
  std::error_code filesystem_error;
  std::filesystem::create_directories(parent, filesystem_error);
  if (filesystem_error) {
    *error = "cannot create canary parent directory";
    return {};
  }
  std::string pattern = (parent / (std::string(prefix) + "-XXXXXX")).string();
  std::vector<char> mutable_pattern(pattern.begin(), pattern.end());
  mutable_pattern.push_back('\0');
  char* created = mkdtemp(mutable_pattern.data());
  if (created == nullptr) {
    *error = "cannot create isolated canary directory";
    return {};
  }
  return created;
}

std::string ReadLog(const std::filesystem::path& path, std::string* error) {
  const int descriptor = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  if (descriptor < 0) {
    *error = "canary readiness log is unavailable";
    return {};
  }
  struct stat metadata = {};
  if (fstat(descriptor, &metadata) != 0 || !S_ISREG(metadata.st_mode) ||
      metadata.st_size < 0 || metadata.st_size > 64 * 1024 * 1024) {
    close(descriptor);
    *error = "canary readiness log is invalid or excessive";
    return {};
  }
  std::string contents;
  contents.reserve(static_cast<std::size_t>(metadata.st_size));
  std::array<char, 64U * 1024U> buffer{};
  while (true) {
    const ssize_t bytes = read(descriptor, buffer.data(), buffer.size());
    if (bytes == 0) break;
    if (bytes < 0) {
      if (errno == EINTR) continue;
      close(descriptor);
      *error = "cannot read canary readiness log";
      return {};
    }
    contents.append(buffer.data(), static_cast<std::size_t>(bytes));
  }
  close(descriptor);
  return contents;
}

bool HasPositiveNumberAfter(std::string_view log, std::string_view marker) {
  std::size_t position = 0;
  while ((position = log.find(marker, position)) != std::string_view::npos) {
    position += marker.size();
    std::uint64_t value = 0;
    bool digit = false;
    while (position < log.size() && log[position] >= '0' &&
           log[position] <= '9') {
      digit = true;
      value = value * 10U + static_cast<unsigned char>(log[position] - '0');
      ++position;
    }
    if (digit && value > 0) return true;
  }
  return false;
}

std::string Direct3D9Reason(std::string_view log) {
  const std::size_t end = log.rfind(kDirect3D9End);
  const std::size_t tag =
      end == log.npos ? end : log.rfind(kDirect3D9Tag, end);
  if (tag == log.npos) return {};
  const std::size_t start = tag + kDirect3D9Tag.size();
  return std::string(log.substr(start, end - start));
}

std::string RecordedReason(const std::filesystem::path& record) {
  std::ifstream input(record, std::ios::binary);
  for (std::string line; std::getline(input, line);) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.rfind(kRecordedReason, 0) == 0)
      return line.substr(kRecordedReason.size());
  }
  return {};
}

bool ValidateAudio(std::string_view log, bool require_clean_shutdown,
                   std::string* error) {
  if (log.find("[blox7][audio] fmod_java init_failed") != log.npos ||
      log.find("[blox7][audio] fmod_java write_failed") != log.npos ||
      log.find("[blox7][audio] fmod_java close_failed") != log.npos) {
    *error = "graphics canary observed an FMOD audio failure";
    return false;
  }
  const bool opensl = HasPositiveNumberAfter(
      log, "[blox7][audio] OpenSL playback activity: submitted_buffers=");
  const bool fmod = HasPositiveNumberAfter(
      log, "[blox7][audio] fmod_java first_submission submitted_buffers=");
  if (opensl &&
      (!HasPositiveNumberAfter(
           log,
           "[blox7][audio] OpenSL playback evidence: consumed_buffers=") ||
       (require_clean_shutdown &&
        (log.find("[blox7][audio] OpenSL player shutdown: submitted=") ==
             log.npos ||
         log.find("clean=true") == log.npos)))) {
    *error =
        "graphics canary submitted OpenSL audio without clean consumption";
    return false;
  }
  if (fmod &&
      (!HasPositiveNumberAfter(log, "consumed_buffers=") ||
       (require_clean_shutdown &&
        (log.find(
             "[blox7][audio] fmod_java shutdown submitted_buffers=") ==
             log.npos ||
         log.find("pending_buffers=0") == log.npos)))) {
    *error = "graphics canary submitted FMOD audio without clean consumption";
    return false;
  }
  return true;
}

bool ValidatePresentEvidence(CanaryGraphicsBackend backend,
                             std::string_view log, std::string* error) {
  constexpr std::array<std::string_view, 3> kRequiredMarkers = {
      "[compat] legacy binary patches: disabled",
      "[compat] signal-recovery handler disabled",
      "[compat] native allocator retained; host allocator bridges disabled",
  };
  for (const std::string_view marker : kRequiredMarkers) {
    if (log.find(marker) == log.npos) {
      *error = "graphics readiness marker is missing: " + std::string(marker);
      return false;
    }
  }
  if (backend == CanaryGraphicsBackend::kDirectVulkan) {
    if (log.find("[window] first Roblox Vulkan frame presented") ==
        log.npos) {
      *error = "Vulkan readiness marker is missing: "
               "[window] first Roblox Vulkan frame presented";
      return false;
    }
    if (!HasPositiveNumberAfter(log, "[window] vkQueuePresentKHR #")) {
      *error = "Vulkan readiness marker is missing: real queue present";
      return false;
    }
  } else if (backend == CanaryGraphicsBackend::kDirect3D9) {
    if (log.find("[window] first Roblox Direct3D 9 frame presented") ==
            log.npos ||
        !HasPositiveNumberAfter(log, "[window] Direct3D 9 present #")) {
      *error = "Direct3D 9 readiness marker is missing: real present";
      return false;
    }
  } else {
    for (const std::string_view marker : {
             std::string_view(
                 "[window] EGL context and surface initialized via SDL3"),
             std::string_view("[window] OpenGL ES context version=3."),
             std::string_view("[window] first Roblox frame presented")}) {
      if (log.find(marker) == log.npos) {
        *error =
            "OpenGL readiness marker is missing: " + std::string(marker);
        return false;
      }
    }
    if (!HasPositiveNumberAfter(log, "[window] SwapBuffers #")) {
      *error = "OpenGL readiness marker is missing: real EGL swap";
      return false;
    }
  }
  if (log.find("[FATAL]") != log.npos ||
      log.find("Segmentation fault") != log.npos ||
      log.find("core dumped") != log.npos) {
    *error = "graphics readiness log contains a fatal process failure";
    return false;
  }
  return true;
}

}  // namespace

std::string_view CanaryGraphicsBackendName(CanaryGraphicsBackend backend) {
  switch (backend) {
    case CanaryGraphicsBackend::kDirectVulkan:
      return "direct-vulkan";
    case CanaryGraphicsBackend::kOpenGlEs:
      return "opengl";
    case CanaryGraphicsBackend::kDirect3D9:
      return "direct3d9";
    case CanaryGraphicsBackend::kSystemEgl:
      return "system";
  }
  return "direct-vulkan";
}

bool ParseCanaryGraphicsBackend(std::string_view name,
                                CanaryGraphicsBackend* backend) {
  if (backend == nullptr) return false;
  if (name.empty() || name == "vulkan" || name == "native-vulkan" ||
      name == "direct-vulkan") {
    *backend = CanaryGraphicsBackend::kDirectVulkan;
    return true;
  }
  if (name == "gles" || name == "opengl") {
    *backend = CanaryGraphicsBackend::kOpenGlEs;
    return true;
  }
  if (name == "direct3d9") {
    *backend = CanaryGraphicsBackend::kDirect3D9;
    return true;
  }
  if (name == "auto" || name == "system") {
    *backend = CanaryGraphicsBackend::kSystemEgl;
    return true;
  }
  return false;
}

bool ValidateReadinessLog(CanaryGraphicsBackend backend, std::string_view log,
                          std::string* error) {
  if (!ValidatePresentEvidence(backend, log, error)) {
    return false;
  }
  constexpr std::string_view kStoppedMarker =
      "[main] Roblox lifecycle shutdown: Stopped";
  if (log.find(kStoppedMarker) == log.npos) {
    *error =
        "graphics readiness marker is missing: " + std::string(kStoppedMarker);
    return false;
  }
  if (backend == CanaryGraphicsBackend::kDirectVulkan &&
      log.find("[vulkan] SDL WSI adapter shut down") == log.npos) {
    *error = "Vulkan readiness marker is missing: "
             "[vulkan] SDL WSI adapter shut down";
    return false;
  }
  return ValidateAudio(log, true, error);
}

bool ValidateTeardownCrashLog(CanaryGraphicsBackend backend,
                              std::string_view log, std::string* error) {
  if (!ValidatePresentEvidence(backend, log, error)) {
    return false;
  }
  for (const std::string_view marker : {
           std::string_view("[window] automatic exit requested"),
           std::string_view("[main] window closed, shutting down"),
       }) {
    if (log.find(marker) == log.npos) {
      *error = "graphics readiness marker is missing: " + std::string(marker);
      return false;
    }
  }
  return ValidateAudio(log, false, error);
}

namespace {

void TellLastLines(const std::filesystem::path& path) {
  std::string error;
  std::istringstream log(ReadLog(path, &error));
  std::deque<std::string> lines;
  for (std::string line; std::getline(log, line);) {
    while (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty()) continue;
    std::size_t size = std::min(line.size(), kToldLineBytes);
    while (size < line.size() && size > 0 &&
           (static_cast<unsigned char>(line[size]) & 0xc0U) == 0x80U)
      --size;
    lines.push_back(line.substr(0, size));
    if (lines.size() > kToldLines) lines.pop_front();
  }
  std::fprintf(stderr, "  [update] the graphics canary failed, %s\n",
               !error.empty()  ? error.c_str()
               : lines.empty() ? "it wrote nothing"
                               : "its last lines:");
  for (const std::string& line : lines)
    std::fprintf(stderr, "  | %s\n", line.c_str());
}

CanaryResult StartCanary(const CanaryOptions& options) {
  CanaryResult result;
  if (options.timeout_seconds < 1 ||
      options.timeout_seconds > kLongestCanarySeconds) {
    result.error = "canary timeout must be between 1 and 600 seconds";
    return result;
  }
  std::error_code filesystem_error;
  const auto runtime_status =
      std::filesystem::symlink_status(options.runtime_binary, filesystem_error);
  if (filesystem_error || !std::filesystem::is_regular_file(runtime_status) ||
      std::filesystem::is_symlink(runtime_status) ||
      access(options.runtime_binary.c_str(), X_OK) != 0) {
    result.error = "canary runtime is not an executable regular file";
    return result;
  }
  const std::filesystem::path isolated = UniqueDirectory(
      options.cache_root, ".native-update-canary", &result.error);
  if (!result.error.empty()) return result;
  for (const std::string_view child :
       {"home", "data", "cache", "state", "config"}) {
    std::filesystem::create_directories(isolated / child, filesystem_error);
    if (filesystem_error) {
      result.error = "cannot create isolated canary roots";
      std::filesystem::remove_all(isolated, filesystem_error);
      return result;
    }
  }
  const std::filesystem::path log_directory =
      options.state_root / "logs/update-canary";
  std::filesystem::create_directories(log_directory, filesystem_error);
  result.log_path =
      log_directory /
      (std::string(CanaryGraphicsBackendName(options.graphics_backend)) + "-" +
       std::to_string(getpid()) + "-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()) +
       ".log");
  const int log_descriptor =
      open(result.log_path.c_str(),
           O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (log_descriptor < 0) {
    result.error = "cannot create canary readiness log";
    std::filesystem::remove_all(isolated, filesystem_error);
    return result;
  }

  std::vector<std::string> environment;
  for (const std::string_view name : {
           "XDG_RUNTIME_DIR",
           "SDL_VIDEO_DRIVER",
           "SDL_VIDEODRIVER",
           "LANG",
           "LANGUAGE",
           "TZ",
           "VK_DRIVER_FILES",
           "VK_ICD_FILENAMES",
           "VK_LOADER_DRIVERS_SELECT",
           "BLOX7_VULKAN_DEVICE",
           "BLOX7_ANGLE",
           "BLOX7_ANGLE_FEATURE_LEVEL",
           "LIBGL_ALWAYS_SOFTWARE",
           "GALLIUM_DRIVER",
           "__VK_LAYER_NV_optimus",
           "LD_LIBRARY_PATH",
           "BLOX7_RUNTIME_LIBRARY_DIR",
           "BLOX7_GLES_LIBRARY",
           "BLOX7_CA_BUNDLE",
           "http_proxy",
           "https_proxy",
           "all_proxy",
           "no_proxy",
           "NO_PROXY",
       }) {
    AddInherited(name, &environment);
  }
  const auto add = [&](std::string_view name,
                       const std::filesystem::path& value) {
    environment.push_back(std::string(name) + "=" + value.string());
  };
  add("HOME", isolated / "home");
  add("XDG_DATA_HOME", isolated / "data");
  add("XDG_CACHE_HOME", isolated / "cache");
  add("XDG_STATE_HOME", isolated / "state");
  add("XDG_CONFIG_HOME", isolated / "config");
  add("BLOX7_DATA_ROOT", isolated / "data");
  add("BLOX7_CACHE_ROOT", isolated / "cache");
  add("BLOX7_STATE_ROOT", isolated / "state");
  add("BLOX7_CONFIG_ROOT", isolated / "config");
  add("ROBLOX_LIB_PATH", options.payload_directory / "libroblox.so");
  add("BLOX7_ASSET_ROOT", options.payload_directory / "assets");
  add("BLOX7_ASSET_PATH", options.payload_directory / "assets/content");
  add("BLOX7_COMPATIBILITY_MANIFEST", options.compatibility_manifest);
  if (!options.shader_table.empty()) {
    const std::filesystem::path folder = isolated / "cache" / B9SH_CACHE_DIR;
    std::filesystem::create_directories(folder, filesystem_error);
    std::filesystem::copy_file(options.shader_table,
                               folder / options.shader_table.filename(),
                               filesystem_error);
  }
  if (options.probation_candidate()) {
    add("BLOX7_HOST_ABI_PROFILE_FILE", options.host_abi_profile);
    environment.push_back("BLOX7_HOST_ABI_CANARY=1");
    environment.push_back("BLOX7_ALLOW_CANDIDATE_HOST_ABI=1");
  }
  environment.insert(environment.end(),
                     {
                         "BLOX7_SKIP_UPDATE_CHECK=1",
                         "BLOX7_ISOLATED_CANARY=1",
                         "BLOX7_ALLOW_NO_COOKIE_LUA_APP=1",
                         "BLOX7_SKIP_FIRST_LAUNCH_LOGIN=1",
                         "BLOX7_IGNORE_WINDOW_CLOSE=1",
                         "BLOX7_DISABLE_SUPPORT_BUNDLE=1",
                         "BLOX7_ENGINE_TRACE=1",
                         "BLOX7_WINDOW_TRACE=1",
                         "BLOX7_EGL_TRACE=1",
                         "BLOX7_REQUIRE_REAL_GRAPHICS=1",
                         "BLOX7_SHOW_WINDOW_ON_FIRST_SWAP=0",
                         "BLOX7_NO_DIALOGS=1",
                         "BLOX7_AUTO_EXIT_AFTER_PRESENT_MS=5000",
                         "BLOX7_STARTUP_THREAD_TIMEOUT_MS=120000",
                         "BLOX7_CLIENT_SETTINGS_OVERRIDES_JSON={}",
                     });
  if (options.graphics_backend == CanaryGraphicsBackend::kDirectVulkan) {
    environment.insert(
        environment.end(),
        {"BLOX7_GRAPHICS_BACKEND=direct-vulkan",
         "BLOX7_PRELOAD_VULKAN_SHIM=1"});
  } else {
    environment.insert(
        environment.end(),
        {"BLOX7_GRAPHICS_BACKEND=" +
             std::string(CanaryGraphicsBackendName(options.graphics_backend)),
         "BLOX7_PRELOAD_VULKAN_SHIM=0"});
  }
  std::vector<char*> environment_pointers;
  for (std::string& entry : environment)
    environment_pointers.push_back(entry.data());
  environment_pointers.push_back(nullptr);
  std::string binary = options.runtime_binary.string();
  char allow_unverified[] = "--allow-unverified-build";
  char* arguments[] = {
      binary.data(),
      options.probation_candidate() ? allow_unverified : nullptr, nullptr};
  posix_spawn_file_actions_t actions;
  int spawn_status = posix_spawn_file_actions_init(&actions);
  if (spawn_status == 0) {
    spawn_status = posix_spawn_file_actions_adddup2(&actions, log_descriptor,
                                                    STDOUT_FILENO);
  }
  if (spawn_status == 0) {
    spawn_status = posix_spawn_file_actions_adddup2(&actions, log_descriptor,
                                                    STDERR_FILENO);
  }
  pid_t child = -1;
  if (spawn_status == 0) {
    spawn_status = posix_spawn(&child, options.runtime_binary.c_str(), &actions,
                               nullptr, arguments, environment_pointers.data());
  }
  posix_spawn_file_actions_destroy(&actions);
  close(log_descriptor);
  if (spawn_status != 0) {
    result.error = "cannot start graphics canary: " +
                   std::string(std::strerror(spawn_status));
    std::filesystem::remove_all(isolated, filesystem_error);
    return result;
  }

  const auto started = std::chrono::steady_clock::now();
  auto deadline = started + std::chrono::seconds(options.timeout_seconds);
  auto next_look = started;
  bool engine_reached = false;
  int status = 0;
  while (true) {
    const pid_t waited = waitpid(child, &status, WNOHANG);
    if (waited == child) break;
    if (waited < 0 && errno != EINTR) {
      result.error = "cannot wait for graphics canary";
      break;
    }
    const auto now = std::chrono::steady_clock::now();
    if (!engine_reached && now >= next_look) {
      next_look = now + std::chrono::seconds(1);
      std::string unread;
      if (ReadLog(result.log_path, &unread).find(kEngineStartLine) !=
          std::string::npos) {
        engine_reached = true;
        const auto allowed = std::min<std::chrono::steady_clock::duration>(
            kSlowStartFactor * (now - started),
            std::chrono::seconds(kLongestCanarySeconds));
        if (started + allowed > deadline) {
          deadline = started + allowed;
          std::fprintf(
              stderr, "  [update] slow start, the graphics canary gets %lld s\n",
              static_cast<long long>(
                  std::chrono::duration_cast<std::chrono::seconds>(allowed)
                      .count()));
        }
      }
    }
    if (now >= deadline) {
      kill(child, SIGTERM);
      const auto kill_deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (std::chrono::steady_clock::now() < kill_deadline &&
             waitpid(child, &status, WNOHANG) == 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
      }
      if (waitpid(child, &status, WNOHANG) == 0) {
        kill(child, SIGKILL);
        (void)waitpid(child, &status, 0);
      }
      result.error = "graphics canary timed out";
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  const std::string recorded =
      options.graphics_backend == CanaryGraphicsBackend::kDirect3D9
          ? RecordedReason(isolated / "state" / kDirect3D9Record)
          : std::string();
  std::filesystem::remove_all(isolated, filesystem_error);
  if (!result.error.empty()) return result;
  result.exit_code = WIFEXITED(status)
                         ? WEXITSTATUS(status)
                         : 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
  std::string log_error;
  const std::string log = ReadLog(result.log_path, &log_error);
  const bool driver_teardown_crash =
      (WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV) ||
      (WIFEXITED(status) && WEXITSTATUS(status) == 128);
  if (result.exit_code != 0) {
    std::string direct3d9 = Direct3D9Reason(log);
    if (direct3d9.empty()) direct3d9 = recorded;
    result.error =
        log.find(kOutOfMemory) != log.npos
            ? std::string(kOutOfMemory)
        : !direct3d9.empty() ? "Direct3D 9: " + direct3d9
        : log.find(graphics::kNoGles3Line) != log.npos
            ? std::string(graphics::kNoGles3Reason)
            : "graphics canary exited with status " +
                  std::to_string(result.exit_code);
    if (driver_teardown_crash && log_error.empty() &&
        ValidateTeardownCrashLog(options.graphics_backend, log,
                                 &log_error)) {
      std::fprintf(stderr,
                   "  [update] graphics canary exited with status %d during "
                   "teardown after proving readiness\n",
                   result.exit_code);
      result.error.clear();
      result.teardown_crash = true;
    }
    return result;
  }
  if (!log_error.empty()) {
    result.error = log_error;
    return result;
  }
  if (!ValidateReadinessLog(options.graphics_backend, log, &result.error)) {
    return result;
  }
  return result;
}

}  // namespace

CanaryResult RunReadinessCanary(const CanaryOptions& options) {
  CanaryResult result = StartCanary(options);
  if (!result.error.empty() && !result.log_path.empty())
    TellLastLines(result.log_path);
  return result;
}

}  // namespace blox7::update
