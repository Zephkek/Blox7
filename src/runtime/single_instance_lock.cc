#include "runtime/single_instance_lock.h"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>

namespace blox7 {
namespace runtime {
namespace {

std::string ExecutableIdentityPath() {
  std::array<char, 4097> path{};
  ssize_t length = -1;
  do {
    length = readlink("/proc/self/exe", path.data(), path.size() - 1);
  } while (length < 0 && errno == EINTR);
  if (length <= 0) return "blox7";
  path[static_cast<std::size_t>(length)] = '\0';

  const std::filesystem::path executable = path.data();
  std::error_code executable_error;
  const std::filesystem::path canonical_executable =
      std::filesystem::weakly_canonical(executable, executable_error);
  const std::filesystem::path normalized_executable =
      executable_error ? executable.lexically_normal() : canonical_executable;
  return normalized_executable.string();
}

std::filesystem::path CurrentUserLockPath() {
  const uid_t user_id = getuid();
  const std::string instance_key = CurrentExecutableInstanceKey();
  return std::filesystem::path("/tmp") /
         ("blox7-" + std::to_string(user_id) + "." +
          instance_key + ".instance.lock");
}

std::string ErrnoMessage(std::string_view operation,
                         const std::filesystem::path& path, int error_number) {
  return std::string(operation) + " " + path.string() + ": " +
         std::strerror(error_number);
}

bool IsPositiveDecimal(std::string_view value) {
  if (value.empty() || value == "0") {
    return false;
  }
  return std::all_of(value.begin(), value.end(), [](unsigned char character) {
    return character >= '0' && character <= '9';
  });
}

}  // namespace

std::string CurrentExecutableInstanceKey() {
  static const std::string instance_key = []() {
    std::uint64_t hash = 14695981039346656037ULL;
    for (const unsigned char byte : ExecutableIdentityPath()) {
      hash ^= byte;
      hash *= 1099511628211ULL;
    }
    std::array<char, 17> encoded{};
    std::snprintf(encoded.data(), encoded.size(), "%016llx",
                  static_cast<unsigned long long>(hash));
    return std::string(encoded.data());
  }();
  return instance_key;
}

SingleInstanceLock::SingleInstanceLock(int descriptor, Status status,
                                       std::string error)
    : descriptor_(descriptor), status_(status), error_(std::move(error)) {}

SingleInstanceLock::~SingleInstanceLock() {
  if (descriptor_ >= 0) {
    close(descriptor_);
  }
}

SingleInstanceLock::SingleInstanceLock(SingleInstanceLock&& other) noexcept
    : descriptor_(other.descriptor_),
      status_(other.status_),
      error_(std::move(other.error_)) {
  other.descriptor_ = -1;
}

SingleInstanceLock& SingleInstanceLock::operator=(
    SingleInstanceLock&& other) noexcept {
  if (this == &other) {
    return *this;
  }
  if (descriptor_ >= 0) {
    close(descriptor_);
  }
  descriptor_ = other.descriptor_;
  status_ = other.status_;
  error_ = std::move(other.error_);
  other.descriptor_ = -1;
  return *this;
}

SingleInstanceLock SingleInstanceLock::AcquireForCurrentUser() {
  return Acquire(CurrentUserLockPath());
}

SingleInstanceLock SingleInstanceLock::AcquireForLaunch(
    const Environment& environment, const RuntimePaths& paths) {
  const std::optional<std::string> canary =
      environment.Get("BLOX7_ISOLATED_CANARY");
  if (!canary.has_value() || canary->empty() || *canary == "0") {
    return AcquireForCurrentUser();
  }
  const auto reject = [](std::string error) {
    return SingleInstanceLock(-1, Status::kError, std::move(error));
  };
  if (*canary != "1" ||
      !environment.HasNonEmpty("BLOX7_DATA_ROOT") ||
      !environment.HasNonEmpty("BLOX7_CACHE_ROOT") ||
      !environment.HasNonEmpty("BLOX7_STATE_ROOT") ||
      !environment.HasNonEmpty("ROBLOX_LIB_PATH") ||
      !environment.HasNonEmpty("BLOX7_ASSET_PATH") ||
      environment.GetOr("BLOX7_SKIP_UPDATE_CHECK", "0") != "1" ||
      !IsPositiveDecimal(
          environment.GetOr("BLOX7_AUTO_EXIT_AFTER_PRESENT_MS", ""))) {
    return reject("isolated canary requires explicit payload, XDG roots, "
                  "update bypass, and a bounded present timer");
  }

  const std::filesystem::path data_root = paths.data_root().lexically_normal();
  const std::filesystem::path cache_root =
      paths.cache_root().lexically_normal();
  const std::filesystem::path state_root =
      paths.state_root().lexically_normal();
  if (!data_root.is_absolute() || !cache_root.is_absolute() ||
      !state_root.is_absolute() || data_root == cache_root ||
      data_root == state_root || cache_root == state_root ||
      data_root.parent_path() != cache_root.parent_path() ||
      data_root.parent_path() != state_root.parent_path()) {
    return reject(
        "isolated canary data, cache, and state roots must be distinct "
        "absolute siblings");
  }
  return Acquire(state_root / "instance.lock");
}

SingleInstanceLock SingleInstanceLock::Acquire(
    const std::filesystem::path& lock_file) {
  const int descriptor =
      open(lock_file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (descriptor < 0) {
    const int error_number = errno;
    return SingleInstanceLock(
        -1, Status::kError,
        ErrnoMessage("cannot open instance lock", lock_file, error_number));
  }

  struct stat file_status{};
  if (fstat(descriptor, &file_status) != 0) {
    const int error_number = errno;
    close(descriptor);
    return SingleInstanceLock(
        -1, Status::kError,
        ErrnoMessage("cannot inspect instance lock", lock_file, error_number));
  }
  if (!S_ISREG(file_status.st_mode) || file_status.st_uid != getuid()) {
    close(descriptor);
    return SingleInstanceLock(
        -1, Status::kError,
        "instance lock must be a regular file owned by the current user: " +
            lock_file.string());
  }
  if (fchmod(descriptor, 0600) != 0) {
    const int error_number = errno;
    close(descriptor);
    return SingleInstanceLock(
        -1, Status::kError,
        ErrnoMessage("cannot secure instance lock", lock_file, error_number));
  }

  int lock_result = -1;
  do {
    lock_result = flock(descriptor, LOCK_EX | LOCK_NB);
  } while (lock_result != 0 && errno == EINTR);
  if (lock_result != 0) {
    const int error_number = errno;
    close(descriptor);
    if (error_number == EWOULDBLOCK || error_number == EAGAIN) {
      return SingleInstanceLock(-1, Status::kAlreadyRunning, "");
    }
    return SingleInstanceLock(
        -1, Status::kError,
        ErrnoMessage("cannot acquire instance lock", lock_file, error_number));
  }
  return SingleInstanceLock(descriptor, Status::kAcquired, "");
}

}  // namespace runtime
}  // namespace blox7
