#include "runtime/d3d9_failure.h"

#include <fcntl.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <mutex>
#include <system_error>

#include "runtime/environment.h"
#include "runtime/runtime_paths.h"

namespace blox7 {
namespace runtime {
namespace {

constexpr std::size_t kReasonLimit = 400;
constexpr std::size_t kFieldLimit = 160;

struct FailureState {
  std::mutex mutex;
  std::filesystem::path file;
  std::string gpu;
  std::string driver;
};

FailureState& State() {
  static auto* const state = new FailureState;
  return *state;
}

std::atomic<bool> g_recorded{false};

std::string Kind(std::string_view kind) {
  std::string out;
  for (const char ch : kind) {
    if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-') {
      out += ch;
    } else if (ch >= 'A' && ch <= 'Z') {
      out += static_cast<char>(ch - 'A' + 'a');
    }
    if (out.size() >= 32) break;
  }
  return out.empty() ? std::string("unknown") : out;
}

bool TakeValue(std::string_view line, std::string_view key,
               std::string* value) {
  if (line.size() < key.size() + 1 || line.substr(0, key.size()) != key ||
      line[key.size()] != ':') {
    return false;
  }
  line.remove_prefix(key.size() + 1);
  while (!line.empty() && line.front() == ' ') line.remove_prefix(1);
  *value = std::string(line);
  return true;
}

bool WriteAll(int fd, const std::string& text) {
  std::size_t done = 0;
  while (done < text.size()) {
    const ssize_t n = write(fd, text.data() + done, text.size() - done);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return false;
    done += static_cast<std::size_t>(n);
  }
  return true;
}

}  // namespace

std::string Direct3D9FailureLine(std::string_view text, std::size_t limit) {
  std::string out;
  for (const char ch : text) {
    const unsigned char byte = static_cast<unsigned char>(ch);
    out += byte < 0x20 || byte == 0x7F ? ' ' : ch;
  }
  const std::size_t first = out.find_first_not_of(' ');
  if (first == std::string::npos) return {};
  out.erase(0, first);
  out.erase(out.find_last_not_of(' ') + 1);
  if (out.size() > limit) {
    std::size_t cut = limit;
    while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) {
      --cut;
    }
    out.resize(cut);
  }
  return out;
}

std::string FormatDirect3D9Failure(const Direct3D9Failure& failure) {
  std::string text(kDirect3D9FailureHeader);
  text += "\npid: " + std::to_string(failure.pid);
  text += "\nkind: " + Kind(failure.kind);
  text += "\ngpu: " + Direct3D9FailureLine(failure.gpu, kFieldLimit);
  text += "\ndriver: " + Direct3D9FailureLine(failure.driver, kFieldLimit);
  text += "\nreason: " + Direct3D9FailureLine(failure.reason, kReasonLimit);
  text += "\n\n";
  text += failure.detail;
  if (!failure.detail.empty() && failure.detail.back() != '\n') text += '\n';
  return text;
}

bool ParseDirect3D9Failure(std::string_view text, Direct3D9Failure* failure) {
  if (failure == nullptr) return false;
  *failure = {};
  bool header = false;
  bool kind = false;
  while (!text.empty()) {
    const std::size_t end = text.find('\n');
    std::string_view line = text.substr(0, end);
    text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    if (!header) {
      if (line != kDirect3D9FailureHeader) return false;
      header = true;
      continue;
    }
    if (line.empty()) {
      failure->detail = std::string(text);
      break;
    }
    std::string value;
    if (TakeValue(line, "pid", &value)) {
      failure->pid = std::strtol(value.c_str(), nullptr, 10);
    } else if (TakeValue(line, "kind", &value)) {
      failure->kind = value;
      kind = !value.empty();
    } else if (TakeValue(line, "gpu", &value)) {
      failure->gpu = value;
    } else if (TakeValue(line, "driver", &value)) {
      failure->driver = value;
    } else if (TakeValue(line, "reason", &value)) {
      failure->reason = value;
    }
  }
  return header && kind;
}

