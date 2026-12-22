#include "update/update_coordinator.h"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "compat/elf_build_id.h"
#include "compat/guest_abi.h"
#include "update/apk_bundle.h"
#include "update/apk_provider.h"
#include "update/apkpure_provider.h"
#include "update/github_releases_provider.h"
#include "update/compatibility_catalog.h"
#include "update/host_abi_deriver.h"
#include "update/http_download.h"
#include "update/local_apk_provider.h"
#include "update/payload_integrity.h"
#include "update/payload_store.h"
#include "update/pinned_apk_provider.h"
#include "update/readiness_canary.h"
#include "update/shader_table.h"
#include "update/state_file.h"
#include "update/unsafe_latest_runner.h"
#include "update/update_config.h"

namespace blox7::update {
namespace {

class UpdateLock final {
 public:
  UpdateLock(const std::filesystem::path& root, std::string* error) {
    std::error_code filesystem_error;
    std::filesystem::create_directories(root, filesystem_error);
    if (filesystem_error) {
      *error = "cannot create updater data root";
      return;
    }
    descriptor_ = open((root / ".native-update.lock").c_str(),
                       O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (descriptor_ < 0 || flock(descriptor_, LOCK_EX) != 0) {
      if (descriptor_ >= 0) close(descriptor_);
      descriptor_ = -1;
      *error = "cannot lock native updater";
    }
  }

  ~UpdateLock() {
    if (descriptor_ >= 0) close(descriptor_);
  }

  explicit operator bool() const { return descriptor_ >= 0; }

 private:
  int descriptor_ = -1;
};

bool TraceFlagEnabled(const char* name) {
  const char* value = std::getenv(name);
  return value != nullptr && value[0] != '\0' && std::strcmp(value, "0") != 0;
}

bool UpdateTraceEnabled() {
  static const bool enabled = TraceFlagEnabled("BLOX7_UPDATE_TRACE") ||
                              TraceFlagEnabled("BLOX7_TRACE_ALL") ||
                              TraceFlagEnabled("BLOX7_FULL_TRACE");
  return enabled;
}

class StageTimer final {
 public:
  explicit StageTimer(std::string name)
      : name_(std::move(name)), start_(std::chrono::steady_clock::now()) {}

  ~StageTimer() { Report(); }

  StageTimer(const StageTimer&) = delete;
  StageTimer& operator=(const StageTimer&) = delete;

  void Report() {
    if (name_.empty()) return;
    if (UpdateTraceEnabled()) {
      const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - start_);
      std::fprintf(stderr, "  [update] %s %lld ms\n", name_.c_str(),
                   static_cast<long long>(elapsed.count()));
    }
    name_.clear();
  }

 private:
  std::string name_;
  std::chrono::steady_clock::time_point start_;
};

void RemoveStaleWorkspaces(const std::filesystem::path& parent) {
  std::error_code filesystem_error;
  std::vector<std::filesystem::path> stale;
  std::filesystem::directory_iterator iterator(
      parent, std::filesystem::directory_options::none, filesystem_error);
  const std::filesystem::directory_iterator end;
  while (!filesystem_error && iterator != end) {
    if (iterator->path().filename().string().rfind(".update-", 0) == 0) {
      stale.push_back(iterator->path());
    }
    iterator.increment(filesystem_error);
  }
  for (const std::filesystem::path& entry : stale) {
    std::error_code ignored;
    std::filesystem::remove_all(entry, ignored);
  }
}

std::filesystem::path UniqueDirectory(const std::filesystem::path& parent,
                                      std::string* error) {
  std::error_code filesystem_error;
  std::filesystem::create_directories(parent, filesystem_error);
  if (filesystem_error) {
    *error = "cannot create native updater cache";
    return {};
  }
  std::string pattern = (parent / ".update-XXXXXX").string();
  std::vector<char> mutable_pattern(pattern.begin(), pattern.end());
  mutable_pattern.push_back('\0');
  char* created = mkdtemp(mutable_pattern.data());
  if (created == nullptr) {
    *error = "cannot create native updater workspace";
    return {};
  }
  return created;
}

ProviderVersion StoredVersion(const nlohmann::json& value) {
  if (!value.is_object() || !value.contains("version_name") ||
      !value["version_name"].is_string() || !value.contains("version_code") ||
      !value["version_code"].is_number_unsigned())
    return {};
  return {value["version_name"].get<std::string>(),
          value["version_code"].get<std::uint64_t>(),
          {}};
}

struct Candidate {
  PayloadStoreResult staged;
  PayloadIntegrityResult verified;
  ExpectedPayloadIdentity identity;
  bool exact_supported = false;
  std::filesystem::path profile;
  std::filesystem::path compatibility;
  bool voice_unchecked = false;
  bool only_voiceless = false;
  bool skip_download = false;
  std::string rejected;
  std::string error;

