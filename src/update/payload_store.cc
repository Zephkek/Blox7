#include "update/payload_store.h"

#include "update/state_file.h"

#define JSON_NOEXCEPTION 1
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <nlohmann/json.hpp>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "compat/guest_abi.h"
#include "compat/host_abi_profile_loader.h"
#include "update/apk_bundle.h"
#include "update/candidate_approval.h"
#include "update/compatibility_catalog.h"
#include "update/game_pace.h"
#include "update/payload_integrity.h"

namespace blox7::update {
namespace {

class StoreLock final {
 public:
  StoreLock(const std::filesystem::path& root, std::string* error) {
    std::error_code filesystem_error;
    std::filesystem::create_directories(root / "payloads", filesystem_error);
    if (filesystem_error) {
      *error = "cannot create payload store";
      return;
    }
    descriptor_ = open((root / ".payload-store.lock").c_str(),
                       O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (descriptor_ < 0 || flock(descriptor_, LOCK_EX) != 0) {
      *error = "cannot lock payload store";
      if (descriptor_ >= 0) close(descriptor_);
      descriptor_ = -1;
    }
  }

  ~StoreLock() {
    if (descriptor_ >= 0) close(descriptor_);
  }

  explicit operator bool() const { return descriptor_ >= 0; }

  void FlushRenames() const { (void)fsync(descriptor_); }

 private:
  int descriptor_ = -1;
};

bool ValidPayloadId(std::string_view value) {
  const std::size_t dash = value.find('-');
  if (dash == std::string_view::npos || dash == 0 ||
      value.size() - dash - 1 != 40) {
    return false;
  }
  for (std::size_t index = 0; index < value.size(); ++index) {
    if (index == dash) continue;
    const unsigned char character = value[index];
    if ((index < dash && !std::isdigit(character)) ||
        (index > dash && !std::isdigit(character) &&
         !(character >= 'a' && character <= 'f'))) {
      return false;
    }
  }
  return true;
}

std::string ReadRegular(const std::filesystem::path& path, std::size_t maximum,
                        std::string* error, bool missing_ok = false) {
  const int descriptor = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  if (descriptor < 0) {
    if (missing_ok && errno == ENOENT) return {};
    *error = "cannot open payload-store file: " + path.string();
    return {};
  }
  struct stat metadata = {};
  if (fstat(descriptor, &metadata) != 0 || !S_ISREG(metadata.st_mode) ||
      metadata.st_size < 0 ||
      static_cast<std::uintmax_t>(metadata.st_size) > maximum) {
    close(descriptor);
    *error = "payload-store file is not a bounded regular file";
    return {};
  }
  std::string contents;
  contents.reserve(static_cast<std::size_t>(metadata.st_size));
  std::array<char, 16U * 1024U> buffer{};
  while (true) {
    const ssize_t bytes = read(descriptor, buffer.data(), buffer.size());
    if (bytes == 0) break;
    if (bytes < 0) {
      if (errno == EINTR) continue;
      close(descriptor);
      *error = "cannot read payload-store file";
      return {};
    }
    contents.append(buffer.data(), static_cast<std::size_t>(bytes));
  }
  close(descriptor);
  return contents;
}

bool WriteAtomic(const std::filesystem::path& root,
                 const std::filesystem::path& destination,
                 std::string_view contents, std::string* error) {
  static std::uint64_t generation = 0;
  const std::filesystem::path temporary =
      root / (".manifest-" + std::to_string(getpid()) + "-" +
              std::to_string(++generation));
  const int descriptor =
      open(temporary.c_str(),
           O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0644);
  if (descriptor < 0) {
    *error = "cannot create atomic payload manifest";
    return false;
  }
  std::size_t offset = 0;
  while (offset < contents.size()) {
    const ssize_t bytes =
        write(descriptor, contents.data() + offset, contents.size() - offset);
    if (bytes < 0) {
      if (errno == EINTR) continue;
      close(descriptor);
      std::error_code ignored;
      std::filesystem::remove(temporary, ignored);
      *error = "cannot write atomic payload manifest";
      return false;
    }
    offset += static_cast<std::size_t>(bytes);
  }
  const bool synced = fsync(descriptor) == 0;
  close(descriptor);
  if (!synced) {
    std::error_code ignored;
    std::filesystem::remove(temporary, ignored);
    *error = "cannot persist atomic payload manifest";
    return false;
  }
  std::error_code filesystem_error;
  std::filesystem::rename(temporary, destination, filesystem_error);
  if (filesystem_error) {
    std::filesystem::remove(temporary, filesystem_error);
    *error = "cannot publish atomic payload manifest";
    return false;
  }
  const int root_descriptor =
      open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (root_descriptor >= 0) {
    (void)fsync(root_descriptor);
    close(root_descriptor);
  }
  return true;
}

bool RemovePayloadTree(const std::filesystem::path& payload,
                       std::uintmax_t* freed_bytes) {
  std::error_code error;
  std::filesystem::permissions(payload, std::filesystem::perms::owner_write,
                               std::filesystem::perm_options::add, error);
  std::filesystem::recursive_directory_iterator iterator(
      payload, std::filesystem::directory_options::none, error);
  const std::filesystem::recursive_directory_iterator end;
  std::uintmax_t bytes = 0;
  std::set<std::pair<dev_t, ino_t>> counted;
  while (!error && iterator != end) {
    std::error_code entry_error;
    const auto status = iterator->symlink_status(entry_error);
    if (!entry_error) {
      if (std::filesystem::is_directory(status)) {
        std::filesystem::permissions(iterator->path(),
                                     std::filesystem::perms::owner_write,
                                     std::filesystem::perm_options::add,
                                     entry_error);
      } else if (std::filesystem::is_regular_file(status)) {
        struct stat identity = {};
        if (lstat(iterator->path().c_str(), &identity) == 0 &&
            (identity.st_nlink < 2 ||
             counted.emplace(identity.st_dev, identity.st_ino).second)) {
          bytes += static_cast<std::uintmax_t>(identity.st_size);
        }
      }
    }
    iterator.increment(error);
  }
  std::error_code removal;
  std::filesystem::remove_all(payload, removal);
  if (removal) return false;
  if (freed_bytes != nullptr) *freed_bytes += bytes;
  return true;
}

std::uintmax_t EmptyFile(const std::filesystem::path& file) {
  struct stat status = {};
  if (lstat(file.c_str(), &status) != 0 || !S_ISREG(status.st_mode) ||
      status.st_size == 0)
    return 0;
  (void)chmod(file.c_str(), status.st_mode | S_IWUSR);
  const bool emptied = truncate(file.c_str(), 0) == 0;
  (void)chmod(file.c_str(), status.st_mode);
  return emptied ? static_cast<std::uintmax_t>(status.st_size) : 0;
}

std::uintmax_t DropInstallFiles(const std::filesystem::path& payload,
                                bool active) {
  const std::array<std::filesystem::path, 2> archives = {
      payload / "sober_apk/base.apk",
      payload / "sober_apk" / compat::kGuestSplitApkFile};
  std::error_code error;
  const auto left = [&](const std::filesystem::path& archive) {
    return std::filesystem::file_size(archive, error) > 0 && !error;
  };
  if (std::none_of(archives.begin(), archives.end(), left)) return 0;
  const PayloadIntegrityResult inspected = InspectPreparedPayload(payload);
  if (!inspected) return 0;
  const bool voice_settled = !inspected.metadata.webrtc_sha256.empty() ||
                             inspected.metadata.voice_library_missing;
  if (!active && !voice_settled && NeedsVoiceLibrary(payload / "libroblox.so"))
    return 0;
  std::uintmax_t freed = 0;
  for (const std::filesystem::path& archive : archives)
    freed += EmptyFile(archive);
  return freed;
}

std::uintmax_t KeepOnlyLibrary(const std::filesystem::path& payload) {
  const std::filesystem::path content = payload / "assets/content";
  std::uintmax_t freed = 0;
  std::error_code error;
  std::vector<std::filesystem::path> entries;
  for (const std::filesystem::path& directory : {payload / "assets", content}) {
    std::filesystem::directory_iterator iterator(
        directory, std::filesystem::directory_options::none, error);
    while (!error && iterator != std::filesystem::directory_iterator{}) {
      if (iterator->path() != content) entries.push_back(iterator->path());
      iterator.increment(error);
    }
  }
  for (const std::filesystem::path& entry : entries)
    (void)RemovePayloadTree(entry, &freed);
  return freed;
}

bool SamePayloadContent(const PayloadMetadata& left,
                        const PayloadMetadata& right) {
  return left.library_sha256 == right.library_sha256 &&
         left.base_apk_sha256 == right.base_apk_sha256 &&
         left.split_apk_sha256 == right.split_apk_sha256 &&
         left.asset_tree_sha256 == right.asset_tree_sha256 &&
         left.asset_file_count == right.asset_file_count &&
         left.webrtc_sha256 == right.webrtc_sha256 &&
         left.voice_library_missing == right.voice_library_missing;
}

constexpr int kMoveTries = 50;
constexpr auto kMovePause = std::chrono::milliseconds(100);

bool MovePath(const std::filesystem::path& from,
              const std::filesystem::path& to) {
  for (int tries = 1; rename(from.c_str(), to.c_str()) != 0; ++tries) {
    if ((errno != EACCES && errno != EBUSY) || tries == kMoveTries)
      return false;
    std::this_thread::sleep_for(kMovePause);
  }
  return true;
}

std::string TimestampSuffix() {
  const auto now = std::chrono::system_clock::now().time_since_epoch();
  return std::to_string(
             std::chrono::duration_cast<std::chrono::seconds>(now).count()) +
         "-" + std::to_string(getpid());
}

bool QuarantinePayloadCollision(const std::filesystem::path& root,
                                const std::filesystem::path& payload,
                                std::string_view payload_id,
                                std::filesystem::path* moved_to,
                                std::string* error) {
  std::error_code filesystem_error;
  const std::filesystem::path quarantine =
      root / "quarantine" /
      (std::string(payload_id) + "-" + TimestampSuffix());
  std::filesystem::create_directories(quarantine.parent_path(),
                                      filesystem_error);
  if (filesystem_error) {
    *error = "cannot create corrupt payload quarantine: " +
             filesystem_error.message();
    return false;
  }

  const auto status =
      std::filesystem::symlink_status(payload, filesystem_error);
  if (filesystem_error) {
    *error = "cannot inspect corrupt payload collision: " +
             filesystem_error.message();
    return false;
  }
  const bool read_only_directory =
      std::filesystem::is_directory(status) &&
      !std::filesystem::is_symlink(status) &&
      (status.permissions() & std::filesystem::perms::owner_write) ==
          std::filesystem::perms::none;
  if (read_only_directory) {
    std::filesystem::permissions(payload,
                                 std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::add,
                                 filesystem_error);
    if (filesystem_error) {
      *error = "cannot unlock corrupt payload collision: " +
               filesystem_error.message();
      return false;
    }
  }

  if (!MovePath(payload, quarantine)) {
    filesystem_error.assign(errno, std::generic_category());
    if (read_only_directory) {
      std::error_code ignored;
      std::filesystem::permissions(payload, status.permissions(),
                                   std::filesystem::perm_options::replace,
                                   ignored);
    }
    *error = "cannot quarantine corrupt payload collision: " +
             filesystem_error.message();
    return false;
  }
  if (read_only_directory) {
    std::error_code ignored;
    std::filesystem::permissions(quarantine, status.permissions(),
                                 std::filesystem::perm_options::replace,
                                 ignored);
  }
  *moved_to = quarantine;
  return true;
}

bool CloneOrCopyFile(const std::filesystem::path& source,
                     const std::filesystem::path& destination) {
  const int input = open(source.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  if (input < 0) return false;
  struct stat metadata = {};
  if (fstat(input, &metadata) != 0 || !S_ISREG(metadata.st_mode)) {
    close(input);
    return false;
  }
  const int output =
      open(destination.c_str(),
           O_WRONLY | O_CREAT | O_EXCL | O_DSYNC | O_CLOEXEC | O_NOFOLLOW,
           0600);
  if (output < 0) {
    close(input);
    return false;
  }
  std::array<char, 256U * 1024U> buffer{};
  while (true) {
    const ssize_t bytes = read(input, buffer.data(), buffer.size());
    if (bytes == 0) break;
    if (bytes < 0) {
      if (errno == EINTR) continue;
      close(input);
      close(output);
      std::error_code ignored;
      std::filesystem::remove(destination, ignored);
      return false;
    }
    std::size_t offset = 0;
    while (offset < static_cast<std::size_t>(bytes)) {
      const ssize_t written =
          write(output, buffer.data() + offset,
                static_cast<std::size_t>(bytes) - offset);
      if (written < 0 && errno == EINTR) continue;
      if (written <= 0) {
        close(input);
        close(output);
        std::error_code ignored;
        std::filesystem::remove(destination, ignored);
        return false;
      }
      offset += static_cast<std::size_t>(written);
    }
    PaceWork();
  }
  close(input);
  const bool closed = close(output) == 0;
  if (!closed) {
    std::error_code ignored;
    std::filesystem::remove(destination, ignored);
    return false;
  }
  return true;
}

bool CopyTree(const std::filesystem::path& source,
              const std::filesystem::path& destination, std::string* error) {
  std::error_code filesystem_error;
  if (!std::filesystem::create_directory(destination, filesystem_error)) {
    *error = "cannot create immutable payload staging directory";
    return false;
  }
  std::filesystem::recursive_directory_iterator iterator(
      source, std::filesystem::directory_options::none, filesystem_error);
  const std::filesystem::recursive_directory_iterator end;
  std::map<std::pair<dev_t, ino_t>, std::filesystem::path> linked;
  while (!filesystem_error && iterator != end) {
    const auto status = iterator->symlink_status(filesystem_error);
    if (filesystem_error) break;
    const std::filesystem::path relative =
        iterator->path().lexically_relative(source);
    const std::filesystem::path output = destination / relative;
    if (std::filesystem::is_symlink(status) ||
        (!std::filesystem::is_directory(status) &&
         !std::filesystem::is_regular_file(status))) {
      *error = "payload tree contains an unsafe entry";
      return false;
    }
    if (std::filesystem::is_directory(status)) {
      std::filesystem::create_directory(output, filesystem_error);
    } else {
      struct stat identity = {};
      const bool shared = lstat(iterator->path().c_str(), &identity) == 0 &&
                          identity.st_nlink > 1;
      const auto key = std::make_pair(identity.st_dev, identity.st_ino);
      const auto first = shared ? linked.find(key) : linked.end();
      std::error_code link_error;
      if (first != linked.end()) {
        std::filesystem::create_hard_link(first->second, output, link_error);
      }
      if ((first == linked.end() || link_error) &&
          !CloneOrCopyFile(iterator->path(), output)) {
        std::filesystem::copy_file(iterator->path(), output,
                                   std::filesystem::copy_options::none,
                                   filesystem_error);
      }
      if (shared && !filesystem_error) linked.emplace(key, output);
    }
    if (filesystem_error) break;
    iterator.increment(filesystem_error);
  }
  if (filesystem_error) {
    *error = "cannot copy payload into immutable store";
    return false;
  }
  return true;
}

bool TakePrepared(const std::filesystem::path& prepared,
                  const std::filesystem::path& staging, std::string* error) {
  std::error_code filesystem_error;
  if (!std::filesystem::create_directory(staging, filesystem_error)) {
    *error = "cannot create immutable payload staging directory";
    return false;
  }
  std::vector<std::filesystem::path> entries;
  std::filesystem::directory_iterator iterator(
      prepared, std::filesystem::directory_options::none, filesystem_error);
  while (!filesystem_error &&
         iterator != std::filesystem::directory_iterator{}) {
    entries.push_back(iterator->path());
    iterator.increment(filesystem_error);
  }
  if (filesystem_error) {
    *error = "cannot read the prepared payload";
    return false;
  }
  for (const std::filesystem::path& entry : entries) {
    const std::filesystem::path target = staging / entry.filename();
    if (entry.filename() != "sober_apk" && MovePath(entry, target)) continue;
    if (std::filesystem::is_directory(entry, filesystem_error)) {
      if (!CopyTree(entry, target, error)) return false;
    } else if (!CloneOrCopyFile(entry, target)) {
      *error = "cannot copy payload into immutable store";
      return false;
    }
  }
  return true;
}

void FlushDrive(const std::filesystem::path& file) {
  const int descriptor = open(file.c_str(), O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
  if (descriptor < 0) return;
  (void)fsync(descriptor);
  close(descriptor);
}

bool MakeImmutable(const std::filesystem::path& destination,
                   std::string* error) {
  std::error_code filesystem_error;
  const std::filesystem::recursive_directory_iterator end;
  std::filesystem::recursive_directory_iterator permission_iterator(
      destination, std::filesystem::directory_options::none, filesystem_error);
  while (!filesystem_error && permission_iterator != end) {
    const auto status = permission_iterator->symlink_status(filesystem_error);
    if (filesystem_error) break;
    std::filesystem::permissions(permission_iterator->path(),
                                 std::filesystem::is_directory(status)
                                     ? std::filesystem::perms::owner_read |
                                           std::filesystem::perms::owner_exec |
                                           std::filesystem::perms::group_read |
                                           std::filesystem::perms::group_exec |
                                           std::filesystem::perms::others_read |
                                           std::filesystem::perms::others_exec
                                     : std::filesystem::perms::owner_read |
                                           std::filesystem::perms::group_read |
                                           std::filesystem::perms::others_read,
                                 std::filesystem::perm_options::replace,
                                 filesystem_error);
    permission_iterator.increment(filesystem_error);
  }
  std::filesystem::permissions(
      destination,
      std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec |
          std::filesystem::perms::group_read |
          std::filesystem::perms::group_exec |
          std::filesystem::perms::others_read |
          std::filesystem::perms::others_exec,
      std::filesystem::perm_options::replace, filesystem_error);
  if (filesystem_error) {
    *error = "cannot make staged payload immutable";
    return false;
  }
  return true;
}

struct ManifestIdentity {
  std::string payload_id;
  std::string payload_stamp;
  std::string contents;
  std::string error;

  explicit operator bool() const { return error.empty(); }
};

ManifestIdentity ReadManifest(const std::filesystem::path& path,
                              bool missing_ok = false) {
  ManifestIdentity result;
  result.contents = ReadRegular(path, 1024U * 1024U, &result.error, missing_ok);
  if (!result.error.empty() || result.contents.empty()) return result;
  const nlohmann::json document =
      nlohmann::json::parse(result.contents, nullptr, false, true);
  if (document.is_discarded() || !document.is_object() ||
      document.value("schema_version", 0) != 1 ||
      !document.contains("payload_id") || !document["payload_id"].is_string()) {
    result.error = "active payload manifest is invalid";
    return result;
  }
  result.payload_id = document["payload_id"].get<std::string>();
  const auto stamp = document.find("payload_stamp");
  if (stamp != document.end() && stamp->is_string())
    result.payload_stamp = stamp->get<std::string>();
  if (!ValidPayloadId(result.payload_id) ||
      document.value("payload_path", "") != "payloads/" + result.payload_id) {
    result.error = "active payload manifest identity is invalid";
  }
  return result;
}

bool ExactSupported(const std::filesystem::path& compatibility,
                    const PayloadMetadata& metadata, std::string* error) {
  const CompatibilityCatalogResult catalog =
      LoadCompatibilityCatalog(compatibility);
  if (!catalog) {
    *error = catalog.error;
    return false;
  }
  const auto found =
      std::find_if(catalog.profiles.begin(), catalog.profiles.end(),
                   [&](const auto& profile) {
                     return profile.version_code == metadata.version_code &&
                            profile.version_name == metadata.version_name &&
                            profile.elf_build_id == metadata.build_id;
                   });
  if (found == catalog.profiles.end()) {
    *error = "payload is not an exact default-supported profile";
    return false;
  }
  return true;
}

nlohmann::json ActivationManifest(const PayloadIntegrityResult& payload) {
  return {
      {"schema_version", 1},
      {"payload_id", payload.payload_id},
      {"payload_path", "payloads/" + payload.payload_id},
      {"version_name", payload.metadata.version_name},
      {"version_code", payload.metadata.version_code},
      {"elf_build_id", payload.metadata.build_id},
      {"payload_sha256", payload.metadata.library_sha256},
      {"activated_at_epoch",
       std::chrono::duration_cast<std::chrono::seconds>(
           std::chrono::system_clock::now().time_since_epoch())
           .count()},
  };
}

nlohmann::json ProbationActivationManifest(
    const PayloadIntegrityResult& payload,
    const CandidateApprovalResult& approval) {
  nlohmann::json manifest = ActivationManifest(payload);
  const std::string stem = payload.payload_id + "-" + approval.generation;
  manifest["approval_path"] = "approvals/" + stem + ".json";
  manifest["host_abi_profile_path"] = "host_abi_profiles/" + stem + ".json";
  manifest["compatibility_manifest_path"] =
      "compatibility_profiles/" + stem + ".json";
  return manifest;
}

bool PopulateInspectedResult(
    const std::filesystem::path& root, const ManifestIdentity& manifest,
    PayloadStoreResult* result,
    PayloadIntegrityResult* verified_payload = nullptr) {
  result->payload_id = manifest.payload_id;
  result->payload_directory = root / "payloads" / result->payload_id;
  const PayloadIntegrityResult payload =
      InspectPreparedPayload(result->payload_directory);
  if (!payload || payload.payload_id != result->payload_id) {
    result->error =
        payload ? "current payload identity mismatch" : payload.error;
    return false;
  }
  result->version_name = payload.metadata.version_name;
  result->version_code = payload.metadata.version_code;
  result->build_id = payload.metadata.build_id;
  if (verified_payload != nullptr) *verified_payload = payload;
  const nlohmann::json document =
      nlohmann::json::parse(manifest.contents, nullptr, false, true);
  if (document.is_discarded() ||
      document.value("version_name", "") != payload.metadata.version_name ||
      document.value("version_code", 0ULL) != payload.metadata.version_code ||
      document.value("elf_build_id", "") != payload.metadata.build_id) {
    result->error = "active payload manifest is invalid";
    return false;
  }
  const auto cached_sha256 = document.find("payload_sha256");
  if (cached_sha256 != document.end() &&
      (!cached_sha256->is_string() ||
       cached_sha256->get_ref<const std::string&>() !=
           payload.metadata.library_sha256)) {
    result->error = "active payload manifest hash does not match payload";
    return false;
  }
  const std::string profile = document.value("host_abi_profile_path", "");
  const std::string compatibility =
      document.value("compatibility_manifest_path", "");
  const std::string receipt = document.value("approval_path", "");
  if (!profile.empty() || !compatibility.empty() || !receipt.empty()) {
    if (profile.empty() || compatibility.empty() || receipt.empty()) {
      result->error = "active payload approval reference set is incomplete";
      return false;
    }
    result->host_abi_profile = root / profile;
    result->compatibility_manifest = root / compatibility;
    result->approval_receipt = root / receipt;
  }
  return true;
}

bool PersistPayloadStamp(const std::filesystem::path& root,
                         const ManifestIdentity& manifest,
                         const PayloadIntegrityResult& payload,
                         const std::string& stamp, std::string* error) {
  nlohmann::json document =
      nlohmann::json::parse(manifest.contents, nullptr, false, true);
  if (document.is_discarded() || !document.is_object()) {
    *error = "active payload manifest is invalid";
    return false;
  }
  const auto cached = document.find("payload_sha256");
  if (cached != document.end()) {
    if (!cached->is_string() ||
        cached->get_ref<const std::string&>() !=
            payload.metadata.library_sha256) {
      *error = "active payload manifest hash does not match payload";
      return false;
    }
    if (manifest.payload_stamp == stamp) return true;
  }
  document["payload_sha256"] = payload.metadata.library_sha256;
  document["payload_stamp"] = stamp;
  std::string failed;
  if (!WriteAtomic(root, root / "current.json", document.dump(2) + "\n",
                   &failed)) {
    std::fprintf(stderr,
                 "  [update] cannot keep the library stamp in current.json "
                 "(%s), the next start hashes roblox's library again\n",
                 failed.c_str());
  }
  return true;
}

}  // namespace

PayloadStore::PayloadStore(std::filesystem::path root,
                           std::filesystem::path compatibility_manifest,
                           std::filesystem::path runtime_binary)
    : root_(std::move(root)),
      compatibility_manifest_(std::move(compatibility_manifest)),
      runtime_binary_(std::move(runtime_binary)) {}

PayloadStoreResult PayloadStore::Stage(
    const std::filesystem::path& prepared_payload,
    PayloadIntegrityResult* verified) {
  PayloadStoreResult result;
  StoreLock lock(root_, &result.error);
  if (!lock) return result;
  const PayloadIntegrityResult prepared =
      InspectPreparedPayload(prepared_payload);
  if (!prepared) {
    result.error = prepared.error;
    return result;
  }
  result.payload_id = prepared.payload_id;
  result.payload_directory = root_ / "payloads" / result.payload_id;
  result.version_name = prepared.metadata.version_name;
  result.version_code = prepared.metadata.version_code;
  result.build_id = prepared.metadata.build_id;
  std::error_code filesystem_error;
  const bool collision =
      std::filesystem::exists(result.payload_directory, filesystem_error);
  if (collision) {
    const PayloadIntegrityResult existing =
        VerifyPreparedPayload(result.payload_directory);
    if (existing && existing.payload_id == result.payload_id &&
        SamePayloadContent(existing.metadata, prepared.metadata)) {
      if (verified != nullptr) *verified = existing;
      return result;
    }
  }
  const std::filesystem::path staging =
      root_ / "payloads" /
      (".stage-" + result.payload_id + "-" + std::to_string(getpid()));
  RemovePayloadTree(staging, nullptr);
  if (!TakePrepared(prepared_payload, staging, &result.error)) {
    RemovePayloadTree(staging, nullptr);
    return result;
  }
  FlushDrive(staging / "roblox_payload.json");
  if (!MakeImmutable(staging, &result.error)) {
    RemovePayloadTree(staging, nullptr);
    return result;
  }
  const PayloadIntegrityResult staged = VerifyPreparedPayload(staging);
  if (!staged || staged.payload_id != result.payload_id) {
    RemovePayloadTree(staging, nullptr);
    result.error = staged ? "staged payload identity changed" : staged.error;
    return result;
  }
  std::filesystem::path quarantined;
  if (collision &&
      !QuarantinePayloadCollision(root_, result.payload_directory,
                                  result.payload_id, &quarantined,
                                  &result.error)) {
    RemovePayloadTree(staging, nullptr);
    return result;
  }
  if (!MovePath(staging, result.payload_directory)) {
    result.error = "cannot publish immutable payload";
    if (quarantined.empty() ||
        MovePath(quarantined, result.payload_directory))
      RemovePayloadTree(staging, nullptr);
    return result;
  }
  lock.FlushRenames();
  if (verified != nullptr) *verified = staged;
  return result;
}

PayloadStoreResult PayloadStore::Promote(
    std::string_view payload_id, const PayloadIntegrityResult& verified) {
  PayloadStoreResult result;
  if (!ValidPayloadId(payload_id)) {
    result.error = "invalid payload ID";
    return result;
  }
  StoreLock lock(root_, &result.error);
  if (!lock) return result;
  result.payload_id = std::string(payload_id);
  result.payload_directory = root_ / "payloads" / result.payload_id;
  const PayloadIntegrityResult payload =
      VerifyPreparedPayload(result.payload_directory, verified);
  if (!payload || payload.payload_id != result.payload_id) {
    result.error =
        payload ? "payload directory identity mismatch" : payload.error;
    return result;
  }
  if (!ExactSupported(compatibility_manifest_, payload.metadata,
                      &result.error)) {
    return result;
  }
  result.version_name = payload.metadata.version_name;
  result.version_code = payload.metadata.version_code;
  result.build_id = payload.metadata.build_id;
  const ManifestIdentity current = ReadManifest(root_ / "current.json", true);
  if (current && !current.contents.empty() &&
      current.payload_id != result.payload_id &&
      !WriteAtomic(root_, root_ / "previous_good.json", current.contents,
                   &result.error)) {
    return result;
  }
  const std::string contents = ActivationManifest(payload).dump(2) + "\n";
  if (!WriteAtomic(root_, root_ / "current.json", contents, &result.error)) {
    return result;
  }
  return result;
}

PayloadStoreResult PayloadStore::PromoteProbation(
    std::string_view payload_id, const PayloadIntegrityResult& verified,
    const std::filesystem::path& candidate_profile,
    const std::filesystem::path& candidate_compatibility,
    const std::array<std::filesystem::path, 2>& canary_logs) {
  PayloadStoreResult result;
  if (!ValidPayloadId(payload_id) || runtime_binary_.empty()) {
    result.error = "probation promotion requires a valid payload and runtime";
    return result;
  }
  StoreLock lock(root_, &result.error);
  if (!lock) return result;
  result.payload_id = std::string(payload_id);
  result.payload_directory = root_ / "payloads" / result.payload_id;
  const PayloadIntegrityResult payload =
      VerifyPreparedPayload(result.payload_directory, verified);
  if (!payload || payload.payload_id != result.payload_id) {
    result.error =
        payload ? "payload directory identity mismatch" : payload.error;
    return result;
  }
  std::string support_error;
  if (ExactSupported(compatibility_manifest_, payload.metadata,
                     &support_error)) {
    result.error = "exact-supported payload must use regular promotion";
    return result;
  }
  CandidateApprovalOptions options;
  options.store_root = root_;
  options.payload_directory = result.payload_directory;
  options.profile = candidate_profile;
  options.compatibility_manifest = candidate_compatibility;
  options.runtime_binary = runtime_binary_;
  options.canary_logs = canary_logs;
  const CandidateApprovalResult approval =
      CreateCandidateApproval(options, payload);
  if (!approval) {
    result.error = approval.error;
    return result;
  }
  const std::string contents =
      ProbationActivationManifest(payload, approval).dump(2) + "\n";
  CandidateApprovalResult verified_approval;
  if (!ValidateCandidateApproval(root_, contents, payload, &verified_approval,
                                 &result.error)) {
    return result;
  }
  const ManifestIdentity current = ReadManifest(root_ / "current.json", true);
  if (current && !current.contents.empty() &&
      current.payload_id != result.payload_id &&
      !WriteAtomic(root_, root_ / "previous_good.json", current.contents,
                   &result.error)) {
    return result;
  }
  if (!WriteAtomic(root_, root_ / "current.json", contents, &result.error)) {
    return result;
  }
  result.version_name = payload.metadata.version_name;
  result.version_code = payload.metadata.version_code;
  result.build_id = payload.metadata.build_id;
  result.host_abi_profile = verified_approval.profile;
  result.compatibility_manifest = verified_approval.compatibility_manifest;
  result.approval_receipt = verified_approval.receipt;
  return result;
}

PayloadStoreResult PayloadStore::VerifyCurrent() {
  PayloadStoreResult result;
  StoreLock lock(root_, &result.error);
  if (!lock) return result;
  const ManifestIdentity manifest = ReadManifest(root_ / "current.json");
  if (!manifest) {
    result.error =
        manifest.error.empty() ? "no current payload" : manifest.error;
    return result;
  }
  PayloadIntegrityResult payload;
  if (!PopulateInspectedResult(root_, manifest, &result, &payload)) {
    return result;
  }
  const std::filesystem::path library =
      result.payload_directory / "libroblox.so";
  const std::string stamp =
      compat::FileStamp(library.string(), payload.metadata.library_sha256);
  if (stamp.empty() || stamp != manifest.payload_stamp) {
    const std::string library_sha256 = HashRegularFile(library, &result.error);
    if (!result.error.empty() ||
        library_sha256 != payload.metadata.library_sha256) {
      if (result.error.empty())
        result.error = "current payload library hash mismatch";
      return result;
    }
  }
  std::string support_error;
  if (ExactSupported(compatibility_manifest_, payload.metadata,
                     &support_error)) {
    if (!PersistPayloadStamp(root_, manifest, payload, stamp, &result.error)) {
      return result;
    }
    return result;
  }
  CandidateApprovalResult approval;
  if (!ValidateCandidateApproval(root_, manifest.contents, payload, &approval,
                                 &result.error)) {
    return result;
  }
  if (!PersistPayloadStamp(root_, manifest, payload, stamp, &result.error)) {
    return result;
  }
  result.host_abi_profile = approval.profile;
  result.compatibility_manifest = approval.compatibility_manifest;
  result.approval_receipt = approval.receipt;
  return result;
}

PayloadStoreResult PayloadStore::InspectCurrent() const {
  PayloadStoreResult result;
  StoreLock lock(root_, &result.error);
  if (!lock) return result;
  const ManifestIdentity manifest = ReadManifest(root_ / "current.json");
  if (!manifest) {
    result.error =
        manifest.error.empty() ? "no current payload" : manifest.error;
    return result;
  }
  (void)PopulateInspectedResult(root_, manifest, &result);
  return result;
}

PayloadGarbageResult PayloadStore::CollectGarbage(
    const std::vector<std::string>& keep,
    const std::vector<std::string>& references) {
  PayloadGarbageResult result;
  StoreLock lock(root_, &result.error);
  if (!lock) return result;
  std::set<std::string> retained(keep.begin(), keep.end());
  std::set<std::string> active;
  for (const char* manifest : {"current.json", "previous_good.json"}) {
    const ManifestIdentity identity = ReadManifest(root_ / manifest, true);
    if (!identity.error.empty()) {
      result.error = identity.error;
      return result;
    }
    if (!identity.payload_id.empty()) active.insert(identity.payload_id);
  }
  retained.insert(active.begin(), active.end());
  std::set<std::string> libraries;
  for (const std::string& reference : references) {
    if (retained.insert(reference).second) libraries.insert(reference);
  }
  std::error_code filesystem_error;
  std::vector<std::filesystem::path> superseded;
  std::filesystem::directory_iterator iterator(
      root_ / "payloads", std::filesystem::directory_options::none,
      filesystem_error);
  const std::filesystem::directory_iterator end;
  while (!filesystem_error && iterator != end) {
    const std::filesystem::path entry = iterator->path();
    const std::string name = entry.filename().string();
    const auto status = iterator->symlink_status(filesystem_error);
    if (filesystem_error) break;
    const bool collectable =
        (ValidPayloadId(name) && retained.find(name) == retained.end()) ||
        name.rfind(".stage-", 0) == 0;
    if (std::filesystem::is_directory(status) &&
        !std::filesystem::is_symlink(status) && collectable) {
      superseded.push_back(entry);
    }
    iterator.increment(filesystem_error);
  }
  if (filesystem_error) {
    result.error = "cannot inspect the payload store";
    return result;
  }
  std::error_code quarantine_error;
  std::filesystem::directory_iterator quarantine(
      root_ / "quarantine", std::filesystem::directory_options::none,
      quarantine_error);
  while (!quarantine_error && quarantine != end) {
    const auto status = quarantine->symlink_status(quarantine_error);
    if (quarantine_error) break;
    if (std::filesystem::is_directory(status) &&
        !std::filesystem::is_symlink(status)) {
      superseded.push_back(quarantine->path());
    }
    quarantine.increment(quarantine_error);
  }
  for (const std::filesystem::path& payload : superseded) {
    if (RemovePayloadTree(payload, &result.freed_bytes)) {
      result.removed.push_back(payload.filename().string());
    }
  }
  for (const std::string& name : retained) {
    const std::filesystem::path payload = root_ / "payloads" / name;
    if (!ValidPayloadId(name) ||
        !std::filesystem::is_directory(
            std::filesystem::symlink_status(payload, filesystem_error)))
      continue;
    result.freed_bytes += DropInstallFiles(payload, active.count(name) != 0);
    if (libraries.count(name) != 0)
      result.freed_bytes += KeepOnlyLibrary(payload);
  }
  return result;
}

std::string PayloadStore::StatusJson(std::string* output_error) const {
  std::string local_error;
  std::string* error = output_error != nullptr ? output_error : &local_error;
  StoreLock lock(root_, error);
  if (!lock) return {};
  const ManifestIdentity current = ReadManifest(root_ / "current.json", true);
  const ManifestIdentity previous =
      ReadManifest(root_ / "previous_good.json", true);
  if (!current.error.empty() || !previous.error.empty()) {
    *error = !current.error.empty() ? current.error : previous.error;
    return {};
  }
  nlohmann::json document;
  document["updates"] = ReadStateFile(root_ / "update.json");
  document["current"] =
      current.contents.empty()
          ? nlohmann::json(nullptr)
          : nlohmann::json::parse(current.contents, nullptr, false, true);
  document["previous_good"] =
      previous.contents.empty()
          ? nlohmann::json(nullptr)
          : nlohmann::json::parse(previous.contents, nullptr, false, true);
  return document.dump(2) + "\n";
}

}  // namespace blox7::update
