#include <arpa/inet.h>
#include <netinet/in.h>
#include <openssl/ec_key.h>
#include <openssl/evp.h>
#include <openssl/nid.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "services/http_client.h"

namespace {

int g_failed;

void check(bool ok, const std::string& what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) g_failed = 1;
}

class TlsServer {
 public:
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
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char*>("127.0.0.1"), -1, -1,
                               0);
    X509_set_issuer_name(cert, name);
    GENERAL_NAMES* names = GENERAL_NAMES_new();
    GENERAL_NAME* ip = GENERAL_NAME_new();
    ASN1_OCTET_STRING* address = ASN1_OCTET_STRING_new();
    const unsigned char loopback[4] = {127, 0, 0, 1};
    ASN1_OCTET_STRING_set(address, loopback, 4);
    GENERAL_NAME_set0_value(ip, GEN_IPADD, address);
    sk_GENERAL_NAME_push(names, ip);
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
    sockaddr_in address_in{};
    address_in.sin_family = AF_INET;
    address_in.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t length = sizeof address_in;
    if (listener_ < 0 || bind(listener_, reinterpret_cast<sockaddr*>(&address_in), sizeof address_in) != 0 ||
        listen(listener_, 16) != 0 || getsockname(listener_, reinterpret_cast<sockaddr*>(&address_in), &length) != 0) {
      return false;
    }
    port_ = ntohs(address_in.sin_port);
    thread_ = std::thread([this] { Run(); });
    return true;
  }

  void Stop() {
    shutdown(listener_, SHUT_RDWR);
    close(listener_);
    thread_.join();
    for (std::thread& connection : connections_) connection.join();
  }

  std::string url() const { return "https://127.0.0.1:" + std::to_string(port_) + "/v1/test"; }
  int accepted() const { return accepted_.load(); }
  std::string last_user_agent() {
    std::lock_guard<std::mutex> lock(mutex_);
    return user_agent_;
  }

 private:
  void Run() {
    while (true) {
      const int connection = accept(listener_, nullptr, nullptr);
      if (connection < 0) return;
      accepted_.fetch_add(1);
      connections_.emplace_back([this, connection] { Serve(connection); });
    }
  }

  void Serve(int connection) {
    SSL* ssl = SSL_new(ctx_);
    SSL_set_fd(ssl, connection);
    if (SSL_accept(ssl) == 1) {
      std::string pending;
      char buffer[4096];
      while (true) {
        const size_t end = pending.find("\r\n\r\n");
        if (end == std::string::npos) {
          const int got = SSL_read(ssl, buffer, sizeof buffer);
          if (got <= 0) break;
          pending.append(buffer, static_cast<size_t>(got));
          continue;
        }
        const std::string head = pending.substr(0, end);
        pending.erase(0, end + 4);
        const size_t agent = head.find("\r\nUser-Agent: ");
        if (agent != std::string::npos) {
          const size_t from = agent + 14;
          std::lock_guard<std::mutex> lock(mutex_);
          user_agent_ = head.substr(from, head.find("\r\n", from) - from);
        }
        const std::string body = "{\"ok\":true}";
        const std::string reply = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                                  std::to_string(body.size()) + "\r\n\r\n" + body;
        if (SSL_write(ssl, reply.data(), static_cast<int>(reply.size())) <= 0) break;
      }
    }
    SSL_free(ssl);
    close(connection);
  }

  SSL_CTX* ctx_ = nullptr;
  int listener_ = -1;
  int port_ = 0;
  std::atomic<int> accepted_{0};
  std::thread thread_;
  std::vector<std::thread> connections_;
  std::mutex mutex_;
  std::string user_agent_;
};

}  // namespace

int main() {
  mkdir("/tmp", 0700);
  const char* ca_file = "/tmp/blox7-httpclient-test.pem";
  TlsServer server;
  if (!server.Start(ca_file)) {
    std::printf("FAIL the local tls server did not start\nFAILED\n");
    return 1;
  }
  setenv("BLOX7_CA_BUNDLE", ca_file, 1);
  setenv("BLOX7_USER_AGENT", "Blox7Test/1", 1);
  unsetenv("BLOX7_HTTP_PROXY_HOST");
  for (const char* name : {"https_proxy", "HTTPS_PROXY", "all_proxy", "ALL_PROXY", "no_proxy", "NO_PROXY"}) {
    unsetenv(name);
  }

  blox7::services::HttpRequest request;
  request.url = server.url();
  request.headers.push_back("Accept: application/json");
  {
    blox7::services::CurlHttpClient client;
    bool all_ok = true;
    for (int i = 0; i < 3; ++i) {
      const blox7::services::HttpResponse response = client.Get(request);
      if (!response.transport_ok || response.status_code != 200 || response.body != "{\"ok\":true}") {
        std::printf("     request %d: transport=%d status=%ld error=%s\n", i, response.transport_ok,
                    response.status_code, response.error.c_str());
        all_ok = false;
      }
    }
    check(all_ok, "three requests through one client all answer 200");
    check(server.accepted() == 1,
          "three requests through one client share one connection (opened " + std::to_string(server.accepted()) + ")");
  }

  {
    blox7::services::CurlHttpClient client;
    std::atomic<int> bad{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
      threads.emplace_back([&] {
        for (int i = 0; i < 10; ++i) {
          const blox7::services::HttpResponse response = client.Get(request);
          if (!response.transport_ok || response.status_code != 200) bad.fetch_add(1);
        }
      });
    }
    for (std::thread& thread : threads) thread.join();
    check(bad.load() == 0, "40 requests from 4 threads through one client all answer 200");
  }

  {
    setenv("BLOX7_USER_AGENT", "Blox7Test/first", 1);
    blox7::services::CurlHttpClient client;
    setenv("BLOX7_USER_AGENT", "Blox7Test/second", 1);
    setenv("BLOX7_CA_BUNDLE", "/tmp/blox7-httpclient-missing.pem", 1);
    const blox7::services::HttpResponse response = client.Get(request);
    check(response.transport_ok && response.status_code == 200,
          "a client keeps the certificate bundle it was made with");
    check(server.last_user_agent() == "Blox7Test/first",
          "a client keeps the user agent it was made with (server saw " + server.last_user_agent() + ")");
    setenv("BLOX7_CA_BUNDLE", ca_file, 1);
  }

  {
    blox7::services::CurlHttpClient client;
    setenv("https_proxy", "http://127.0.0.1:9", 1);
    const blox7::services::HttpResponse response = client.Get(request);
    if (!response.transport_ok) std::printf("     %s\n", response.error.c_str());
    check(response.transport_ok && response.status_code == 200, "a proxy set after the client is made is not used");
    unsetenv("https_proxy");
  }
  {
    setenv("https_proxy", "http://127.0.0.1:9", 1);
    blox7::services::CurlHttpClient client;
    unsetenv("https_proxy");
    const blox7::services::HttpResponse response = client.Get(request);
    check(!response.transport_ok, "a proxy set when the client is made is used");
  }
  {
    setenv("https_proxy", "http://127.0.0.1:9", 1);
    setenv("no_proxy", "127.0.0.1", 1);
    blox7::services::CurlHttpClient client;
    unsetenv("https_proxy");
    unsetenv("no_proxy");
    const blox7::services::HttpResponse response = client.Get(request);
    if (!response.transport_ok) std::printf("     %s\n", response.error.c_str());
    check(response.transport_ok && response.status_code == 200, "no_proxy set when the client is made is honoured");
  }

  server.Stop();
  unlink(ca_file);
  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