  explicit operator bool() const { return error.empty() && staged; }
};

std::filesystem::path RejectionMarker(const UpdatePaths& paths,
                                      const Candidate& candidate,
                                      std::string_view kind) {
  if (!candidate.staged || paths.runtime_binary.empty()) return {};
  const compat::BuildIdResult runtime =
      compat::ReadElfBuildId(paths.runtime_binary.string());
  if (!runtime) return {};
  std::string fingerprint = HashRegularFile(paths.compatibility_manifest) +
                            HashRegularFile(paths.data_root / "current.json");
  std::error_code error;
  std::vector<std::filesystem::path> references;
  if (std::filesystem::is_directory(paths.host_abi_reference_profile, error)) {
    std::filesystem::directory_iterator iterator(
        paths.host_abi_reference_profile, error);
    while (!error && iterator != std::filesystem::directory_iterator{}) {
      if (iterator->path().extension() == ".json")
        references.push_back(iterator->path());
      iterator.increment(error);
    }
  } else {
    references.push_back(paths.host_abi_reference_profile);
  }
  std::sort(references.begin(), references.end());
  for (const auto& reference : references)
    fingerprint += HashRegularFile(reference);
  return paths.data_root / "rejections" /
         (candidate.staged.payload_id + "-" + runtime.build_id + "-" +
          HashText(fingerprint, 16) + "-" + std::string(kind) + ".txt");
}

constexpr std::string_view kDerivationRejection = "derivation";
constexpr std::time_t kRejectionRetrySeconds = 60 * 60;

std::string FreshRejection(const std::filesystem::path& marker) {
  const std::time_t now = std::time(nullptr);
  struct stat status = {};
  if (marker.empty() || stat(marker.c_str(), &status) != 0 ||
      now < status.st_mtime || now - status.st_mtime >= kRejectionRetrySeconds)
    return {};
  std::ifstream input(marker);
  std::string reason;
  std::getline(input, reason);
  return reason;
}

std::string EarlierRejection(const UpdatePaths& paths,
                             const Candidate& candidate,
                             std::string_view canary) {
  std::string reason =
      FreshRejection(RejectionMarker(paths, candidate, kDerivationRejection));
  if (reason.empty() && !canary.empty())
    reason = FreshRejection(RejectionMarker(paths, candidate, canary));
  return reason;
}

Candidate FindStagedCandidate(const UpdatePaths& paths,
                              const ExpectedPayloadIdentity& identity,
                              bool exact_supported, bool skip_rejected,
                              std::string_view canary = {}) {
  Candidate result;
  const std::filesystem::path payloads = paths.data_root / "payloads";
  std::error_code filesystem_error;
  std::filesystem::directory_iterator iterator(
      payloads, std::filesystem::directory_options::none, filesystem_error);
  const std::filesystem::directory_iterator end;
  while (!filesystem_error && iterator != end) {
    const auto status = iterator->symlink_status(filesystem_error);
    if (filesystem_error) break;
    if (std::filesystem::is_directory(status) &&
        !std::filesystem::is_symlink(status)) {
      const PayloadIntegrityResult payload =
          InspectPreparedPayload(iterator->path());
      if (payload && payload.payload_id == iterator->path().filename() &&
          payload.metadata.version_name == identity.version_name &&
          payload.metadata.version_code == identity.version_code &&
          (!identity.exact_build_id.has_value() ||
           payload.metadata.build_id == *identity.exact_build_id)) {
        if (!result.staged.payload_id.empty()) {
          return {};
        }
        result.identity = identity;
        result.exact_supported = exact_supported;
        result.staged.payload_id = payload.payload_id;
        result.staged.payload_directory = iterator->path();
        result.staged.version_name = payload.metadata.version_name;
        result.staged.version_code = payload.metadata.version_code;
        result.staged.build_id = payload.metadata.build_id;
      }
    }
    iterator.increment(filesystem_error);
  }
  if (filesystem_error) return {};
  if (result.staged && skip_rejected)
    result.rejected = EarlierRejection(paths, result, canary);
  if (result.staged && result.rejected.empty()) {
    result.verified = VerifyPreparedPayload(result.staged.payload_directory);
    if (!result.verified) return {};
    result.voice_unchecked =
        result.verified.metadata.webrtc_sha256.empty() &&
        !result.verified.metadata.voice_library_missing &&
        NeedsVoiceLibrary(result.staged.payload_directory / "libroblox.so");
  }
  return result;
}

bool StagedFor(const Candidate& candidate,
               const ExpectedPayloadIdentity& identity) {
  return candidate.staged &&
         candidate.staged.version_name == identity.version_name &&
         candidate.staged.version_code == identity.version_code &&
         (!identity.exact_build_id.has_value() ||
          candidate.staged.build_id == *identity.exact_build_id);
}

Candidate AddVoiceLibrary(const UpdatePaths& paths, PayloadStore* store,
                          const Candidate& candidate,
                          const std::filesystem::path& workspace,
                          bool accept_voiceless) {
  const auto waiting = [&](std::string reason, bool skip_download) {
    Candidate result;
    result.identity = candidate.identity;
    result.exact_supported = candidate.exact_supported;
    result.only_voiceless = true;
    result.skip_download = skip_download;
    result.error = std::move(reason);
    return result;
  };
  const PayloadIntegrityResult payload =
      InspectPreparedPayload(candidate.staged.payload_directory);
  if (!payload) return {};
  const std::filesystem::path apks =
      candidate.staged.payload_directory / "sober_apk";
  std::vector<std::filesystem::path> archives = {apks / "base.apk"};
  if (payload.metadata.split_apk_sha256 != payload.metadata.base_apk_sha256)
    archives.push_back(apks / compat::kGuestSplitApkFile);
  if (std::none_of(archives.begin(), archives.end(), CarriesVoiceLibrary))
    return accept_voiceless
               ? candidate
               : waiting("its APKs have no librobloxwebrtc.so", false);
  const PreparedPayload prepared = PreparePayloadFromArchives(
      archives, candidate.identity, paths.signing_trust_manifest, workspace,
      payload.metadata.source.empty() ? "staged-native"
                                      : payload.metadata.source);
  std::string failure = prepared ? std::string() : prepared.error;
  if (failure.empty() && prepared.payload_id != candidate.staged.payload_id)
    failure = "its APK holds another Roblox build";
  if (failure.empty() && prepared.missing_voice_library)
    failure = "no usable copy in its APK";
  if (failure.empty()) {
    Candidate result = candidate;
    result.voice_unchecked = false;
    result.staged = store->Stage(prepared.directory, &result.verified);
    if (result.staged) {
      std::fprintf(stderr,
                   "  [update] added librobloxwebrtc.so to Roblox %s from its "
                   "own APK\n",
                   candidate.identity.version_name.c_str());
      return result;
    }
    failure = result.staged.error;
  }
  std::fprintf(stderr,
               "  [update] cannot add librobloxwebrtc.so to Roblox %s: %s\n",
               candidate.identity.version_name.c_str(), failure.c_str());
  std::error_code error;
  if (!std::filesystem::is_directory(candidate.staged.payload_directory,
                                     error))
    return {};
  return accept_voiceless
             ? candidate
             : waiting("cannot add librobloxwebrtc.so from its APK: " + failure,
                       true);
}

constexpr std::time_t kVoiceWaitSeconds = 6 * 60 * 60;

bool VoiceWaitOver(const nlohmann::json& state, std::uint64_t version_code) {
  const auto wait = state.find("voice_wait");
  if (wait == state.end() || !wait->is_object()) return false;
  const auto since = wait->find(std::to_string(version_code));
  if (since == wait->end() || !since->is_number_integer()) return false;
  const std::int64_t waited = std::time(nullptr) - since->get<std::int64_t>();
  return waited < 0 || waited >= kVoiceWaitSeconds;
}

void NoteVoiceWait(nlohmann::json* state, std::uint64_t version_code,
                   std::uint64_t installed_code) {
  nlohmann::json& wait = (*state)["voice_wait"];
  if (!wait.is_object()) wait = nlohmann::json::object();
  for (auto entry = wait.begin(); entry != wait.end();) {
    const std::string& key = entry.key();
    std::uint64_t code = 0;
    const auto parsed =
        std::from_chars(key.data(), key.data() + key.size(), code);
    if (parsed.ec != std::errc() || parsed.ptr != key.data() + key.size() ||
        code <= installed_code || !entry.value().is_number_integer())
      entry = wait.erase(entry);
    else
      ++entry;
  }
  const std::string key = std::to_string(version_code);
  if (!wait.contains(key))
    wait[key] = static_cast<std::int64_t>(std::time(nullptr));
}

void RemoveOlderArchives(const std::filesystem::path& archives,
                         std::uint64_t newest,
                         const std::vector<std::uint64_t>& needed) {
  const std::string prefix = std::string(compat::kGuestAbi) + "-";
  std::vector<std::filesystem::path> older;
  std::error_code error;
  std::filesystem::directory_iterator iterator(archives, error);
  while (!error && iterator != std::filesystem::directory_iterator{}) {
    const std::string name = iterator->path().filename().string();
    std::uint64_t code = 0;
    if (name.size() > prefix.size() &&
        name.compare(0, prefix.size(), prefix) == 0) {
      const auto parsed = std::from_chars(name.data() + prefix.size(),
                                          name.data() + name.size(), code);
      if (parsed.ec == std::errc() &&
          parsed.ptr == name.data() + name.size() && code < newest &&
          std::find(needed.begin(), needed.end(), code) == needed.end())
        older.push_back(iterator->path());
    }
    iterator.increment(error);
  }
  for (const std::filesystem::path& path : older) {
    std::error_code ignored;
    std::filesystem::remove_all(path, ignored);
  }
}

void RecordRejection(const UpdatePaths& paths, const Candidate& candidate,
                     std::string_view kind, std::string_view reason) {
  const std::filesystem::path marker = RejectionMarker(paths, candidate, kind);
  if (marker.empty()) return;
  std::error_code filesystem_error;
  std::filesystem::create_directories(marker.parent_path(), filesystem_error);
  if (filesystem_error) return;
  const int descriptor =
      open(marker.c_str(),
           O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (descriptor < 0) return;
  std::string contents(reason.substr(0, 4096));
  contents.push_back('\n');
  std::size_t offset = 0;
  while (offset < contents.size()) {
    const ssize_t bytes =
        write(descriptor, contents.data() + offset, contents.size() - offset);
    if (bytes < 0 && errno == EINTR) continue;
    if (bytes <= 0) break;
    offset += static_cast<std::size_t>(bytes);
  }
  (void)fsync(descriptor);
  close(descriptor);
}

ProviderChain BuildProviderChain(const UpdateConfig& config, const std::filesystem::path& pinned) {
  ProviderChain chain;
  if (!config.apk_directory.empty())
    chain.Add(std::make_unique<LocalApkProvider>(config.apk_directory));
  if (!pinned.empty()) chain.Add(std::make_unique<PinnedApkProvider>(pinned));
  // apkpure stopped doing x86_64 after 2.742
  if (!config.github_repository.empty())
    chain.Add(std::make_unique<GitHubReleasesProvider>(config.github_repository));
  chain.Add(std::make_unique<ApkPureProvider>());
  return chain;
}

Candidate DownloadCandidate(const ApkProvider* provider, PayloadStore* store,
                            const ExpectedPayloadIdentity& identity,
                            bool exact_supported, const UpdatePaths& paths,
                            const std::filesystem::path& workspace,
                            bool accept_voiceless,
                            const std::function<void()>& unpacking = {}) {
  Candidate result;
  result.identity = identity;
  result.exact_supported = exact_supported;
  StageTimer download_timer("download-and-verify");
  const std::filesystem::path archives =
      paths.cache_root / "downloads/native-updater/archives";
  const std::filesystem::path download_directory =
      archives / (std::string(compat::kGuestAbi) + "-" +
                  std::to_string(identity.version_code));
  PreparedPayload prepared;
  PreparedPayload voiceless;
  bool have_voiceless = false;
  std::size_t preparation = 0;
  const ProviderDownloadResult downloaded = provider->DownloadVerified(
      ProviderVersion{identity.version_name, identity.version_code, {}},
      download_directory,
      [&](const ProviderDownloadResult& archives) {
        if (unpacking) unpacking();
        prepared = PreparePayloadFromArchives(
            archives.archives, identity, paths.signing_trust_manifest,
            workspace / ("prepare-" + std::to_string(++preparation)),
            archives.source + "-native");
        if (prepared && prepared.missing_voice_library) {
          if (!have_voiceless) voiceless = prepared;
          have_voiceless = true;
          return std::string("APKs without librobloxwebrtc.so");
        }
        return prepared.error;
      });
  if (!downloaded && have_voiceless && accept_voiceless) {
    std::fprintf(stderr,
                 "  [update] no source had librobloxwebrtc.so for Roblox %s, "
                 "voice chat stays off\n",
                 identity.version_name.c_str());
    prepared = voiceless;
  } else if (!downloaded) {
    result.only_voiceless = have_voiceless;
    result.error = downloaded.error;
    return result;
  }
  download_timer.Report();
  StageTimer stage_timer("stage");
  result.staged = store->Stage(prepared.directory, &result.verified);
  if (!result.staged) result.error = result.staged.error;
  if (result.staged) {
    std::error_code ignored;
    std::filesystem::remove_all(download_directory, ignored);
  }
  return result;
}

struct ReferenceProfile {
  std::filesystem::path library;
  std::filesystem::path profile;
  std::vector<std::filesystem::path> compatibility_manifests;
  std::string error;

  explicit operator bool() const {
    return error.empty() && !library.empty() && !profile.empty();
  }
};

std::map<std::string, std::filesystem::path> CollectReferenceSidecars(
    const std::filesystem::path& location) {
  std::map<std::string, std::filesystem::path> sidecars;
  std::error_code filesystem_error;
  std::vector<std::filesystem::path> files;
  if (std::filesystem::is_directory(location, filesystem_error)) {
    std::filesystem::directory_iterator iterator(
        location, std::filesystem::directory_options::none, filesystem_error);
    const std::filesystem::directory_iterator end;
    while (!filesystem_error && iterator != end) {
      if (iterator->path().extension() == ".json") {
        files.push_back(iterator->path());
      }
      iterator.increment(filesystem_error);
    }
  } else if (std::filesystem::is_regular_file(location, filesystem_error)) {
    files.push_back(location);
  }
  for (const std::filesystem::path& file : files) {
    const HostAbiSidecarIdentity identity = ReadHostAbiSidecarIdentity(file);
    if (identity) sidecars.emplace(identity.elf_build_id, file);
  }
  return sidecars;
}

std::optional<SupportedPayloadProfile> ResolveReferenceProfile(
    const std::filesystem::path& location,
    const std::vector<SupportedPayloadProfile>& profiles,
    std::filesystem::path* sidecar) {
  const std::map<std::string, std::filesystem::path> sidecars =
      CollectReferenceSidecars(location);
  std::optional<SupportedPayloadProfile> selected;
  for (const SupportedPayloadProfile& profile : profiles) {
    const auto found = sidecars.find(profile.elf_build_id);
    if (found == sidecars.end()) continue;
    if (!selected.has_value() ||
        selected->version_code < profile.version_code) {
      selected = profile;
      if (sidecar != nullptr) *sidecar = found->second;
    }
  }
  return selected;
}

ReferenceProfile ResolveReference(
    const UpdatePaths& paths, const PayloadStoreResult& installed,
    const std::vector<SupportedPayloadProfile>& profiles,
    const ApkProvider* provider, PayloadStore* store,
    const std::filesystem::path& workspace) {
  ReferenceProfile result;
  if (installed && !installed.host_abi_profile.empty()) {
    std::error_code filesystem_error;
    const HostAbiSidecarIdentity identity =
        ReadHostAbiSidecarIdentity(installed.host_abi_profile);
    if (identity && identity.elf_build_id == installed.build_id &&
        std::filesystem::is_regular_file(
            installed.payload_directory / "libroblox.so", filesystem_error)) {
      result.library = installed.payload_directory / "libroblox.so";
      result.profile = installed.host_abi_profile;
      if (!installed.compatibility_manifest.empty() &&
          std::filesystem::is_regular_file(installed.compatibility_manifest,
                                           filesystem_error)) {
        result.compatibility_manifests.push_back(
            installed.compatibility_manifest);
      }
      if (std::filesystem::is_regular_file(paths.compatibility_manifest,
                                           filesystem_error) &&
          (result.compatibility_manifests.empty() ||
           result.compatibility_manifests.front() !=
               paths.compatibility_manifest)) {
        result.compatibility_manifests.push_back(paths.compatibility_manifest);
      }
      return result;
    }
  }
  std::filesystem::path sidecar;
  const std::optional<SupportedPayloadProfile> selected =
      ResolveReferenceProfile(paths.host_abi_reference_profile, profiles,
                              &sidecar);
  if (!selected.has_value()) {
    result.error =
        "no HostAbi reference sidecar matches a supported Roblox profile";
    return result;
  }
  const SupportedPayloadProfile& reference = *selected;
  const std::string reference_id =
      std::to_string(reference.version_code) + "-" + reference.elf_build_id;
  const std::filesystem::path reference_directory =
      paths.data_root / "payloads" / reference_id;
  const PayloadIntegrityResult reference_payload =
      InspectPreparedPayload(reference_directory);
  if (reference_payload && reference_payload.payload_id == reference_id) {
    result.library = reference_directory / "libroblox.so";
    result.profile = sidecar;
    result.compatibility_manifests.push_back(paths.compatibility_manifest);
    return result;
  }
  Candidate downloaded =
      DownloadCandidate(provider, store, ExactPayloadIdentity(reference), true,
                        paths, workspace / "reference", true);
  if (!downloaded) {
    result.error = "cannot obtain HostAbi derivation reference " +
                   reference.version_name + ": " + downloaded.error;
    return result;
  }
  result.library = downloaded.staged.payload_directory / "libroblox.so";
  result.profile = sidecar;
  result.compatibility_manifests.push_back(paths.compatibility_manifest);
  return result;
}

UpdateResult RunUnsafeLatest(
    const UpdatePaths& paths, const UpdateRequest& request,
    const UpdateConfig& config,
    const std::vector<SupportedPayloadProfile>& profiles,
    const PayloadStoreResult& installed, PayloadStore* store) {
  UpdateResult result;
  if (request.startup_preflight) {
    result.error =
        "unsafe latest launch requires an explicit latest-version check";
    return result;
  }

  const ProviderChain provider = BuildProviderChain(config, paths.download_sources_manifest);
  const ProviderVersion latest = [&] {
    StageTimer timer("check-latest");
    return provider.CheckLatest();
  }();
  if (!latest) {
    result.error = "cannot check latest Roblox for unsafe launch: " +
                   latest.error;
    return result;
  }

  std::string workspace_error;
  const std::filesystem::path workspace = UniqueDirectory(
      paths.cache_root / "downloads/native-updater", &workspace_error);
  if (!workspace_error.empty()) {
    result.error = workspace_error;
    return result;
  }
  std::error_code filesystem_error;
  const auto cleanup = [&]() {
    std::filesystem::remove_all(workspace, filesystem_error);
  };

  ExpectedPayloadIdentity identity;
  identity.version_name = latest.version_name;
  identity.version_code = latest.version_code;
  const std::optional<SupportedPayloadProfile> exact =
      FindSupportedProfile(profiles, identity.version_name, identity.version_code);
  if (exact.has_value()) identity.exact_build_id = exact->elf_build_id;
  Candidate candidate =
      FindStagedCandidate(paths, identity, exact.has_value(), false);
  if (candidate.voice_unchecked &&
      candidate.staged.payload_id != installed.payload_id) {
    candidate =
        AddVoiceLibrary(paths, store, candidate, workspace / "voice", true);
  }
  if (!candidate) {
    candidate = DownloadCandidate(&provider, store, identity, exact.has_value(),
                                  paths, workspace / "candidate", true);
  }
  if (!candidate) {
    result.error = "cannot prepare latest Roblox for unsafe launch: " +
                   candidate.error;
    cleanup();
    return result;
  }

  if (!candidate.exact_supported) {
    const ReferenceProfile reference = ResolveReference(
        paths, installed, profiles, &provider, store, workspace);
    if (!reference) {
      result.error = "cannot prepare latest Roblox for unsafe launch: " +
                     reference.error;
      cleanup();
      return result;
    }
    HostAbiDerivationOptions derivation;
    derivation.reference_library = reference.library;
    derivation.reference_profile = reference.profile;
    derivation.reference_compatibility_manifests =
        reference.compatibility_manifests;
    derivation.candidate_payload_directory = candidate.staged.payload_directory;
    derivation.output_directory = workspace / "derived";
    const HostAbiDerivationResult derived = [&] {
      StageTimer timer("derive-host-abi");
      return DeriveHostAbiProfile(derivation);
    }();
    if (!derived) {
      result.error = "cannot derive latest Roblox HostAbi profile: " +
                     derived.error;
      cleanup();
      return result;
    }
    candidate.profile = derived.profile;
    candidate.compatibility = derived.compatibility_manifest;
  }

  UnsafeLatestRunOptions launch;
  launch.runtime_binary = paths.runtime_launcher.empty()
                              ? paths.runtime_binary
                              : paths.runtime_launcher;
  launch.payload_directory = candidate.staged.payload_directory;
  launch.compatibility_manifest = candidate.exact_supported
                                      ? paths.compatibility_manifest
                                      : candidate.compatibility;
  launch.host_abi_profile = candidate.profile;
  const UnsafeLatestRunResult launched = RunUnsafeLatestCandidate(launch);
  result.payload_id = candidate.staged.payload_id;
  if (!launched) {
    result.error = "unsafe latest Roblox " + candidate.staged.version_name +
                   " did not complete: " + launched.error;
    cleanup();
    return result;
  }
  result.message = "unsafe latest Roblox " + candidate.staged.version_name +
                   " exited successfully; active payload was not changed";
  cleanup();
  return result;
}

bool RunCandidateCanaries(const UpdatePaths& paths, const Candidate& candidate,
                          CanaryGraphicsBackend graphics_backend,
                          const std::filesystem::path& shader_table,
                          std::array<std::filesystem::path, 2>* logs,
                          std::string* error) {
  const std::size_t runs = candidate.exact_supported ? 1 : 2;
  for (std::size_t index = 0; index < runs; ++index) {
    CanaryOptions canary;
    canary.runtime_binary = paths.runtime_launcher.empty()
                                ? paths.runtime_binary
                                : paths.runtime_launcher;
    canary.payload_directory = candidate.staged.payload_directory;
    canary.compatibility_manifest = candidate.exact_supported
                                        ? paths.compatibility_manifest
                                        : candidate.compatibility;
    canary.host_abi_profile = candidate.profile;
    canary.cache_root = paths.cache_root;
    canary.state_root = paths.state_root;
    canary.shader_table = shader_table;
    canary.graphics_backend = graphics_backend;
    const CanaryResult canary_result = [&] {
      StageTimer timer("canary[" + std::to_string(index + 1) + "/" +
                       std::to_string(runs) + "]");
      return RunReadinessCanary(canary);
    }();
    if (!canary_result) {
      *error = canary_result.error;
      if (!canary_result.log_path.empty()) {
        *error += "; log: " + canary_result.log_path.string();
      }
      return false;
    }
    (*logs)[index] = canary_result.log_path;
  }
  return true;
}

PayloadStoreResult PromoteCandidate(const UpdatePaths& paths,
                                    const UpdateRequest& request,
                                    const Candidate& candidate,
                                    const std::filesystem::path& shader_table,
                                    PayloadStore* store, std::string* error) {
  std::array<std::filesystem::path, 2> logs;
  if (!RunCandidateCanaries(paths, candidate, request.canary_graphics_backend,
                            shader_table, &logs, error)) {
    return {};
  }
  StageTimer promote_timer("promote");
  PayloadStoreResult promoted =
      candidate.exact_supported
          ? store->Promote(candidate.staged.payload_id, candidate.verified)
          : store->PromoteProbation(candidate.staged.payload_id,
                                    candidate.verified, candidate.profile,
                                    candidate.compatibility, logs);
  if (!promoted) *error = promoted.error;
  return promoted;
}

std::string PlanDescription(const UpdateCandidatePlan& plan) {
  return "Roblox " + plan.identity.version_name + " (" +
         std::to_string(plan.identity.version_code) + ")";
}

std::vector<std::string> ReferencePayloadIds(
    const UpdatePaths& paths,
    const std::vector<SupportedPayloadProfile>& profiles) {
  const std::optional<SupportedPayloadProfile> reference =
      ResolveReferenceProfile(paths.host_abi_reference_profile, profiles,
                              nullptr);
  if (!reference.has_value()) return {};
  return {std::to_string(reference->version_code) + "-" +
          reference->elf_build_id};
}

std::string CollectSupersededPayloads(
    PayloadStore* store, const std::vector<std::string>& keep,
    const std::vector<std::string>& references) {
  const PayloadGarbageResult collected =
      store->CollectGarbage(keep, references);
  const std::uintmax_t freed = collected.freed_bytes / (1024ULL * 1024ULL);
  if (!collected || (collected.removed.empty() && freed == 0)) return {};
  std::string message = "; freed " + std::to_string(freed) + " MiB";
  if (!collected.removed.empty()) {
    message += " from " + std::to_string(collected.removed.size()) +
               " superseded payload" +
               (collected.removed.size() == 1 ? "" : "s");
  }
  return message;
}

std::vector<UpdateCandidatePlan> PlanUpdateCandidates(
    const std::vector<SupportedPayloadProfile>& profiles,
    const SupportedPayloadProfile& preferred, const ProviderVersion* latest,
    const PayloadStoreResult& current, const PayloadStoreResult& installed) {
  std::vector<UpdateCandidatePlan> plans;
  const bool runnable = static_cast<bool>(current);
  const std::uint64_t runnable_code = runnable ? current.version_code : 0;
  if (latest != nullptr && *latest &&
      (!runnable || latest->version_code > runnable_code)) {
    UpdateCandidatePlan plan;
    plan.identity.version_name = latest->version_name;
    plan.identity.version_code = latest->version_code;
    const std::optional<SupportedPayloadProfile> exact = FindSupportedProfile(
        profiles, latest->version_name, latest->version_code);
    if (exact.has_value()) plan.identity.exact_build_id = exact->elf_build_id;
    plan.exact_supported = exact.has_value();
    plan.reuse_installed = installed &&
                           installed.version_name == latest->version_name &&
                           installed.version_code == latest->version_code &&
                           !installed.host_abi_profile.empty() &&
                           !installed.compatibility_manifest.empty();
    plan.origin = "provider latest";
    plans.push_back(std::move(plan));
  }
  if (!runnable || preferred.version_code > runnable_code) {
    if (plans.empty() ||
        plans.front().identity.version_code != preferred.version_code) {
      UpdateCandidatePlan plan;
      plan.identity = ExactPayloadIdentity(preferred);
      plan.exact_supported = true;
      plan.origin = "supported catalog";
      plans.push_back(std::move(plan));
    }
  }
  return plans;
}

constexpr std::uint64_t kOldestForDirect3D9 = 24086;

std::vector<UpdateCandidatePlan> PlanFirstDirect3D9(
    const std::vector<SupportedPayloadProfile>& profiles,
    const std::filesystem::path& sources, const ProviderVersion* latest) {
  std::vector<UpdateCandidatePlan> plans;
  const auto add = [&](const std::string& name, std::uint64_t code) {
    for (const UpdateCandidatePlan& known : plans)
      if (known.identity.version_code == code) return;
    UpdateCandidatePlan plan;
    plan.identity.version_name = name;
    plan.identity.version_code = code;
    const std::optional<SupportedPayloadProfile> exact =
        FindSupportedProfile(profiles, name, code);
    if (exact.has_value()) plan.identity.exact_build_id = exact->elf_build_id;
    plan.exact_supported = exact.has_value();
    plan.origin = "direct3d 9";
    plans.push_back(std::move(plan));
  };
  if (latest != nullptr) add(latest->version_name, latest->version_code);
  const nlohmann::json pinned = ReadStateFile(sources);
  if (pinned.is_object() && pinned.contains("sources") &&
      pinned["sources"].is_array()) {
    for (const auto& source : pinned["sources"]) {
      const ProviderVersion version = StoredVersion(source);
      if (version && version.version_code >= kOldestForDirect3D9)
        add(version.version_name, version.version_code);
    }
  }
  std::stable_sort(plans.begin(), plans.end(),
                   [](const auto& a, const auto& b) {
                     return a.identity.version_code > b.identity.version_code;
                   });
  return plans;
}

constexpr std::size_t kMegabyte = 1000 * 1000;
constexpr auto kProgressInterval = std::chrono::milliseconds(250);

}  // namespace

UpdateResult RunUpdate(const UpdatePaths& paths, const UpdateRequest& request) {
  UpdateResult result;
  StageTimer total_timer("total");
  UpdateLock update_lock(paths.data_root, &result.error);
  if (!update_lock) return result;

  auto state = ReadStateFile(paths.data_root / "update.json");
  if (!state.is_object()) state = nlohmann::json::object();
  state.erase("message");
  state.erase("renderer_rejected");
  state["schema_version"] = 1;
  state["metadata_status"] = "unchecked";
  std::uint64_t supported_version_code = 0;
  const auto save_phase = [&](std::string_view phase) {
    state["phase"] = phase;
    state["updated_at"] = std::time(nullptr);
    state.erase("download_done");
    state.erase("download_total");
    (void)WriteStateFile(paths.data_root / "update.json", state);
  };
  std::chrono::steady_clock::time_point progress_saved;
  const auto save_count = [&](std::string_view phase, std::size_t step,
                              std::size_t done, std::size_t total) {
    const auto shown = state.find("download_done");
    const bool whole = total != 0 && done >= total;
    if (shown != state.end() && !(whole && *shown != done) &&
        ((shown->get<std::size_t>() / step == done / step &&
          state["download_total"] == total) ||
         std::chrono::steady_clock::now() - progress_saved < kProgressInterval))
      return;
    progress_saved = std::chrono::steady_clock::now();
    state["phase"] = phase;
    state["download_done"] = done;
    state["download_total"] = total;
    state["updated_at"] = std::time(nullptr);
    (void)WriteStateFile(paths.data_root / "update.json", state);
  };
  const DownloadProgress save_progress = [&](std::size_t done,
                                             std::size_t total) {
    save_count("downloading", kMegabyte, done, total);
  };
  const bool direct3d9 =
      request.canary_graphics_backend == CanaryGraphicsBackend::kDirect3D9;
  const auto make_shaders = [&](const PayloadStoreResult& payload) {
    StageTimer timer("shaders");
    const std::string before = state["phase"].get<std::string>();
    const ShaderTableResult table = PrepareShaderTable(
        {paths.runtime_binary.parent_path(), payload.payload_directory,
         payload.payload_id.substr(payload.payload_id.find('-') + 1),
         payload.version_name, paths.cache_root},
        [&](std::size_t done, std::size_t total) {
          save_count("shaders", 1, done, total);
        });
    if (state["phase"] != before) save_phase(before);
    if (!table.made.empty()) {
      std::fprintf(stderr, "  [update] Direct3D 9 shaders for Roblox %s: %s\n",
                   payload.version_name.c_str(), table.made.c_str());
    }
    return table;
  };
  const auto finish = [&]() {
    PayloadStore store(paths.data_root, paths.compatibility_manifest,
                       paths.runtime_binary);
    const auto active = store.InspectCurrent();
    if (active && result && direct3d9 && !request.download_only) {
      const ShaderTableResult table = make_shaders(active);
      if (!table) {
        result.warnings.push_back("Direct3D 9 has no shaders for Roblox " +
                                  active.version_name + ": " + table.error);
      }
    }
    state["active"] =
        active ? nlohmann::json{{"payload_id", active.payload_id},
                                {"version_name", active.version_name},
                                {"version_code", active.version_code}}
               : nlohmann::json(nullptr);
    result.stale =
        active &&
        active.version_code < std::max(
            supported_version_code, StoredVersion(state["latest_seen"]).version_code);
    state["message"] = result.message;
    state["error"] = result.error;
    state["stale"] = result.stale;
    if (!result)
      save_phase("error");
    else if (result.changed)
      save_phase(result.stale ? "blocked" : "current");
    else if (state["phase"] == "checking") {
      save_phase(state["metadata_status"] == "unavailable"
                     ? "metadata-unavailable"
                 : result.stale ? "blocked"
                                : "current");
    } else
      save_phase(state["phase"].get<std::string>());
    return result;
  };
  save_phase("checking");
  const UpdateConfigResult configured = LoadUpdateConfig(paths.config_file);
  result.warnings = configured.warnings;
  if (!configured) {
    result.error = configured.error;
    return finish();
  }
  const CompatibilityCatalogResult catalog =
      LoadCompatibilityCatalog(paths.compatibility_manifest);
  if (!catalog) {
    result.error = catalog.error;
    return finish();
  }
  const auto preferred = PreferredSupportedProfile(catalog.profiles);
  if (!preferred.has_value()) {
    result.error = "no preferred supported Roblox profile is available";
    return finish();
  }
  supported_version_code = preferred->version_code;

  PayloadStore store(paths.data_root, paths.compatibility_manifest,
                     paths.runtime_binary);
  const PayloadStoreResult current =
      request.download_only ? store.InspectCurrent() : store.VerifyCurrent();
  PayloadStoreResult installed = current;
  if (!current && !current.payload_id.empty() &&
      !current.host_abi_profile.empty() &&
      !current.compatibility_manifest.empty()) {
    installed.error.clear();
  } else if (!current) {
    installed = store.InspectCurrent();
  }
  if (request.force_run_latest) {
    UpdateResult unsafe =
        RunUnsafeLatest(paths, request, configured.config, catalog.profiles,
                        installed, &store);
    unsafe.warnings = std::move(result.warnings);
    result = std::move(unsafe);
    return finish();
  }
  if (!configured.config.automatic &&
      (request.download_only || (request.startup_preflight && current))) {
    save_phase("disabled");
    result.payload_id = current.payload_id;
    result.message = "automatic Roblox updates are disabled";
    return finish();
  }
  const ProviderChain provider = BuildProviderChain(configured.config, paths.download_sources_manifest);
  std::optional<ProviderVersion> latest_version;
  const bool first_direct3d9 = direct3d9 && !current && !request.download_only;
  if (request.startup_preflight) state["metadata_status"] = "deferred";
  if (!request.startup_preflight || first_direct3d9) {
    const ProviderVersion latest = [&] {
      StageTimer timer("check-latest");
      return provider.CheckLatest();
    }();
    state["checked_at"] = std::time(nullptr);
    if (latest) {
      state["metadata_status"] = "available";
      latest_version = latest;
      if (StoredVersion(state["latest_seen"]).version_code <=
          latest.version_code) {
        state["latest_seen"] = {{"version_name", latest.version_name},
                                {"version_code", latest.version_code}};
      }
    } else {
      state["metadata_status"] = "unavailable";
      result.warnings.push_back("update metadata is temporarily unavailable: " +
                                latest.error);
    }
  }
  const ProviderVersion downloaded = StoredVersion(state["latest_downloaded"]);
  Candidate staged_download;
  if (downloaded && (!latest_version ||
                     downloaded.version_code > latest_version->version_code) &&
      (!request.startup_preflight || current ||
       FindSupportedProfile(catalog.profiles, downloaded.version_name,
                             downloaded.version_code))) {
    const ExpectedPayloadIdentity identity{
        downloaded.version_name, downloaded.version_code, {}};
    const bool already_current =
        current && current.version_code == downloaded.version_code &&
        current.version_name == downloaded.version_name;
    if (!already_current)
      staged_download = FindStagedCandidate(
          paths, identity, false, static_cast<bool>(current),
          CanaryGraphicsBackendName(request.canary_graphics_backend));
    if (already_current || staged_download) latest_version = downloaded;
  }
  if (request.download_only && !latest_version) {
    result.payload_id = current.payload_id;
    result.message = "cannot discover a newer Roblox release";
    return finish();
  }
  if (current && latest_version &&
      current.version_code >= latest_version->version_code &&
      current.version_code >= preferred->version_code) {
    result.payload_id = current.payload_id;
    result.message = "Roblox " + current.version_name + " is installed";
    if (!request.download_only) {
      std::vector<std::string> keep;
      if (downloaded && state["latest_downloaded"].contains("payload_id") &&
          state["latest_downloaded"]["payload_id"].is_string()) {
        keep.push_back(
            state["latest_downloaded"]["payload_id"].get<std::string>());
      }
      result.message += CollectSupersededPayloads(
          &store, keep, ReferencePayloadIds(paths, catalog.profiles));
    }
    return finish();
  }
  const ProviderVersion* const newest_offered =
      latest_version.has_value() ? &*latest_version : nullptr;
  const std::vector<UpdateCandidatePlan> plans =
      first_direct3d9
          ? PlanFirstDirect3D9(catalog.profiles,
                               paths.download_sources_manifest, newest_offered)
          : PlanUpdateCandidates(catalog.profiles, *preferred, newest_offered,
                                 current, installed);
  if (plans.empty()) {
    if (!current) {
      result.error = "no Roblox payload is available to install";
      return finish();
    }
    result.payload_id = current.payload_id;
    result.message = "installed Roblox " + current.version_name + " (" +
                     std::to_string(current.version_code) + ") remains installed";
    return finish();
  }

  RemoveStaleWorkspaces(paths.cache_root / "downloads/native-updater");
  std::uint64_t newest = StoredVersion(state["latest_seen"]).version_code;
  std::vector<std::uint64_t> needed;
  for (const UpdateCandidatePlan& plan : plans) {
    newest = std::max(newest, plan.identity.version_code);
    needed.push_back(plan.identity.version_code);
  }
  if (const std::optional<SupportedPayloadProfile> reference =
          ResolveReferenceProfile(paths.host_abi_reference_profile,
                                  catalog.profiles, nullptr))
    needed.push_back(reference->version_code);
  RemoveOlderArchives(paths.cache_root / "downloads/native-updater/archives",
                      newest, needed);
  const std::filesystem::path workspace = UniqueDirectory(
      paths.cache_root / "downloads/native-updater", &result.error);
  if (!result.error.empty()) return finish();
  std::error_code filesystem_error;
  const auto cleanup = [&]() {
    std::filesystem::remove_all(workspace, filesystem_error);
  };

  std::string blocked;
  const auto block_renderer = [&](const ExpectedPayloadIdentity& identity,
                                  std::string_view reason) {
    if (!direct3d9 || reason.find("Direct3D 9") == reason.npos) return;
    result.renderer_rejected = true;
    state["renderer_rejected"] = identity.version_name;
  };
  std::size_t attempt = 0;
  std::vector<std::string> examined;
  for (const UpdateCandidatePlan& plan : plans) {
    const std::string description = PlanDescription(plan);
    ++attempt;
    Candidate candidate;
    bool sources_tried = false;
    std::string waited_on;
    if (plan.reuse_installed) {
      candidate.staged = installed;
      candidate.identity = plan.identity;
      candidate.exact_supported = plan.exact_supported;
      candidate.profile = installed.host_abi_profile;
      candidate.compatibility = installed.compatibility_manifest;
    } else {
      if (StagedFor(staged_download, plan.identity)) {
        candidate = staged_download;
        candidate.identity = plan.identity;
        candidate.exact_supported = plan.exact_supported;
      } else {
        candidate = FindStagedCandidate(
            paths, plan.identity, plan.exact_supported,
            static_cast<bool>(current),
            CanaryGraphicsBackendName(request.canary_graphics_backend));
      }
      waited_on = candidate.staged.payload_id;
      if (!candidate.rejected.empty()) {
        examined.push_back(waited_on);
        blocked = description + " was rejected: " + candidate.rejected;
        block_renderer(plan.identity, candidate.rejected);
        continue;
      }
      const bool accept_voiceless =
          !current || VoiceWaitOver(state, plan.identity.version_code);
      if (candidate.voice_unchecked &&
          candidate.staged.payload_id != installed.payload_id) {
        candidate = AddVoiceLibrary(
            paths, &store, candidate,
            workspace / ("voice-" + std::to_string(attempt)),
            accept_voiceless);
      }
      if (!candidate && !candidate.skip_download &&
          !(candidate.only_voiceless && request.startup_preflight)) {
        const bool staged_voiceless = candidate.only_voiceless;
        save_phase("downloading");
        SetDownloadProgress(&save_progress);
        candidate = DownloadCandidate(
            &provider, &store, plan.identity, plan.exact_supported, paths,
            workspace / ("candidate-" + std::to_string(attempt)),
            accept_voiceless, [&] { save_phase("unpacking"); });
        SetDownloadProgress(nullptr);
        sources_tried = true;
        if (!candidate && staged_voiceless) candidate.only_voiceless = true;
      }
    }
    if (!candidate) {
      if (candidate.only_voiceless &&
          (sources_tried || candidate.skip_download))
        NoteVoiceWait(&state, plan.identity.version_code,
                      current ? current.version_code : 0);
      if (candidate.only_voiceless && !waited_on.empty())
        examined.push_back(waited_on);
      save_phase("blocked");
      blocked = description +
                (candidate.only_voiceless
                     ? " waits for a source with librobloxwebrtc.so: "
                     : " could not be prepared: ") +
                candidate.error;
      continue;
    }
    examined.push_back(candidate.staged.payload_id);
    if (StoredVersion(state["latest_downloaded"]).version_code <=
        candidate.staged.version_code) {
      state["latest_downloaded"] = {
          {"payload_id", candidate.staged.payload_id},
          {"version_name", candidate.staged.version_name},
          {"version_code", candidate.staged.version_code}};
    }
    if (request.download_only) {
      result.payload_id = current.payload_id;
      result.message = "Roblox " + candidate.staged.version_name +
                       " is downloaded for the next launch";
      save_phase("ready");
      cleanup();
      return finish();
    }
    save_phase("verifying");
    std::string candidate_error;
    bool candidate_rejected = false;
    if (!candidate.exact_supported && candidate.profile.empty()) {
      const ReferenceProfile reference =
          ResolveReference(paths, installed, catalog.profiles, &provider,
                           &store, workspace);
      if (!reference) {
        candidate_error = reference.error;
      } else {
        HostAbiDerivationOptions derivation;
        derivation.reference_library = reference.library;
        derivation.reference_profile = reference.profile;
        derivation.reference_compatibility_manifests =
            reference.compatibility_manifests;
        derivation.candidate_payload_directory =
            candidate.staged.payload_directory;
        derivation.output_directory =
            workspace / ("derived-" + std::to_string(attempt));
        const HostAbiDerivationResult derived = [&] {
          StageTimer timer("derive-host-abi");
          return DeriveHostAbiProfile(derivation);
        }();
        if (!derived) {
          candidate_error = derived.error;
          RecordRejection(paths, candidate, kDerivationRejection,
                          candidate_error);
        } else {
          candidate.profile = derived.profile;
          candidate.compatibility = derived.compatibility_manifest;
        }
      }
    }
    std::filesystem::path shader_table;
    if (candidate_error.empty() && direct3d9) {
      const ShaderTableResult table = make_shaders(candidate.staged);
      shader_table = table.table;
      if (!table) {
        candidate_error = "Direct3D 9 has no shaders for it: " + table.error;
        candidate_rejected = true;
      }
    }
    PayloadStoreResult promoted;
    if (candidate_error.empty()) {
      promoted = PromoteCandidate(paths, request, candidate, shader_table,
                                  &store, &candidate_error);
      candidate_rejected = !candidate_error.empty();
    }
    if (candidate_error.empty() && promoted) {
      result.changed = !current || current.payload_id != promoted.payload_id;
      result.payload_id = promoted.payload_id;
      result.message =
          candidate.exact_supported
              ? "installed exact-supported Roblox " + promoted.version_name +
                    " (" + std::to_string(promoted.version_code) + ")"
              : "Roblox " + promoted.version_name + " (" +
                    std::to_string(promoted.version_code) + ") passed two " +
                    std::string(CanaryGraphicsBackendName(
                        request.canary_graphics_backend)) +
                    " graphics canaries and is current";
      if (!blocked.empty()) result.message += "; " + blocked;
      result.message += CollectSupersededPayloads(
          &store, examined, ReferencePayloadIds(paths, catalog.profiles));
      cleanup();
      return finish();
    }
    if (candidate_rejected) {
      RecordRejection(
          paths, candidate,
          CanaryGraphicsBackendName(request.canary_graphics_backend),
          candidate_error);
      block_renderer(plan.identity, candidate_error);
    }
    blocked = description + " was rejected: " + candidate_error;
  }

  cleanup();
  if (!current) {
    result.error = "no Roblox payload could be installed; " + blocked;
    return finish();
  }
  save_phase("blocked");
  result.payload_id = current.payload_id;
  result.stale = latest_version.has_value() &&
                 current.version_code < latest_version->version_code;
  result.message = "kept Roblox " + current.version_name + " (" +
                   std::to_string(current.version_code) + "); " + blocked;
  if (result.stale) {
    result.message += "; Roblox " + latest_version->version_name +
                      " is published, so this session can be rejected as "
                      "outdated";
  }
  return finish();
}

}  // namespace blox7::update
