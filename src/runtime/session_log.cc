#include "runtime/session_log.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifndef BLOX7_PROJECT_VERSION
#define BLOX7_PROJECT_VERSION "unknown"
#endif
#ifndef BLOX7_BUILD_GIT_COMMIT
#define BLOX7_BUILD_GIT_COMMIT "unknown"
#endif
#ifndef BLOX7_BUILD_GIT_DIRTY
#define BLOX7_BUILD_GIT_DIRTY "unknown"
#endif
#ifndef BLOX7_BUILD_TYPE
#define BLOX7_BUILD_TYPE "unknown"
#endif
#ifndef BLOX7_BUILD_COMPILER_ID
#define BLOX7_BUILD_COMPILER_ID "unknown"
#endif
#ifndef BLOX7_BUILD_COMPILER_VERSION
#define BLOX7_BUILD_COMPILER_VERSION "unknown"
#endif
#ifndef BLOX7_BUILD_TARGET_SYSTEM
#define BLOX7_BUILD_TARGET_SYSTEM "unknown"
#endif
#ifndef BLOX7_BUILD_TARGET_PROCESSOR
#define BLOX7_BUILD_TARGET_PROCESSOR "unknown"
#endif

extern "C" void __w32_before_exit(void (*hook)(int limit_ms));

