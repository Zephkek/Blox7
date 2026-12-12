#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <openssl/ec_key.h>
#include <openssl/evp.h>
#include <openssl/nid.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "compat/guest_abi.h"
#include "update/payload_integrity.h"
#include "update/update_coordinator.h"

namespace {

namespace fs = std::filesystem;

constexpr std::size_t kBaseBytes = 3500000;
constexpr std::size_t kSplitBytes = 6000000;
constexpr std::size_t kResumedBytes = 2000000;
constexpr char kEtag[] = "\"blox7-progress\"";
constexpr char kBasePath[] = "/blox7/roblox/releases/download/700/base.apk";
constexpr char kSplitPath[] = "/blox7/roblox/releases/download/700/split.apk";

int g_failed;
std::mutex g_writes_mutex;
std::vector<std::pair<double, std::string>> g_writes;

void check(bool ok, const std::string& what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) g_failed = 1;
}

double now() {
  timespec time{};
  clock_gettime(CLOCK_MONOTONIC, &time);
  return static_cast<double>(time.tv_sec) + static_cast<double>(time.tv_nsec) / 1e9;
}

std::string self() {
  char path[4096] = {};
  const ssize_t size = readlink("/proc/self/exe", path, sizeof path - 1);
  return size > 0 ? std::string(path, static_cast<std::size_t>(size)) : std::string();
}

