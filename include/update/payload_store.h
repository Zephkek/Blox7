#ifndef BLOX7_UPDATE_PAYLOAD_STORE_H_
#define BLOX7_UPDATE_PAYLOAD_STORE_H_

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "update/payload_integrity.h"

namespace blox7::update {

struct PayloadStoreResult {
  std::string payload_id;
  std::filesystem::path payload_directory;
  std::filesystem::path host_abi_profile;
  std::filesystem::path compatibility_manifest;
  std::filesystem::path approval_receipt;
  std::string version_name;
  std::uint64_t version_code = 0;
  std::string build_id;
  std::string error;

  explicit operator bool() const {
    return error.empty() && !payload_id.empty();
  }
};

struct PayloadGarbageResult {
  std::vector<std::string> removed;
  std::uintmax_t freed_bytes = 0;
  std::string error;

  explicit operator bool() const { return error.empty(); }
};

class PayloadStore final {
 public:
  PayloadStore(std::filesystem::path root,
               std::filesystem::path compatibility_manifest,
               std::filesystem::path runtime_binary = {});

  PayloadStoreResult Stage(const std::filesystem::path& prepared_payload,
                           PayloadIntegrityResult* verified = nullptr);
  PayloadStoreResult Promote(std::string_view payload_id,
                             const PayloadIntegrityResult& verified);
  PayloadStoreResult PromoteProbation(
      std::string_view payload_id, const PayloadIntegrityResult& verified,
      const std::filesystem::path& candidate_profile,
      const std::filesystem::path& candidate_compatibility,
      const std::array<std::filesystem::path, 2>& canary_logs);
  PayloadStoreResult InspectCurrent() const;
  PayloadStoreResult VerifyCurrent();
  PayloadGarbageResult CollectGarbage(
      const std::vector<std::string>& keep,
      const std::vector<std::string>& references = {});
  std::string StatusJson(std::string* error = nullptr) const;

 private:
  std::filesystem::path root_;
  std::filesystem::path compatibility_manifest_;
  std::filesystem::path runtime_binary_;
};

}  // namespace blox7::update

#endif  // BLOX7_UPDATE_PAYLOAD_STORE_H_
