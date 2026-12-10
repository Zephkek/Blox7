#include "runtime/ca_bundle.h"

#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace blox7::runtime {
namespace {

constexpr char kBundle[] = "/etc/ssl/certs/ca-certificates.crt";
constexpr char kWindowsRoots[] = "/etc/ssl/certs/windows.pem";
constexpr std::string_view kBegin = "-----BEGIN CERTIFICATE-----";
constexpr std::string_view kEnd = "-----END CERTIFICATE-----";

std::string ReadFile(const char* path) {
  std::string text;
  const int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return text;
  struct stat status {};
  if (fstat(fd, &status) == 0 && status.st_size > 0 && status.st_size <= 16 * 1024 * 1024) {
    text.resize(static_cast<std::size_t>(status.st_size));
    std::size_t done = 0;
    while (done < text.size()) {
      const ssize_t got = read(fd, text.data() + done, text.size() - done);
      if (got < 0 && errno == EINTR) continue;
      if (got <= 0) break;
      done += static_cast<std::size_t>(got);
    }
    text.resize(done);
  }
  close(fd);
  return text;
}

bool Replace(const char* path, const std::string& text) {
  const std::string temporary = std::string(path) + ".blox7";
  const int fd = open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (fd < 0) return false;
  std::size_t done = 0;
  while (done < text.size()) {
    const ssize_t wrote = write(fd, text.data() + done, text.size() - done);
    if (wrote < 0 && errno == EINTR) continue;
    if (wrote <= 0) break;
    done += static_cast<std::size_t>(wrote);
  }
  const bool ok = close(fd) == 0 && done == text.size() && rename(temporary.c_str(), path) == 0;
  if (!ok) unlink(temporary.c_str());
  return ok;
}

std::filesystem::path ShippedBundle() {
  std::array<char, 4097> exe{};
  const ssize_t length = readlink("/proc/self/exe", exe.data(), exe.size() - 1);
  if (length <= 0) return {};
  const std::string path(exe.data(), static_cast<std::size_t>(length));
  const std::filesystem::path bin = std::filesystem::path(path).parent_path();
  if (bin.filename() != "bin") return {};
  return bin.parent_path() / "root/etc/ssl/certs/ca-certificates.crt";
}

std::vector<std::string_view> Certificates(std::string_view pem) {
  std::vector<std::string_view> blocks;
  for (std::size_t at = pem.find(kBegin); at != std::string_view::npos;) {
    const std::size_t end = pem.find(kEnd, at);
    if (end == std::string_view::npos) break;
    blocks.push_back(pem.substr(at, end + kEnd.size() - at));
    at = pem.find(kBegin, end);
  }
  return blocks;
}

bool Readable(std::string_view block) {
  std::unique_ptr<BIO, decltype(&BIO_free)> input(
      BIO_new_mem_buf(block.data(), static_cast<int>(block.size())), BIO_free);
  std::unique_ptr<X509, decltype(&X509_free)> certificate(
      input ? PEM_read_bio_X509(input.get(), nullptr, nullptr, nullptr) : nullptr, X509_free);
  ERR_clear_error();
  return certificate != nullptr;
}

}  // namespace

void AddWindowsRoots() {
  const std::filesystem::path shipped = ShippedBundle();
  std::string bundle = shipped.empty() ? std::string() : ReadFile(shipped.c_str());
  if (bundle.empty()) return;
  const std::string windows = ReadFile(kWindowsRoots);
  int unreadable = 0, trusted = 0;
  std::string added;
  for (const std::string_view block : Certificates(windows)) {
    if (!Readable(block)) {
      ++unreadable;
      continue;
    }
    added.append(block) += '\n';
    ++trusted;
  }
  if (!added.empty() && bundle.back() != '\n') bundle += '\n';
  bundle += added;
  if (trusted) {
    std::cout << "  [runtime] trusting " << trusted << " certificates from windows\n";
  }
  if (unreadable) {
    std::cerr << "  [runtime] " << unreadable
              << " windows certificates can't be read, left out\n";
  }
  if (ReadFile(kBundle) != bundle && !Replace(kBundle, bundle)) {
    std::cerr << "  [runtime] cannot update " << kBundle << '\n';
  }
}

}  // namespace blox7::runtime