std::string read(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

void write(const fs::path& file, const std::string& text) {
  fs::create_directories(file.parent_path());
  std::ofstream(file, std::ios::binary | std::ios::trunc) << text;
}

std::string pattern(std::size_t size, std::uint32_t seed) {
  std::string bytes(size, '\0');
  for (std::size_t index = 0; index < size; ++index) {
    seed = seed * 1103515245u + 12345u;
    bytes[index] = static_cast<char>(seed >> 24);
  }
  return bytes;
}

struct Content {
  std::string body;
  std::size_t chunk = 0;
  useconds_t pause = 0;
};

class Origin {
 public:
  void Add(const std::string& path, Content content) { contents_[path] = std::move(content); }

  bool Start(const char* ca_file) {
    EC_KEY* ec = EC_KEY_new_by_curve_name(NID_X9_62_prime256v1);
    EVP_PKEY* key = EVP_PKEY_new();
    X509* cert = X509_new();
    if (ec == nullptr || key == nullptr || cert == nullptr || !EC_KEY_generate_key(ec) ||
        !EVP_PKEY_assign_EC_KEY(key, ec)) {
      return false;
    }
    X509_set_version(cert, 2);
    ASN1_INTEGER_set(X509_get_serialNumber(cert), 1);
    X509_gmtime_adj(X509_getm_notBefore(cert), -3600);
    X509_gmtime_adj(X509_getm_notAfter(cert), 3600);
    X509_set_pubkey(cert, key);
    X509_NAME* name = X509_get_subject_name(cert);
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char*>("github.com"), -1, -1,
                               0);
    X509_set_issuer_name(cert, name);
    GENERAL_NAMES* names = GENERAL_NAMES_new();
    GENERAL_NAME* dns = GENERAL_NAME_new();
    ASN1_IA5STRING* host = ASN1_IA5STRING_new();
    ASN1_STRING_set(host, "github.com", -1);
    GENERAL_NAME_set0_value(dns, GEN_DNS, host);
    sk_GENERAL_NAME_push(names, dns);
    X509_add1_ext_i2d(cert, NID_subject_alt_name, names, 0, 0);
    GENERAL_NAMES_free(names);
    if (!X509_sign(cert, key, EVP_sha256())) return false;
    FILE* pem = std::fopen(ca_file, "w");
    if (pem == nullptr || !PEM_write_X509(pem, cert)) return false;
    std::fclose(pem);
    ctx_ = SSL_CTX_new(TLS_server_method());
    if (ctx_ == nullptr || !SSL_CTX_use_certificate(ctx_, cert) || !SSL_CTX_use_PrivateKey(ctx_, key)) return false;
    X509_free(cert);
    EVP_PKEY_free(key);

    listener_ = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t length = sizeof address;
    if (listener_ < 0 || bind(listener_, reinterpret_cast<sockaddr*>(&address), sizeof address) != 0 ||
        listen(listener_, 16) != 0 || getsockname(listener_, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
      return false;
    }
    port_ = ntohs(address.sin_port);
    thread_ = std::thread([this] { Run(); });
    return true;
  }

  void Stop() {
    shutdown(listener_, SHUT_RDWR);
    close(listener_);
    thread_.join();
    for (std::thread& connection : connections_) connection.join();
  }

  std::string proxy() const { return "http://127.0.0.1:" + std::to_string(port_); }

 private:
  static std::string ReadHead(int connection, SSL* ssl) {
    std::string head;
    char byte = 0;
    while (head.size() < 8192 && head.find("\r\n\r\n") == std::string::npos) {
      const int got = ssl != nullptr ? SSL_read(ssl, &byte, 1) : static_cast<int>(::read(connection, &byte, 1));
      if (got <= 0) return {};
      head.push_back(byte);
    }
    return head;
  }

  void Run() {
    while (true) {
      const int connection = accept(listener_, nullptr, nullptr);
      if (connection < 0) return;
      connections_.emplace_back([this, connection] { Serve(connection); });
    }
  }

  void Serve(int connection) {
    static const char kConnected[] = "HTTP/1.1 200 Connection established\r\n\r\n";
    const std::string connect = ReadHead(connection, nullptr);
    if (connect.rfind("CONNECT ", 0) != 0) {
      close(connection);
      return;
    }
    if (connect.rfind("CONNECT github.com:443 ", 0) != 0) usleep(700 * 1000);
    if (::write(connection, kConnected, sizeof kConnected - 1) != static_cast<ssize_t>(sizeof kConnected - 1)) {
      close(connection);
      return;
    }
    SSL* ssl = SSL_new(ctx_);
    SSL_set_fd(ssl, connection);
    const std::string request = SSL_accept(ssl) == 1 ? ReadHead(connection, ssl) : std::string();
    const std::size_t space = request.find(' ');
    const std::string path =
        space == std::string::npos ? std::string() : request.substr(space + 1, request.find(' ', space + 1) - space - 1);
    const auto found = contents_.find(path);
    if (found == contents_.end()) {
      static const char kMissing[] = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
      if (!request.empty()) SSL_write(ssl, kMissing, sizeof kMissing - 1);
    } else {
      const Content& content = found->second;
      const std::size_t size = content.body.size();
      const std::size_t range = request.find("\r\nRange: bytes=");
      const std::size_t from = range == std::string::npos ? 0 : std::strtoull(request.c_str() + range + 15, nullptr, 10);
      std::string head = from > 0 ? "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes " + std::to_string(from) + "-" +
                                        std::to_string(size - 1) + "/" + std::to_string(size) + "\r\n"
                                  : std::string("HTTP/1.1 200 OK\r\n");
      head += "Content-Length: " + std::to_string(size - from) + "\r\nETag: " + kEtag + "\r\nConnection: close\r\n\r\n";
      bool ok = SSL_write(ssl, head.data(), static_cast<int>(head.size())) > 0;
      for (std::size_t sent = from; ok && sent < size; sent += content.chunk) {
        const int bytes = static_cast<int>(std::min(content.chunk, size - sent));
        ok = SSL_write(ssl, content.body.data() + sent, bytes) == bytes;
        if (content.pause > 0) usleep(content.pause);
      }
    }
    SSL_shutdown(ssl);
    SSL_free(ssl);
    close(connection);
  }

  std::map<std::string, Content> contents_;
  SSL_CTX* ctx_ = nullptr;
  int listener_ = -1;
  int port_ = 0;
  std::thread thread_;
  std::vector<std::thread> connections_;
};

struct Sample {
  double at = 0;
  std::string phase;
  bool progress = false;
  std::size_t done = 0;
  std::size_t total = 0;
  bool message = false;
};

Sample sample_of(const nlohmann::json& state, double at) {
  Sample sample;
  sample.at = at;
  sample.phase = state.value("phase", "");
  sample.progress = state.contains("download_done") && state["download_done"].is_number_unsigned() &&
                    state.contains("download_total") && state["download_total"].is_number_unsigned();
  if (sample.progress) {
    sample.done = state["download_done"].get<std::size_t>();
    sample.total = state["download_total"].get<std::size_t>();
  }
  sample.message = state.contains("message");
  return sample;
}

}  // namespace

