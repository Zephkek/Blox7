#ifndef BLOX7_SERVICES_HTTP_CLIENT_H_
#define BLOX7_SERVICES_HTTP_CLIENT_H_

#include <cstddef>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace blox7 {
namespace services {

struct HttpRequest {
  std::string url;
  std::vector<std::string> headers;
  long timeout_ms = 15000;
  size_t maximum_body_bytes = 16 * 1024 * 1024;
  bool follow_redirects = true;
};

struct HttpResponse {
  HttpResponse() = default;
  HttpResponse(bool transport, long status, std::string response_body,
               std::string response_error,
               std::vector<std::string> response_headers = {})
      : transport_ok(transport),
        status_code(status),
        body(std::move(response_body)),
        error(std::move(response_error)),
        headers(std::move(response_headers)) {}

  bool transport_ok = false;
  long status_code = 0;
  std::string body;
  std::string error;
  std::vector<std::string> headers;
};

class HttpClient {
 public:
  virtual ~HttpClient() = default;
  virtual HttpResponse Get(const HttpRequest& request) = 0;
  virtual HttpResponse Post(const HttpRequest& request,
                            const std::string& body) = 0;
};

class CurlHttpClient final : public HttpClient {
 public:
  CurlHttpClient();
  ~CurlHttpClient() override;

  CurlHttpClient(const CurlHttpClient&) = delete;
  CurlHttpClient& operator=(const CurlHttpClient&) = delete;

  HttpResponse Get(const HttpRequest& request) override;
  HttpResponse Post(const HttpRequest& request,
                    const std::string& body) override;

 private:
  HttpResponse Perform(const HttpRequest& request,
                       const std::string* post_body);

  std::mutex mutex_;
  void* handle_ = nullptr;
  std::string user_agent_;
  std::optional<std::string> ca_bundle_;
  std::string proxy_url_;
  std::string no_proxy_;
  std::string proxy_username_;
  std::string proxy_password_;
};

}  // namespace services
}  // namespace blox7

#endif  // BLOX7_SERVICES_HTTP_CLIENT_H_
