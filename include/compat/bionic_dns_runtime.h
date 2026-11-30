#ifndef BLOX7_COMPAT_BIONIC_DNS_RUNTIME_H_
#define BLOX7_COMPAT_BIONIC_DNS_RUNTIME_H_

#include <netdb.h>
#include <sys/socket.h>

#include <cstdint>
#include <string_view>

namespace blox7 {
namespace compat {

constexpr int kBionicAddressInfoNameNotFound = 8;

bool IsBlockedCrashReportUploadHost(std::string_view host) noexcept;

int BionicGetAddressInfo(const char* node, const char* service,
                         const addrinfo* hints, addrinfo** result) noexcept;
void BionicFreeAddressInfo(addrinfo* info) noexcept;
hostent* BionicGetHostByName(const char* name) noexcept;

}  // namespace compat
}  // namespace blox7

extern "C" {

int blox7_bionic_getaddrinfo(const char* node, const char* service,
                             const addrinfo* hints, addrinfo** result);
void blox7_bionic_freeaddrinfo(addrinfo* info);
hostent* blox7_bionic_gethostbyname(const char* name);

}  // extern "C"

#endif  // BLOX7_COMPAT_BIONIC_DNS_RUNTIME_H_