namespace blox7 {
namespace runtime {
namespace {

std::atomic<bool> g_logger_running{false};
std::atomic<bool> g_logger_stopping{false};
std::atomic<pid_t> g_logger_thread{0};
std::atomic<std::uint32_t> g_drains_asked{0};
std::atomic<std::uint32_t> g_drains_done{0};

int LoggerWake() {
  static const int descriptor = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  return descriptor;
}

bool WakeLogger() {
  const std::uint64_t one = 1;
  return write(LoggerWake(), &one, sizeof one) == sizeof one;
}

void DrainSessionStreams(int limit_ms) {
  if (!g_logger_running.load(std::memory_order_acquire) ||
      g_logger_thread.load(std::memory_order_relaxed) == gettid()) {
    return;
  }
  const std::uint32_t ticket =
      g_drains_asked.fetch_add(1, std::memory_order_acq_rel) + 1;
  if (!WakeLogger()) return;
  for (int waited = 0; waited < limit_ms; ++waited) {
    const std::uint32_t done = g_drains_done.load(std::memory_order_acquire);
    if (static_cast<std::int32_t>(done - ticket) >= 0 ||
        !g_logger_running.load(std::memory_order_acquire)) {
      return;
    }
    usleep(1000);
  }
}

bool Enabled(const Environment& environment, std::string_view name) {
  const auto value = environment.Get(name);
  return value.has_value() && !value->empty() && *value != "0";
}

std::string LocalTimestamp(std::chrono::system_clock::time_point timestamp,
                           std::string_view format) {
  const std::time_t raw = std::chrono::system_clock::to_time_t(timestamp);
  std::tm local = {};
  if (localtime_r(&raw, &local) == nullptr) return "unknown";
  std::array<char, 64> output{};
  const std::string owned_format(format);
  if (std::strftime(output.data(), output.size(), owned_format.c_str(),
                    &local) == 0) {
    return "unknown";
  }
  return output.data();
}

std::string IsoLocalTimestamp(std::chrono::system_clock::time_point timestamp) {
  std::string formatted = LocalTimestamp(timestamp, "%Y-%m-%dT%H:%M:%S%z");
  if (formatted.size() >= 5) {
    const std::size_t offset = formatted.size() - 5;
    if ((formatted[offset] == '+' || formatted[offset] == '-') &&
        formatted[offset + 1] >= '0' && formatted[offset + 1] <= '9' &&
        formatted[offset + 2] >= '0' && formatted[offset + 2] <= '9' &&
        formatted[offset + 3] >= '0' && formatted[offset + 3] <= '9' &&
        formatted[offset + 4] >= '0' && formatted[offset + 4] <= '9') {
      formatted.insert(formatted.size() - 2, ":");
    }
  }
  return formatted;
}

bool EnsurePrivateDirectory(const std::filesystem::path& directory,
                            std::string* error) {
  std::error_code filesystem_error;
  std::filesystem::create_directories(directory, filesystem_error);
  if (filesystem_error) {
    *error =
        "cannot create session log directory: " + filesystem_error.message();
    return false;
  }
  const auto status =
      std::filesystem::symlink_status(directory, filesystem_error);
  if (filesystem_error || !std::filesystem::is_directory(status) ||
      std::filesystem::is_symlink(status)) {
    *error = "session log directory is invalid or a symlink";
    return false;
  }
  std::filesystem::permissions(directory, std::filesystem::perms::owner_all,
                               std::filesystem::perm_options::replace,
                               filesystem_error);
  if (filesystem_error) {
    *error = "cannot make session log directory private: " +
             filesystem_error.message();
    return false;
  }
  return true;
}

int CreateSessionFile(const std::filesystem::path& sessions,
                      std::chrono::system_clock::time_point started_at,
                      std::filesystem::path* path, std::string* error) {
  const std::string timestamp = LocalTimestamp(started_at, "%Y-%m-%d_%H-%M-%S");
  for (int collision = 1; collision <= 999; ++collision) {
    const std::string suffix =
        collision == 1 ? std::string() : "-" + std::to_string(collision);
    const std::filesystem::path candidate =
        sessions / (timestamp + suffix + ".log");
    const int descriptor =
        open(candidate.c_str(),
             O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (descriptor >= 0) {
      *path = candidate;
      return descriptor;
    }
    if (errno != EEXIST) {
      *error =
          "cannot create session log: " + std::string(std::strerror(errno));
      return -1;
    }
  }
  *error = "too many Blox7 sessions started in the same second";
  return -1;
}

constexpr std::size_t kKeptSessions = 100;
constexpr std::size_t kRemovedPerStart = 200;

bool IsSessionFile(const std::string& name) {
  constexpr std::string_view kPattern = "0000-00-00_00-00-00";
  constexpr std::string_view kExtension = ".log";
  if (name.size() < kPattern.size() + kExtension.size() ||
      name.compare(name.size() - kExtension.size(), kExtension.size(),
                   kExtension) != 0) {
    return false;
  }
  for (std::size_t at = 0; at < kPattern.size(); ++at) {
    if (kPattern[at] == '0' ? name[at] < '0' || name[at] > '9'
                            : name[at] != kPattern[at]) {
      return false;
    }
  }
  return true;
}

void RemoveOldSessions(const std::filesystem::path& sessions) {
  std::vector<std::string> names;
  std::error_code ignored;
  for (std::filesystem::directory_iterator entry(sessions, ignored), end;
       !ignored && entry != end; entry.increment(ignored)) {
    std::string name = entry->path().filename().string();
    if (IsSessionFile(name)) names.push_back(std::move(name));
  }
  if (names.size() <= kKeptSessions) return;
  std::sort(names.begin(), names.end());
  names.resize(std::min(names.size() - kKeptSessions, kRemovedPerStart));
  for (const std::string& name : names) {
    (void)unlink((sessions / name).c_str());
  }
}

bool UpdateLatestLink(const std::filesystem::path& logs_root,
                      const std::filesystem::path& session,
                      std::string* warning) {
  const std::filesystem::path latest = logs_root / "latest.log";
  const std::filesystem::path temporary =
      logs_root / (".latest.log." + std::to_string(getpid()));
  const std::filesystem::path target =
      std::filesystem::path("sessions") / session.filename();
  (void)unlink(temporary.c_str());
  if (link(session.c_str(), temporary.c_str()) != 0) {
    if (symlink(target.c_str(), temporary.c_str()) != 0) {
      *warning =
          "cannot update latest.log: " + std::string(std::strerror(errno));
      return false;
    }
  }
  bool replaced = rename(temporary.c_str(), latest.c_str()) == 0;
  if (!replaced && errno == EACCES && unlink(latest.c_str()) == 0) {
    replaced = rename(temporary.c_str(), latest.c_str()) == 0;
  }
  if (!replaced) {
    *warning =
        "cannot replace latest.log: " + std::string(std::strerror(errno));
    (void)unlink(temporary.c_str());
    return false;
  }
  return true;
}

constexpr std::array<std::string_view, 9> kTimedLines = {
    "[stage ",
    "  [compat]",
    "  [window]",
    "  [linker]",
    "  [ctor]",
    "  [engine]",
    "  [settings]",
    "  [auth]",
    "  [dns]",
};

bool TimedLine(std::string_view line) {
  return std::any_of(kTimedLines.begin(), kTimedLines.end(),
                     [line](std::string_view tag) {
                       return line.substr(0, tag.size()) == tag;
                     });
}

std::string Elapsed(std::chrono::steady_clock::time_point since) {
  const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - since)
                           .count();
  char text[32];
  std::snprintf(text, sizeof text, "+%lld.%03llds ", ms / 1000, ms % 1000);
  return text;
}

bool WriteAll(int descriptor, const char* bytes, std::size_t size) {
  std::size_t offset = 0;
  while (offset < size) {
    const ssize_t written = write(descriptor, bytes + offset, size - offset);
    if (written > 0) {
      offset += static_cast<std::size_t>(written);
      continue;
    }
    if (written < 0 && errno == EINTR) continue;
    return false;
  }
  return true;
}

void CopySessionStreams(int stdout_reader, int stderr_reader,
                        int log_descriptor, int original_stdout,
                        int original_stderr,
                        std::chrono::steady_clock::time_point started) {
  struct Source {
    int reader;
    int output;
    bool active;
    bool output_active;
    std::string held;
    std::chrono::steady_clock::time_point held_since;
    bool line_start;
  };
  g_logger_thread.store(gettid(), std::memory_order_relaxed);
  bool draining = false;
  std::uint32_t drain = 0;
  constexpr std::size_t kLongestHeldLine = 64 * 1024;
  constexpr std::chrono::milliseconds kLongestHold(200);
  std::array<Source, 2> sources = {
      {{stdout_reader, original_stdout, true, true, {}, {}, true},
       {stderr_reader, original_stderr, true, true, {}, {}, true}}};
  bool log_active = true;
  std::string stamped;
  const auto write_log = [&](Source& source, const char* bytes,
                             std::size_t size) {
    stamped.clear();
    for (std::size_t at = 0; at < size;) {
      const void* newline = std::memchr(bytes + at, '\n', size - at);
      const std::size_t end =
          newline == nullptr
              ? size
              : static_cast<std::size_t>(static_cast<const char*>(newline) -
                                         bytes) +
                    1;
      if (source.line_start &&
          TimedLine(std::string_view(bytes + at, end - at))) {
        stamped += Elapsed(started);
      }
      stamped.append(bytes + at, end - at);
      source.line_start = newline != nullptr;
      at = end;
    }
    if (log_active && !WriteAll(log_descriptor, stamped.data(), stamped.size())) {
      log_active = false;
    }
  };
  const auto write_held = [&](Source& source) {
    if (!source.held.empty()) {
      write_log(source, source.held.data(), source.held.size());
    }
    source.held.clear();
  };
  std::array<char, 32768> buffer{};
  while (sources[0].active || sources[1].active) {
    int wait_ms = -1;
    const auto now = std::chrono::steady_clock::now();
    for (Source& source : sources) {
      if (source.held.empty()) continue;
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
          source.held_since + kLongestHold - now);
      if (left.count() <= 0) {
        write_held(source);
      } else if (wait_ms < 0 || left.count() < wait_ms) {
        wait_ms = static_cast<int>(left.count());
      }
    }
    if (draining) wait_ms = 0;
    std::array<pollfd, 3> descriptors = {{{sources[0].reader, POLLIN, 0},
                                          {sources[1].reader, POLLIN, 0},
                                          {LoggerWake(), POLLIN, 0}}};
    if (!sources[0].active) descriptors[0].fd = -1;
    if (!sources[1].active) descriptors[1].fd = -1;
    const int poll_result =
        poll(descriptors.data(), descriptors.size(), wait_ms);
    if (poll_result < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if ((descriptors[2].revents & POLLIN) != 0) {
      std::uint64_t wakes = 0;
      (void)!read(LoggerWake(), &wakes, sizeof wakes);
      drain = g_drains_asked.load(std::memory_order_acquire);
      draining = true;
    } else if (draining && poll_result == 0) {
      for (Source& source : sources) write_held(source);
      g_drains_done.store(drain, std::memory_order_release);
      draining = false;
      if (g_logger_stopping.load(std::memory_order_acquire)) break;
    }
    for (std::size_t index = 0; index < sources.size(); ++index) {
      Source& source = sources[index];
      if (!source.active ||
          (descriptors[index].revents & (POLLIN | POLLHUP | POLLERR)) == 0) {
        continue;
      }
      const ssize_t bytes = read(source.reader, buffer.data(), buffer.size());
      if (bytes > 0) {
        const std::size_t size = static_cast<std::size_t>(bytes);
        std::size_t whole = size;
        while (whole > 0 && buffer[whole - 1] != '\n') --whole;
        if (whole == 0 && source.held.size() + size > kLongestHeldLine) {
          whole = size;
        }
        if (whole > 0 && !source.held.empty()) {
          source.held.append(buffer.data(), whole);
          write_held(source);
        } else if (whole > 0) {
          write_log(source, buffer.data(), whole);
        }
        if (whole < size) {
          if (source.held.empty()) {
            source.held_since = std::chrono::steady_clock::now();
          }
          source.held.append(buffer.data() + whole, size - whole);
        }
        if (source.output_active &&
            !WriteAll(source.output, buffer.data(), size)) {
          source.output_active = false;
        }
      } else if (bytes == 0 || errno != EINTR) {
        write_held(source);
        close(source.reader);
        source.reader = -1;
        source.active = false;
      }
    }
  }
  for (Source& source : sources) {
    write_held(source);
    if (source.active) close(source.reader);
  }
  g_logger_running.store(false, std::memory_order_release);
  if (log_active) (void)fsync(log_descriptor);
  close(log_descriptor);
  close(original_stdout);
  close(original_stderr);
}

std::filesystem::path ExecutablePath() {
  std::array<char, 4097> path{};
  const ssize_t size = readlink("/proc/self/exe", path.data(), path.size() - 1);
  if (size <= 0 || static_cast<std::size_t>(size) >= path.size()) return {};
  path[static_cast<std::size_t>(size)] = '\0';
  return path.data();
}

bool IsWithin(const std::filesystem::path& child,
              const std::filesystem::path& parent) {
  const auto relative = child.lexically_relative(parent);
  return !relative.empty() && !relative.is_absolute() &&
         *relative.begin() != "..";
}

std::string DisplayPath(const std::filesystem::path& path,
                        const RuntimePaths& paths) {
  if (path.empty()) return "unknown";
  if (IsWithin(path, paths.home())) {
    return (std::filesystem::path("~") / path.lexically_relative(paths.home()))
        .string();
  }
  return path.string();
}

std::string Trim(std::string value) {
  const auto first = std::find_if_not(value.begin(), value.end(), [](char c) {
    return std::isspace(static_cast<unsigned char>(c)) != 0;
  });
  const auto last = std::find_if_not(value.rbegin(), value.rend(), [](char c) {
                      return std::isspace(static_cast<unsigned char>(c)) != 0;
                    }).base();
  if (first >= last) return {};
  value = std::string(first, last);
  for (char& character : value) {
    const unsigned char byte = static_cast<unsigned char>(character);
    if (character == '"' || std::iscntrl(byte) != 0) character = ' ';
  }
  return value;
}

std::string CpuModel() {
  std::ifstream input("/proc/cpuinfo");
  std::string fallback;
  std::string line;
  while (std::getline(input, line)) {
    const std::size_t separator = line.find(':');
    if (separator == std::string::npos) continue;
    const std::string key = Trim(line.substr(0, separator));
    std::string value = Trim(line.substr(separator + 1));
    if (value.empty()) continue;
    if (key == "model name") return value;
    if (fallback.empty() && (key == "Hardware" || key == "Processor")) {
      fallback = std::move(value);
    }
  }
  if (!fallback.empty()) return fallback;
  return "unknown";
}

std::string TotalMemory() {
  std::ifstream input("/proc/meminfo");
  std::string key;
  std::uint64_t kibibytes = 0;
  while (input >> key) {
    if (key == "MemTotal:") {
      if (input >> kibibytes) {
        return std::to_string((kibibytes + 512U) / 1024U) + "MiB";
      }
      break;
    }
    input.ignore(std::numeric_limits<std::streamsize>::max(), '\n');
  }
  return "unknown";
}

struct SessionBuildInformation {
  std::string version;
  std::string git_commit;
  std::string git_dirty;
  std::string build_type;
  std::string compiler;
  std::string target;
};

SessionBuildInformation CurrentSessionBuildInformation() {
  SessionBuildInformation information;
  information.version = BLOX7_PROJECT_VERSION;
  information.git_commit = BLOX7_BUILD_GIT_COMMIT;
  information.git_dirty = BLOX7_BUILD_GIT_DIRTY;
  information.build_type = BLOX7_BUILD_TYPE;
  information.compiler = std::string(BLOX7_BUILD_COMPILER_ID) + " " +
                         BLOX7_BUILD_COMPILER_VERSION;
  information.target = std::string(BLOX7_BUILD_TARGET_SYSTEM) + "/" +
                       BLOX7_BUILD_TARGET_PROCESSOR;
  return information;
}

}  // namespace

SessionLog::~SessionLog() { Stop(); }

SessionLog::SessionLog(SessionLog&& other) noexcept {
  *this = std::move(other);
}

SessionLog& SessionLog::operator=(SessionLog&& other) noexcept {
  if (this == &other) return *this;
  Stop();
  attempted_ = other.attempted_;
  active_ = other.active_;
  original_stdout_ = other.original_stdout_;
  original_stderr_ = other.original_stderr_;
  latest_descriptor_ = other.latest_descriptor_;
  logger_thread_ = std::move(other.logger_thread_);
  started_at_ = other.started_at_;
  path_ = std::move(other.path_);
  error_ = std::move(other.error_);
  warning_ = std::move(other.warning_);
  other.attempted_ = false;
  other.active_ = false;
  other.original_stdout_ = -1;
  other.original_stderr_ = -1;
  other.latest_descriptor_ = -1;
  return *this;
}

SessionLog SessionLog::Start(const Environment& environment,
                             const RuntimePaths& paths,
                             std::chrono::system_clock::time_point started_at) {
  SessionLog result;
  result.started_at_ = started_at;
  if (Enabled(environment, "BLOX7_DISABLE_SESSION_LOG") ||
      Enabled(environment, "BLOX7_ISOLATED_CANARY")) {
    return result;
  }
  result.attempted_ = true;
  std::cout.flush();
  std::cerr.flush();
  (void)fflush(nullptr);

  const std::filesystem::path sessions = paths.logs_root() / "sessions";
  if (!EnsurePrivateDirectory(paths.logs_root(), &result.error_) ||
      !EnsurePrivateDirectory(sessions, &result.error_)) {
    return result;
  }
  const int log_descriptor =
      CreateSessionFile(sessions, started_at, &result.path_, &result.error_);
  if (log_descriptor < 0) return result;
  RemoveOldSessions(sessions);

  std::array<int, 2> stdout_pipe = {-1, -1};
  std::array<int, 2> stderr_pipe = {-1, -1};
  result.original_stdout_ = fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 3);
  result.original_stderr_ = fcntl(STDERR_FILENO, F_DUPFD_CLOEXEC, 3);
  if (result.original_stdout_ < 0 || result.original_stderr_ < 0 ||
      pipe2(stdout_pipe.data(), O_CLOEXEC) != 0 ||
      pipe2(stderr_pipe.data(), O_CLOEXEC) != 0) {
    result.error_ = "cannot prepare session log streams: " +
                    std::string(std::strerror(errno));
    if (stdout_pipe[0] >= 0) close(stdout_pipe[0]);
    if (stdout_pipe[1] >= 0) close(stdout_pipe[1]);
    if (stderr_pipe[0] >= 0) close(stderr_pipe[0]);
    if (stderr_pipe[1] >= 0) close(stderr_pipe[1]);
    if (result.original_stdout_ >= 0) close(result.original_stdout_);
    if (result.original_stderr_ >= 0) close(result.original_stderr_);
    result.original_stdout_ = -1;
    result.original_stderr_ = -1;
    close(log_descriptor);
    (void)unlink(result.path_.c_str());
    return result;
  }

