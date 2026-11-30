#include "compat/host_abi_experiment.h"

#include <iostream>

namespace blox7::compat {

HostAbiExperimentResult
InstallHostAbiExperiment(uintptr_t library_base,
                         const HostAbiProfile &profile) noexcept {
  HostAbiExperimentResult result;
  result.uses_native_mimalloc = true;
  if (library_base == 0 || profile.bridge_entry_count == 0 ||
      profile.bridge_entry_count > profile.bridge_entries.size()) {
    result.error = "invalid host ABI profile";
    return result;
  }

  std::cout << "  [compat] native allocator retained; host allocator "
               "bridges disabled\n";
  std::cout << std::flush;
  result.installed = true;
  return result;
}

bool InitializeHostAbiThread(uintptr_t library_base,
                             const HostAbiProfile &profile) noexcept {
  if (library_base == 0 ||
      profile.data_seeds.allocator_thread_initializer == 0) {
    return false;
  }
  using ThreadInitializer = void (*)();
  auto *initializer = reinterpret_cast<ThreadInitializer>(
      library_base + profile.data_seeds.allocator_thread_initializer);
  initializer();
  return true;
}

NativeMimallocBootstrapStatus CompleteNativeMimallocConstructor(
    uintptr_t library_base, const HostAbiProfile &profile,
    size_t constructor_index) noexcept {
  if (!profile.ShouldInitializeNativeMimallocThreadAfterConstructor(
          constructor_index)) {
    return NativeMimallocBootstrapStatus::kNotRequired;
  }
  return InitializeHostAbiThread(library_base, profile)
             ? NativeMimallocBootstrapStatus::kInitialized
             : NativeMimallocBootstrapStatus::kFailed;
}

NativePreJniBootstrapStatus InitializeNativePreJniRegistry(
    uintptr_t library_base, const HostAbiProfile &profile) noexcept {
  if (library_base == 0 || !profile.HasValidNativePreJniBootstrap()) {
    return NativePreJniBootstrapStatus::kNotRequired;
  }

  auto **registry_slot = reinterpret_cast<void **>(
      library_base + profile.native_pre_jni_bootstrap.registry_slot);
  if (*registry_slot != nullptr) {
    return NativePreJniBootstrapStatus::kAlreadyInitialized;
  }

  using RegistryInitializer = void (*)();
  auto *initializer = reinterpret_cast<RegistryInitializer>(
      library_base + profile.native_pre_jni_bootstrap.registry_initializer);
  initializer();
  return *registry_slot != nullptr ? NativePreJniBootstrapStatus::kInitialized
                                   : NativePreJniBootstrapStatus::kFailed;
}

} // namespace blox7::compat
