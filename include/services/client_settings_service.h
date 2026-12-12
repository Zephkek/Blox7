#ifndef BLOX7_SERVICES_CLIENT_SETTINGS_SERVICE_H_
#define BLOX7_SERVICES_CLIENT_SETTINGS_SERVICE_H_

#include <cstddef>
#include <filesystem>
#include <future>
#include <memory>
#include <string>
#include <string_view>

#include "services/http_client.h"

namespace blox7 {
namespace services {

enum class ClientSettingsSource {
  kExplicitJson,
  kExplicitFile,
  kDownloaded,
  kCache,
  kEmptyDefaults,
};

struct ClientSettingsOptions {
  std::string explicit_json;
  std::filesystem::path explicit_file;
  std::filesystem::path cache_file;
  std::string application = "GoogleAndroidApp";
  std::string url;
  bool auto_update = true;
};

struct ClientSettingsResult {
  std::string json;
  ClientSettingsSource source = ClientSettingsSource::kEmptyDefaults;
  bool cache_updated = false;
  std::string error;
};

struct FflagsMergeResult {
  std::string json;
  bool loaded = false;
  bool damaged = false;
  std::size_t count = 0;
  std::string error;
};

FflagsMergeResult LoadAndMergeFflagsFile(const std::filesystem::path& path,
                                         std::string_view base_json);

class ClientSettingsService {
 public:
  explicit ClientSettingsService(HttpClient& http_client)
      : http_client_(http_client) {}

  ClientSettingsResult Resolve(const ClientSettingsOptions& options,
                               std::string* cache_update);

  static std::string DefaultUrl(const std::string& application);
  static bool IsValidJson(const std::string& content);

 private:
  HttpClient& http_client_;
};

std::shared_future<ClientSettingsResult> FetchClientSettings(
    std::unique_ptr<HttpClient> http_client, ClientSettingsOptions options);

}  // namespace services
}  // namespace blox7

#endif  // BLOX7_SERVICES_CLIENT_SETTINGS_SERVICE_H_