  // no fork on windows so the tee is a thread
  const int tee_stdout = fcntl(result.original_stdout_, F_DUPFD_CLOEXEC, 3);
  const int tee_stderr = fcntl(result.original_stderr_, F_DUPFD_CLOEXEC, 3);
  const bool tee_started = tee_stdout >= 0 && tee_stderr >= 0;
  if (tee_started) {
    g_logger_stopping.store(false, std::memory_order_relaxed);
    g_logger_running.store(true, std::memory_order_release);
    __w32_before_exit(&DrainSessionStreams);
    result.logger_thread_ =
        std::thread(CopySessionStreams, stdout_pipe[0], stderr_pipe[0],
                    log_descriptor, tee_stdout, tee_stderr,
                    std::chrono::steady_clock::now());
  } else {
    result.error_ = "cannot start session log writer thread";
    if (tee_stdout >= 0) close(tee_stdout);
    if (tee_stderr >= 0) close(tee_stderr);
    close(stdout_pipe[0]);
    close(stdout_pipe[1]);
    close(stderr_pipe[0]);
    close(stderr_pipe[1]);
    close(result.original_stdout_);
    close(result.original_stderr_);
    result.original_stdout_ = -1;
    result.original_stderr_ = -1;
    close(log_descriptor);
    (void)unlink(result.path_.c_str());
    return result;
  }
  int redirect_error = 0;
  const bool stdout_redirected =
      dup2(stdout_pipe[1], STDOUT_FILENO) == STDOUT_FILENO;
  if (!stdout_redirected) redirect_error = errno;
  const bool stderr_redirected =
      dup2(stderr_pipe[1], STDERR_FILENO) == STDERR_FILENO;
  if (!stderr_redirected && redirect_error == 0) redirect_error = errno;
  close(stdout_pipe[1]);
  close(stderr_pipe[1]);
  if (!stdout_redirected || !stderr_redirected) {
    if (stdout_redirected) {
      (void)dup2(result.original_stdout_, STDOUT_FILENO);
    }
    if (stderr_redirected) {
      (void)dup2(result.original_stderr_, STDERR_FILENO);
    }
    close(result.original_stdout_);
    close(result.original_stderr_);
    result.original_stdout_ = -1;
    result.original_stderr_ = -1;
    result.logger_thread_.join();
    result.error_ = "cannot activate session log streams: " +
                    std::string(std::strerror(redirect_error));
    (void)unlink(result.path_.c_str());
    return result;
  }
  (void)setvbuf(stdout, nullptr, _IOLBF, BUFSIZ);

