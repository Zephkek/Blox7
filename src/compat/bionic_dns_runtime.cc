#include "compat/bionic_dns_runtime.h"

#include <netdb.h>

#include <array>
#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <string_view>

namespace blox7 {
namespace compat {
namespace {

constexpr int kBionicAddressInfoFailure = 4;
constexpr int kBionicAddressInfoMemory = 6;

constexpr std::array<std::string_view, 3> kBlockedUploadSuffixes = {
    "crashes.rbxinfra.com",
    "backtrace.rbx.com",
    "backtrace.io",
};

bool EqualAsciiCaseInsensitive(std::string_view left,
                               std::string_view right) noexcept {
  if (left.size() != right.size()) {
    return false;
  }
  for (std::size_t index = 0; index < left.size(); ++index) {
    const auto left_char = static_cast<unsigned char>(left[index]);
    const auto right_char = static_cast<unsigned char>(right[index]);
    if (std::tolower(left_char) != std::tolower(right_char)) {
      return false;
    }
  }
  return true;
}

bool IsHostOrSubdomain(std::string_view host,
                       std::string_view suffix) noexcept {
  if (EqualAsciiCaseInsensitive(host, suffix)) {
    return true;
  }
  if (host.size() <= suffix.size() ||
      host[host.size() - suffix.size() - 1] != '.') {
    return false;
  }
  return EqualAsciiCaseInsensitive(host.substr(host.size() - suffix.size()),
                                   suffix);
}

int BionicAddressInfoError(int host_error) noexcept {
  if (host_error == 0) {
    return 0;
  }
#ifdef EAI_ADDRFAMILY
  if (host_error == EAI_ADDRFAMILY) {
    return 1;
  }
#endif
  if (host_error == EAI_AGAIN) {
    return 2;
  }
  if (host_error == EAI_BADFLAGS) {
    return 3;
  }
  if (host_error == EAI_FAIL) {
    return kBionicAddressInfoFailure;
  }
  if (host_error == EAI_FAMILY) {
    return 5;
  }
  if (host_error == EAI_MEMORY) {
    return kBionicAddressInfoMemory;
  }
#ifdef EAI_NODATA
  if (host_error == EAI_NODATA) {
    return 7;
  }
#endif
  if (host_error == EAI_NONAME) {
    return kBionicAddressInfoNameNotFound;
  }
  if (host_error == EAI_SERVICE) {
    return 9;
  }
  if (host_error == EAI_SOCKTYPE) {
    return 10;
  }
  if (host_error == EAI_SYSTEM) {
    return 11;
  }
#ifdef EAI_OVERFLOW
  if (host_error == EAI_OVERFLOW) {
    return 14;
  }
#endif
  return kBionicAddressInfoFailure;
}

addrinfo HostHints(const addrinfo* hints) noexcept {
  addrinfo host_hints{};
  if (hints != nullptr) {
    host_hints.ai_flags = hints->ai_flags;
    host_hints.ai_family = hints->ai_family;
    host_hints.ai_socktype = hints->ai_socktype;
    host_hints.ai_protocol = hints->ai_protocol;
  }
  return host_hints;
}

}  // namespace

static_assert(sizeof(void*) == 8,
              "the current Bionic DNS runtime supports x86-64 only");

bool IsBlockedCrashReportUploadHost(std::string_view host) noexcept {
  while (!host.empty() && host.back() == '.') {
    host.remove_suffix(1);
  }
  for (const std::string_view suffix : kBlockedUploadSuffixes) {
    if (IsHostOrSubdomain(host, suffix)) {
      return true;
    }
  }
  return false;
}

int BionicGetAddressInfo(const char* node, const char* service,
                         const addrinfo* hints, addrinfo** result) noexcept {
  if (result == nullptr) {
    return kBionicAddressInfoFailure;
  }
  *result = nullptr;
  if (node != nullptr && IsBlockedCrashReportUploadHost(node)) {
    return kBionicAddressInfoNameNotFound;
  }

  const addrinfo host_hints = HostHints(hints);
  return BionicAddressInfoError(::getaddrinfo(
      node, service, hints != nullptr ? &host_hints : nullptr, result));
}

void BionicFreeAddressInfo(addrinfo* info) noexcept {
  ::freeaddrinfo(info);
}

hostent* BionicGetHostByName(const char* name) noexcept {
  if (name != nullptr && IsBlockedCrashReportUploadHost(name)) {
    h_errno = HOST_NOT_FOUND;
    return nullptr;
  }
  return ::gethostbyname(name);
}

}  // namespace compat
}  // namespace blox7

extern "C" int blox7_bionic_getaddrinfo(const char* node, const char* service,
                                        const addrinfo* hints,
                                        addrinfo** result) {
  return blox7::compat::BionicGetAddressInfo(node, service, hints, result);
}

extern "C" void blox7_bionic_freeaddrinfo(addrinfo* info) {
  blox7::compat::BionicFreeAddressInfo(info);
}

extern "C" hostent* blox7_bionic_gethostbyname(const char* name) {
  return blox7::compat::BionicGetHostByName(name);
}
