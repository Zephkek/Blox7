#ifndef BLOX7_UPDATE_HTTP_DOWNLOAD_H_
#define BLOX7_UPDATE_HTTP_DOWNLOAD_H_

#include <cstddef>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace blox7::update {

struct HttpTransferRequest {
  std::string url;
  std::vector<std::string> headers;
  std::vector<std::string> allowed_hosts;
  std::filesystem::path ca_bundle;
  std::size_t maximum_bytes = 0;
  long connect_timeout_ms = 10000;
  long transfer_timeout_ms = 120000;
  long low_speed_bytes_per_second = 1024;
  long low_speed_seconds = 60;
  int maximum_attempts = 3;
  long retry_delay_ms = 2000;
  int maximum_redirects = 5;
  std::size_t progress_offset = 0;
  std::size_t progress_total = 0;
};

struct HttpBytesResult {
  std::string bytes;
  long status_code = 0;
  std::string error;

  explicit operator bool() const { return error.empty(); }
};

struct HttpDownloadResult {
  std::string error;

  explicit operator bool() const { return error.empty(); }
};

using DownloadProgress =
    std::function<void(std::size_t done, std::size_t total)>;

HttpBytesResult DownloadBytes(const HttpTransferRequest& request);

HttpDownloadResult DownloadFile(const HttpTransferRequest& request,
                                const std::filesystem::path& destination);

void SetDownloadProgress(const DownloadProgress* progress);

bool IsTrustedHttpsUrl(std::string_view url,
                       const std::vector<std::string>& allowed_hosts,
                       std::string* error = nullptr);

}  // namespace blox7::update

#endif  // BLOX7_UPDATE_HTTP_DOWNLOAD_H_