  result.active_ = true;
  if (UpdateLatestLink(paths.logs_root(), result.path_, &result.warning_)) {
    result.latest_descriptor_ =
        open((paths.logs_root() / "latest.log").c_str(),
             O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  }
  return result;
}

std::string SessionLog::Header(const RuntimePaths& paths,
                               std::string_view graphics_backend) const {
  const SessionBuildInformation build = CurrentSessionBuildInformation();
  const std::filesystem::path executable = ExecutablePath();
  struct utsname system = {};
  const bool has_system = uname(&system) == 0;
  const unsigned int threads = std::thread::hardware_concurrency();

  std::ostringstream output;
  output << "[blox7] version=" << build.version
         << " commit=" << build.git_commit;
  if (build.git_dirty == "true") {
    output << " dirty=true";
  } else if (build.git_dirty == "unknown") {
    output << " dirty=unknown";
  }
  output << " build=" << build.build_type << " compiler=\"" << build.compiler
         << "\"\n"
         << "[blox7] started=" << IsoLocalTimestamp(started_at_)
         << " target=" << build.target;
  if (has_system) {
    output << " host=\"" << system.sysname << ' ' << system.release << ' '
           << system.machine << '"';
  }
  output << " pid=" << getpid() << '\n'
         << "[blox7] cpu=\"" << CpuModel() << "\" threads=";
  if (threads == 0) {
    output << "unknown";
  } else {
    output << threads;
  }
  output << " ram=" << TotalMemory() << " graphics="
         << (graphics_backend.empty() ? "unknown" : graphics_backend) << '\n'
         << "[blox7] executable=" << DisplayPath(executable, paths)
         << " config=" << DisplayPath(paths.config_file(), paths) << '\n'
         << "[blox7] log=" << DisplayPath(path_, paths) << '\n';
  if (!warning_.empty()) output << "[blox7] warning=" << warning_ << '\n';
  return output.str();
}

void SessionLog::Stop() {
  if (!active_) return;
  std::cout.flush();
  std::cerr.flush();
  (void)fflush(nullptr);
  (void)dup2(original_stdout_, STDOUT_FILENO);
  (void)dup2(original_stderr_, STDERR_FILENO);
  close(original_stdout_);
  close(original_stderr_);
  original_stdout_ = -1;
  original_stderr_ = -1;
  g_logger_stopping.store(true, std::memory_order_release);
  (void)WakeLogger();
  if (logger_thread_.joinable()) logger_thread_.join();
  if (latest_descriptor_ >= 0) close(latest_descriptor_);
  latest_descriptor_ = -1;
  active_ = false;
}

void SessionLog::Exit(int status) {
  Stop();
  std::cout.flush();
  std::cerr.flush();
  std::_Exit(status);
}

}  // namespace runtime
}  // namespace blox7
