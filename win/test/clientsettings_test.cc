#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "services/client_settings_service.h"
#include "services/http_client.h"

namespace {

using blox7::services::ClientSettingsOptions;
using blox7::services::ClientSettingsResult;
using blox7::services::ClientSettingsSource;
using blox7::services::HttpRequest;
using blox7::services::HttpResponse;

int g_failed;

void check(bool ok, const std::string& what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) g_failed = 1;
}

struct Gate {
  std::mutex mutex;
  std::condition_variable condition;
  bool open = true;
  bool entered = false;
};

class ScriptedHttpClient final : public blox7::services::HttpClient {
 public:
  ScriptedHttpClient(HttpResponse answer, std::shared_ptr<Gate> gate) : answer_(std::move(answer)), gate_(std::move(gate)) {}
  HttpResponse Get(const HttpRequest&) override {
    std::unique_lock<std::mutex> lock(gate_->mutex);
    gate_->entered = true;
    gate_->condition.notify_all();
    gate_->condition.wait(lock, [this] { return gate_->open; });
    return answer_;
  }
  HttpResponse Post(const HttpRequest&, const std::string&) override { return {}; }

 private:
  HttpResponse answer_;
  std::shared_ptr<Gate> gate_;
};

constexpr const char kRoot[] = "/tmp/blox7-clientsettings-test";

std::string Read(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(file), {});
}

void Write(const std::filesystem::path& path, const std::string& text) {
  std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
}

ClientSettingsOptions Options(const std::filesystem::path& cache) {
  ClientSettingsOptions options;
  options.cache_file = cache;
  options.url = "https://clientsettings.invalid/v2/settings/application/GoogleAndroidApp";
  return options;
}

ClientSettingsResult Resolve(const ClientSettingsOptions& options, HttpResponse answer, std::string* cache_update) {
  ScriptedHttpClient http(std::move(answer), std::make_shared<Gate>());
  return blox7::services::ClientSettingsService(http).Resolve(options, cache_update);
}

bool CacheBecomes(const std::filesystem::path& cache, const std::string& text) {
  for (int i = 0; i < 500; ++i) {
    if (Read(cache) == text) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return false;
}

}  // namespace

int main() {
  std::error_code ignored;
  std::filesystem::remove_all(kRoot, ignored);
  std::filesystem::create_directories(kRoot, ignored);
  const std::filesystem::path cache = std::string(kRoot) + "/clientsettings/GoogleAndroidApp.json";
  std::filesystem::create_directories(cache.parent_path(), ignored);

  const std::string old_flags = R"({"applicationSettings":{"FFlagOne":"False"}})";
  const std::string new_flags = R"({"applicationSettings":{"FFlagOne":"True"}})";

  {
    Write(cache, "cached bytes the server sends again");
    std::string cache_update;
    const ClientSettingsResult result =
        Resolve(Options(cache), {true, 200, "cached bytes the server sends again", {}}, &cache_update);
    check(result.source == ClientSettingsSource::kDownloaded && !result.cache_updated &&
              result.json == "cached bytes the server sends again" && cache_update.empty(),
          "flags that match the cache are used without parsing them again");
  }
  {
    Write(cache, old_flags);
    std::string cache_update;
    const ClientSettingsResult result = Resolve(Options(cache), {true, 200, new_flags, {}}, &cache_update);
    check(result.source == ClientSettingsSource::kDownloaded && result.cache_updated && result.json == new_flags,
          "changed flags are used");
    check(cache_update == new_flags && Read(cache) == old_flags,
          "changed flags are handed back for the cache instead of written before returning");
  }
  {
    Write(cache, old_flags);
    std::string cache_update;
    const ClientSettingsResult result = Resolve(Options(cache), {true, 200, "{broken", {}}, &cache_update);
    check(result.source == ClientSettingsSource::kCache && result.json == old_flags && cache_update.empty(),
          "a broken download falls back to the cache");
  }
  {
    Write(cache, old_flags);
    std::string cache_update;
    const ClientSettingsResult result =
        Resolve(Options(cache), {false, 0, {}, "Could not resolve host"}, &cache_update);
    check(result.source == ClientSettingsSource::kCache && result.json == old_flags && !result.error.empty(),
          "an unreachable server falls back to the cache and says why");
  }
  {
    Write(cache, old_flags);
    auto gate = std::make_shared<Gate>();
    gate->open = false;
    const auto started = std::chrono::steady_clock::now();
    std::shared_future<ClientSettingsResult> fetch = blox7::services::FetchClientSettings(
        std::make_unique<ScriptedHttpClient>(HttpResponse{true, 200, new_flags, {}}, gate), Options(cache));
    const auto returned = std::chrono::steady_clock::now() - started;
    {
      std::unique_lock<std::mutex> lock(gate->mutex);
      gate->condition.wait(lock, [&] { return gate->entered; });
    }
    check(returned < std::chrono::milliseconds(200) &&
              fetch.wait_for(std::chrono::milliseconds(50)) == std::future_status::timeout,
          "the fetch runs in the background while the caller goes on");
    {
      std::lock_guard<std::mutex> lock(gate->mutex);
      gate->open = true;
    }
    gate->condition.notify_all();
    const ClientSettingsResult& result = fetch.get();
    check(result.source == ClientSettingsSource::kDownloaded && result.cache_updated && result.json == new_flags,
          "the background fetch hands over the new flags");
    check(CacheBecomes(cache, new_flags), "the background fetch saves the new flags to the cache after");
  }
  {
    const std::filesystem::path blocked = std::string(kRoot) + "/not-a-directory";
    Write(blocked, "x");
    const std::filesystem::path unwritable = blocked / "GoogleAndroidApp.json";
    std::shared_future<ClientSettingsResult> fetch = blox7::services::FetchClientSettings(
        std::make_unique<ScriptedHttpClient>(HttpResponse{true, 200, new_flags, {}}, std::make_shared<Gate>()),
        Options(unwritable));
    const ClientSettingsResult& result = fetch.get();
    check(result.source == ClientSettingsSource::kDownloaded && result.json == new_flags,
          "fresh flags are used even when the cache can't be saved");
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
  }

  std::filesystem::remove_all(kRoot, ignored);
  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
