#ifndef BLOX7_UPDATE_APKPURE_PROVIDER_H_
#define BLOX7_UPDATE_APKPURE_PROVIDER_H_

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "update/apk_provider.h"
#include "update/http_download.h"

namespace blox7::update {

ProviderVersion ParseApkPureLatestMetadata(std::string_view metadata);

std::vector<std::string> ParseApkPureExactDownloadUrls(
    std::string_view metadata, std::string_view version,
    std::string* error = nullptr, std::uint64_t version_code = 0);

class ApkPureProvider final : public ApkProvider {
 public:
  std::string_view name() const override { return "apk-pure"; }

  ProviderVersion CheckLatest() const override;

  ProviderDownloadResult DownloadExact(
      const ProviderVersion& version,
      const std::filesystem::path& output_directory,
      int progress_fd = -1) const override;
  ProviderDownloadResult DownloadVerified(
      const ProviderVersion& version,
      const std::filesystem::path& output_directory, int progress_fd,
      const ArchiveValidator& validate) const override;
};

}  // namespace blox7::update

#endif  // BLOX7_UPDATE_APKPURE_PROVIDER_H_
