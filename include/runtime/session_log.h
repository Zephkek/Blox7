#ifndef BLOX7_RUNTIME_SESSION_LOG_H_
#define BLOX7_RUNTIME_SESSION_LOG_H_

#include <chrono>
#include <filesystem>
#include <string>
#include <string_view>
#include <thread>

#include "runtime/environment.h"
#include "runtime/runtime_paths.h"

namespace blox7 {
namespace runtime {

class SessionLog final {
 public:
  SessionLog() = default;
  ~SessionLog();

  SessionLog(const SessionLog&) = delete;
  SessionLog& operator=(const SessionLog&) = delete;
  SessionLog(SessionLog&& other) noexcept;
  SessionLog& operator=(SessionLog&& other) noexcept;

  static SessionLog Start(const Environment& environment,
                          const RuntimePaths& paths,
                          std::chrono::system_clock::time_point started_at =
                              std::chrono::system_clock::now());

  bool attempted() const { return attempted_; }
  explicit operator bool() const { return active_; }

  const std::string& error() const { return error_; }

  std::string Header(const RuntimePaths& paths,
                     std::string_view graphics_backend) const;

  [[noreturn]] void Exit(int status);

 private:
  void Stop();

  bool attempted_ = false;
  bool active_ = false;
  int original_stdout_ = -1;
  int original_stderr_ = -1;
  int latest_descriptor_ = -1;
  std::thread logger_thread_;
  std::chrono::system_clock::time_point started_at_{};
  std::filesystem::path path_;
  std::string error_;
  std::string warning_;
};

}  // namespace runtime
}  // namespace blox7

#endif  // BLOX7_RUNTIME_SESSION_LOG_H_