extern "C" int rename(const char* from, const char* to) {
  const std::string_view target(to);
  const bool state = target.size() >= 12 && target.substr(target.size() - 12) == "/update.json";
  const std::string text = state ? read(from) : std::string();
  const int result = renameat(AT_FDCWD, from, AT_FDCWD, to);
  if (state && result == 0) {
    const std::lock_guard<std::mutex> lock(g_writes_mutex);
    g_writes.emplace_back(now(), text);
  }
  return result;
}

int main() {
  const fs::path root = "/tmp/updateprogress";
  fs::remove_all(root);
  fs::create_directories(root);

  const std::string base = pattern(kBaseBytes, 7);
  const std::string split = pattern(kSplitBytes, 11);
  write(root / "content/base.apk", base);
  write(root / "content/split.apk", split);

  const std::string ca_file = (root / "origin.pem").string();
  Origin origin;
  origin.Add(kBasePath, {base, 50000, 25000});
  origin.Add(kSplitPath, {split, 125000, 10000});
  if (!origin.Start(ca_file.c_str())) {
    std::printf("FAIL the local origin did not start\nFAILED\n");
    return 1;
  }
  setenv("BLOX7_CA_BUNDLE", ca_file.c_str(), 1);
  for (const char* name : {"no_proxy", "NO_PROXY", "all_proxy", "ALL_PROXY", "HTTPS_PROXY", "http_proxy", "HTTP_PROXY"})
    unsetenv(name);
  setenv("https_proxy", origin.proxy().c_str(), 1);

  blox7::update::UpdatePaths paths;
  paths.config_file = root / "config.yaml";
  paths.data_root = root / "data";
  paths.cache_root = root / "cache";
  paths.state_root = root / "state";
  paths.compatibility_manifest = root / "catalog.json";
  paths.signing_trust_manifest = root / "trust.json";
  paths.download_sources_manifest = root / "sources.json";
  paths.host_abi_reference_profile = root / "reference.json";
  paths.runtime_binary = self();
  paths.runtime_launcher = paths.runtime_binary;
  write(paths.config_file, "version: 1\nupdates:\n  github_repository: \"\"\n");
  const std::string build(40, 'a');
  const nlohmann::json profile = {{"version_name", "1.0.700"},
                                  {"version_code", 700},
                                  {"elf_build_id", build},
                                  {"status", "supported"},
                                  {"default_allowed", true},
                                  {"allow_legacy_binary_patches", false}};
  write(paths.compatibility_manifest,
        nlohmann::json{{"schema_version", 1}, {"profiles", nlohmann::json::array({profile})}}.dump(2));
  const std::string base_url = std::string("https://github.com") + kBasePath;
  const std::string split_url = std::string("https://github.com") + kSplitPath;
  const nlohmann::json archives = nlohmann::json::array(
      {{{"filename", "base.apk"},
        {"url", base_url},
        {"sha256", blox7::update::HashRegularFile(root / "content/base.apk")},
        {"size", kBaseBytes}},
       {{"filename", "split_config.x86_64.apk"},
        {"url", split_url},
        {"sha256", blox7::update::HashRegularFile(root / "content/split.apk")},
        {"size", kSplitBytes}}});
  const nlohmann::json source = {{"package", "com.roblox.client"},
                                 {"version_name", "1.0.700"},
                                 {"version_code", 700},
                                 {"abi", std::string(blox7::compat::kGuestAbi)},
                                 {"elf_build_id", build},
                                 {"archives", archives}};
  write(paths.download_sources_manifest,
        nlohmann::json{{"schema_version", 1}, {"sources", nlohmann::json::array({source})}}.dump(2));
  const fs::path pinned =
      paths.cache_root / "downloads/native-updater/archives" / (std::string(blox7::compat::kGuestAbi) + "-700") / "pinned";
  write(pinned / "base.apk.part", base.substr(0, kResumedBytes));
  write(pinned / "base.apk.part.json", nlohmann::json{{"url", base_url}, {"etag", kEtag}, {"size", kBaseBytes}}.dump());
  const fs::path state_file = paths.data_root / "update.json";
  write(state_file, nlohmann::json{{"schema_version", 1}, {"phase", "current"}, {"message", "Roblox 1.0.600 is installed"}}
                        .dump(2));

  blox7::update::UpdateRequest request;
  request.startup_preflight = true;
  const double started = now();
  const blox7::update::UpdateResult result = blox7::update::RunUpdate(paths, request);
  const double finished = now();
  origin.Stop();
  std::printf("     the update ran %.2f s: %s%s\n", finished - started, result.error.c_str(), result.message.c_str());
  std::vector<Sample> samples;
  for (const auto& [at, text] : g_writes) {
    const nlohmann::json state = nlohmann::json::parse(text, nullptr, false);
    if (state.is_object()) samples.push_back(sample_of(state, at));
  }

  std::vector<Sample> progress;
  std::size_t last_progress = 0;
  for (std::size_t index = 0; index < samples.size(); ++index) {
    const Sample& sample = samples[index];
    std::printf("     %7.3f s %-12s%s", sample.at - started, sample.phase.c_str(), sample.message ? " message" : "");
    if (sample.progress) std::printf(" %zu of %zu", sample.done, sample.total);
    std::printf("\n");
    if (sample.progress && sample.phase == "downloading") {
      progress.push_back(sample);
      last_progress = index;
    }
  }

  check(progress.size() >= 3, "update.json shows how far the download is while roblox downloads");
  check(!progress.empty() && std::all_of(progress.begin(), progress.end(),
                                         [](const Sample& s) { return s.total == kBaseBytes + kSplitBytes; }),
        "the progress counts both apks as one download");
  check(!progress.empty() && progress.front().done >= kResumedBytes,
        "a resumed download counts the bytes it already had");
  bool forward = true;
  bool changed = true;
  double gap = 1e9;
  for (std::size_t index = 1; index < progress.size(); ++index) {
    forward = forward && progress[index].done >= progress[index - 1].done;
    if (progress[index].done == progress[index].total) continue;
    changed = changed && progress[index].done / 1000000 != progress[index - 1].done / 1000000;
    gap = std::min(gap, progress[index].at - progress[index - 1].at);
  }
  check(forward, "the progress never goes back");
  check(!progress.empty() && progress.back().done == kBaseBytes + kSplitBytes,
        "the last progress is both apks in full");
  check(std::count_if(progress.begin(), progress.end(), [](const Sample& s) { return s.done == s.total; }) == 1,
        "and it is written once");
  std::printf("     %zu progress writes, closest two %.3f s apart\n", progress.size(), progress.size() > 1 ? gap : 0.0);
  check(progress.size() > 1 && gap >= 0.2, "until then progress reaches update.json at most about 4 times a second");
  check(changed, "and every write shows a new megabyte count");
  bool unpacking = false;
  for (std::size_t index = last_progress + 1; index < samples.size() && !progress.empty(); ++index)
    unpacking = unpacking || (samples[index].phase == "unpacking" && !samples[index].progress);
  check(unpacking, "update.json says unpacking once the download is done");
  check(std::none_of(samples.begin(), samples.end(),
                     [](const Sample& s) {
                       return s.message && (s.phase == "checking" || s.phase == "downloading" || s.phase == "unpacking");
                     }),
        "the last update's message is gone while the new one runs");
  const nlohmann::json final_state = nlohmann::json::parse(read(state_file), nullptr, false);
  check(final_state.is_object() && !final_state.contains("download_done") && !final_state.contains("download_total"),
        "a finished update leaves no progress behind");

  fs::remove_all(root);
  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