std::vector<std::string> Direct3D9FailureLogLines(
    const Direct3D9Failure& failure) {
  std::vector<std::string> lines;
  lines.push_back(Kind(failure.kind) + ": " +
                  Direct3D9FailureLine(failure.reason, kReasonLimit));
  std::string_view detail = failure.detail;
  while (!detail.empty()) {
    const std::size_t end = detail.find('\n');
    std::string_view line = detail.substr(0, end);
    detail.remove_prefix(end == std::string_view::npos ? detail.size()
                                                       : end + 1);
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    if (line == "log:") break;
    for (const std::string_view key :
         {"last call:", "last hresult:", "in call:", "thread:", "session:"}) {
      if (line.substr(0, key.size()) == key) {
        lines.push_back(Direct3D9FailureLine(line, kReasonLimit));
        break;
      }
    }
  }
  return lines;
}

bool WriteDirect3D9Failure(const std::filesystem::path& file,
                           const Direct3D9Failure& failure,
                           std::string* error) {
  std::error_code ignored;
  if (file.has_parent_path()) {
    std::filesystem::create_directories(file.parent_path(), ignored);
  }
  const std::string temporary =
      file.string() + "." + std::to_string(getpid()) + ".tmp";
  const int fd =
      open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (fd < 0) {
    if (error != nullptr) *error = std::strerror(errno);
    return false;
  }
  int failed = 0;
  if (!WriteAll(fd, FormatDirect3D9Failure(failure))) {
    failed = errno != 0 ? errno : EIO;
  } else if (fsync(fd) != 0) {
    failed = errno;
  }
  close(fd);
  if (failed == 0 && rename(temporary.c_str(), file.c_str()) != 0) {
    failed = errno;
  }
  if (failed != 0) {
    if (error != nullptr) *error = std::strerror(failed);
    unlink(temporary.c_str());
    return false;
  }
  return true;
}

void ConfigureDirect3D9Failure(const std::filesystem::path& file,
                               std::string_view gpu) {
  FailureState& state = State();
  std::lock_guard<std::mutex> lock(state.mutex);
  state.file = file;
  state.gpu = std::string(gpu);
  state.driver.clear();
  std::ifstream in(file, std::ios::binary);
  const std::string text((std::istreambuf_iterator<char>(in)),
                         std::istreambuf_iterator<char>());
  in.close();
  Direct3D9Failure previous;
  if (ParseDirect3D9Failure(text, &previous)) {
    for (const std::string& line : Direct3D9FailureLogLines(previous)) {
      std::printf("  [d3d9] previous run (pid %ld): %s\n", previous.pid,
                  line.c_str());
    }
    std::fflush(stdout);
  }
  std::error_code ignored;
  std::filesystem::remove(file, ignored);
}

void SetDirect3D9FailureAdapter(std::string_view gpu, std::string_view driver) {
  FailureState& state = State();
  std::lock_guard<std::mutex> lock(state.mutex);
  state.gpu = std::string(gpu);
  state.driver = std::string(driver);
}

std::filesystem::path Direct3D9FailurePath() {
  {
    FailureState& state = State();
    std::lock_guard<std::mutex> lock(state.mutex);
    if (!state.file.empty()) return state.file;
  }
  const ProcessEnvironment environment;
  return RuntimePaths::FromEnvironment(environment).state_root() /
         std::string(kDirect3D9FailureFile);
}

bool RecordDirect3D9Failure(std::string_view kind, std::string_view reason,
                            std::string_view detail) {
  if (g_recorded.exchange(true, std::memory_order_acq_rel)) return false;
  Direct3D9Failure failure;
  {
    FailureState& state = State();
    std::lock_guard<std::mutex> lock(state.mutex);
    failure.gpu = state.gpu;
    failure.driver = state.driver;
  }
  failure.pid = static_cast<long>(getpid());
  failure.kind = std::string(kind);
  failure.reason = std::string(reason);
  failure.detail = std::string(detail);
  const std::filesystem::path file = Direct3D9FailurePath();
  std::string error;
  if (!WriteDirect3D9Failure(file, failure, &error)) {
    std::fprintf(stderr, "  [d3d9] the failure record %s can't be written: %s\n",
                 file.c_str(), error.c_str());
    return false;
  }
  return true;
}

void EndDirect3D9(std::string_view kind, std::string_view reason,
                  std::string_view detail) {
  RecordDirect3D9Failure(kind, reason, detail);
  std::fprintf(stderr, "  [d3d9] %s, exiting with code 0xD3D9\n",
               Direct3D9FailureLine(reason, kReasonLimit).c_str());
  std::cout.flush();
  std::cerr.flush();
  std::fflush(nullptr);
  std::_Exit(kDirect3D9ExitCode);
}

}  // namespace runtime
}  // namespace blox7
