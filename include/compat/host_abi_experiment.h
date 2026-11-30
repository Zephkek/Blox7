#ifndef BLOX7_COMPAT_HOST_ABI_EXPERIMENT_H_
#define BLOX7_COMPAT_HOST_ABI_EXPERIMENT_H_

#include <cstddef>
#include <cstdint>

#include "compat/host_abi_profile.h"

namespace blox7::compat {

struct HostAbiExperimentResult {
  bool installed = false;
  bool uses_native_mimalloc = false;
  const char *error = nullptr;

  explicit operator bool() const noexcept { return installed; }
};

enum class NativeMimallocBootstrapStatus {
  kNotRequired,
  kInitialized,
  kFailed,
};

enum class NativePreJniBootstrapStatus {
  kNotRequired,
  kAlreadyInitialized,
  kInitialized,
  kFailed,
};

HostAbiExperimentResult
InstallHostAbiExperiment(uintptr_t library_base,
                         const HostAbiProfile &profile) noexcept;

bool InitializeHostAbiThread(uintptr_t library_base,
                             const HostAbiProfile &profile) noexcept;

NativeMimallocBootstrapStatus CompleteNativeMimallocConstructor(
    uintptr_t library_base, const HostAbiProfile &profile,
    size_t constructor_index) noexcept;

NativePreJniBootstrapStatus InitializeNativePreJniRegistry(
    uintptr_t library_base, const HostAbiProfile &profile) noexcept;

} // namespace blox7::compat

#endif // BLOX7_COMPAT_HOST_ABI_EXPERIMENT_H_
