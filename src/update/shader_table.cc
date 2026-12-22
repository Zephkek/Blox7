#include "update/shader_table.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <system_error>
#include <vector>

#include "direct3d9/table_file.h"

extern char** environ;
extern "C" int __w32_win32_path(const char* path, char* out, size_t capacity);

namespace blox7::update {
namespace {

constexpr auto kLongestQuiet = std::chrono::minutes(3);
constexpr int kPollMs = 1000;
constexpr std::string_view kProgressLine = "shaders ";
constexpr std::string_view kErrorLine = "error ";
constexpr std::string_view kMadeLine = "made ";

std::string WindowsPath(const std::filesystem::path& path) {
  std::array<char, 4096> native{};
  return __w32_win32_path(path.c_str(), native.data(), native.size()) == 0
             ? std::string(native.data())
             : std::string();
}

void RemoveOldTables(const std::filesystem::path& folder,
                     const std::filesystem::path& payloads) {
  std::vector<std::string> installed;
  std::error_code error;
  for (const auto& payload :
       std::filesystem::directory_iterator(payloads, error)) {
    const std::string name = payload.path().filename().string();
    installed.push_back(name.substr(name.find('-') + 1));
  }
  if (error) return;
  for (const auto& entry : std::filesystem::directory_iterator(folder, error)) {
    if (entry.path().extension() != B9SH_FILE_SUFFIX) continue;
    bool wanted = false;
    for (const std::string& id : installed) {
      wanted = wanted || entry.path().stem() == id;
    }
    std::error_code ignored;
    if (!wanted) std::filesystem::remove(entry.path(), ignored);
  }
}

class Translator {
 public:
  explicit Translator(const ShaderTableProgress& progress)
      : progress_(progress) {}

  ~Translator() {
    if (output_ >= 0) close(output_);
  }

  std::string Run(std::vector<std::string> arguments) {
    int ends[2] = {-1, -1};
    if (pipe2(ends, O_CLOEXEC) != 0) {
      return "no pipe for the shader translator: " +
             std::string(std::strerror(errno));
    }
    output_ = ends[0];
    std::vector<char*> pointers;
    for (std::string& argument : arguments) pointers.push_back(argument.data());
    pointers.push_back(nullptr);
    posix_spawn_file_actions_t actions;
    int status = posix_spawn_file_actions_init(&actions);
    if (status == 0) {
      status = posix_spawn_file_actions_adddup2(&actions, ends[1], STDOUT_FILENO);
    }
    pid_t child = -1;
    if (status == 0) {
      status = posix_spawn(&child, pointers[0], &actions, nullptr,
                           pointers.data(), environ);
    }
    posix_spawn_file_actions_destroy(&actions);
    close(ends[1]);
    if (status != 0) {
      return "the shader translator does not start: " +
             std::string(std::strerror(status));
    }
    const bool finished = Listen();
    if (!finished) kill(child, SIGKILL);
    int code = 0;
    while (waitpid(child, &code, 0) < 0 && errno == EINTR) {
    }
    if (!finished) return "the shader translator hung";
    if (!error_.empty()) return error_;
    if (!WIFEXITED(code)) {
      return "the shader translator crashed (signal " +
             std::to_string(WTERMSIG(code)) + ")";
    }
    if (WEXITSTATUS(code) != 0) {
      return "the shader translator ended with code " +
             std::to_string(WEXITSTATUS(code));
    }
    return {};
  }

  const std::string& made() const { return made_; }

 private:
  bool Listen() {
    std::string pending;
    auto heard = std::chrono::steady_clock::now();
    for (;;) {
      pollfd waiting{output_, POLLIN, 0};
      const int ready = poll(&waiting, 1, kPollMs);
      if (ready < 0 && errno != EINTR) return false;
      if (ready > 0) {
        std::array<char, 4096> buffer{};
        const ssize_t size = read(output_, buffer.data(), buffer.size());
        if (size == 0) return true;
        if (size < 0 && errno != EINTR && errno != EAGAIN) return true;
        if (size > 0) pending.append(buffer.data(), static_cast<std::size_t>(size));
      }
      for (std::size_t end = pending.find('\n'); end != std::string::npos;
           end = pending.find('\n')) {
        if (Take(pending.substr(0, pending.find_last_not_of("\r\n", end) + 1))) {
          heard = std::chrono::steady_clock::now();
        }
        pending.erase(0, end + 1);
      }
      if (std::chrono::steady_clock::now() - heard > kLongestQuiet) return false;
    }
  }

  bool Take(const std::string& line) {
    if (line.rfind(kErrorLine, 0) == 0) {
      error_ = line.substr(kErrorLine.size());
      return true;
    }
    if (line.rfind(kMadeLine, 0) == 0) {
      made_ = line;
      return true;
    }
    if (line.rfind(kProgressLine, 0) != 0) return false;
    char* next = nullptr;
    const std::size_t done =
        std::strtoull(line.c_str() + kProgressLine.size(), &next, 10);
    const std::size_t total = std::strtoull(next, nullptr, 10);
    const bool moved = done != done_ || total != total_;
    done_ = done;
    total_ = total;
    if (moved && progress_) progress_(done, total);
    return moved;
  }

  const ShaderTableProgress& progress_;
  int output_ = -1;
  std::size_t done_ = 0;
  std::size_t total_ = 0;
  std::string made_;
  std::string error_;
};

}  // namespace

bool ShaderTableReady(const std::filesystem::path& table,
                      const std::string& build_id) {
  std::error_code error;
  const std::uintmax_t size = std::filesystem::file_size(table, error);
  if (error || size < sizeof(B9ShFile)) return false;
  std::vector<std::uint64_t> bytes((size + 7) / 8);
  std::ifstream input(table, std::ios::binary);
  if (!input.read(reinterpret_cast<char*>(bytes.data()),
                  static_cast<std::streamsize>(size))) {
    return false;
  }
  const auto* header = reinterpret_cast<const B9ShFile*>(bytes.data());
  return b9sh_check(bytes.data(), size, build_id.c_str()) == B9SH_CHECK_OK &&
         header->revision == B9SH_REVISION;
}

ShaderTableResult PrepareShaderTable(const ShaderTableRequest& request,
                                     const ShaderTableProgress& progress) {
  ShaderTableResult result;
  const std::filesystem::path folder = request.cache_root / B9SH_CACHE_DIR;
  result.table = folder / (request.build_id + B9SH_FILE_SUFFIX);
  if (ShaderTableReady(result.table, request.build_id)) return result;
  std::error_code error;
  std::filesystem::create_directories(folder, error);
  if (error) {
    result.error = "the shader folder can't be made: " + error.message();
    return result;
  }
  Translator translator(progress);
  result.error = translator.Run(
      {(request.programs / "b7shaders.exe").string(),
       WindowsPath(request.payload_directory /
                   "assets/shaders/shaders_glsles3.pack"),
       WindowsPath(result.table), request.build_id, request.version_name,
       WindowsPath(request.programs / "d3dcompiler_47.dll")});
  result.made = translator.made();
  if (result.error.empty() &&
      !ShaderTableReady(result.table, request.build_id)) {
    result.error = "the shader table is not usable";
  }
  if (result.error.empty()) {
    RemoveOldTables(folder, request.payload_directory.parent_path());
  }
  return result;
}

}  // namespace blox7::update
