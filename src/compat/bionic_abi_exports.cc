#include "compat/bionic_abi_exports.h"

#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <dlfcn.h>
#include <link.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <string>
#include <cerrno>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "compat/bionic_pthread_create_runtime.h"
#include "compat/guest_abi.h"
#include "window/window.h"

volatile uintptr_t g_blox7_abort_libroblox_base = 0;
std::atomic<void*> g_current_jni_env_for_publish{nullptr};

namespace {

std::atomic<bool> g_legacy_bionic_diagnostics_enabled{false};

const char* EnvironmentOr(const char* name, const char* fallback) {
  const char* value = std::getenv(name);
  return value != nullptr && value[0] != '\0' ? value : fallback;
}

const char* GuestAbiPropertyValue() {
#if defined(__aarch64__)
  return "arm64-v8a";
#else
  return "x86_64";
#endif
}

}  // namespace

namespace blox7::compat {

void SetLegacyBionicDiagnosticsEnabled(bool enabled) {
  g_legacy_bionic_diagnostics_enabled.store(enabled, std::memory_order_release);
}

}  // namespace blox7::compat

extern "C" {
void* blox7_egl_display() { return blox7::window::GetEGLDisplay(); }
void* blox7_egl_surface() { return blox7::window::GetEGLSurface(); }
void* blox7_egl_context() { return blox7::window::GetEGLContext(); }
void* blox7_egl_config() { return blox7::window::GetEGLConfig(); }
void* blox7_native_window() { return blox7::window::GetNativeWindow(); }
__attribute__((visibility("default"))) void blox7_set_current_jni_env(
    void* env) {
  g_current_jni_env_for_publish.store(env, std::memory_order_release);
}
__attribute__((visibility("default"))) void* blox7_get_current_jni_env() {
  return g_current_jni_env_for_publish.load(std::memory_order_acquire);
}
__attribute__((noreturn)) void blox7_abort() {
  uintptr_t caller = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
  uintptr_t rax = 0;
  uintptr_t rbx = 0;
  uintptr_t rdi = 0;
  uintptr_t r15 = 0;
#if defined(__x86_64__)
  asm volatile("mov %%rax,%0" : "=r"(rax));
  asm volatile("mov %%rbx,%0" : "=r"(rbx));
  asm volatile("mov %%rdi,%0" : "=r"(rdi));
  asm volatile("mov %%r15,%0" : "=r"(r15));
#endif
  uintptr_t base = static_cast<uintptr_t>(g_blox7_abort_libroblox_base);
  uintptr_t caller_offset = (base != 0 && caller >= base) ? caller - base : 0;
  std::fprintf(stderr,
               "  [abort] bionic abort caller=%p off=0x%lx "
               "rax=%p rbx=%p rdi=%p r15=%p\n",
               reinterpret_cast<void*>(caller),
               static_cast<unsigned long>(caller_offset),
               reinterpret_cast<void*>(rax), reinterpret_cast<void*>(rbx),
               reinterpret_cast<void*>(rdi), reinterpret_cast<void*>(r15));
  if (g_legacy_bionic_diagnostics_enabled.load(std::memory_order_acquire) &&
      caller_offset == 0x2c18f35 && rbx >= 0x10000 &&
      rbx < 0x0000800000000000ULL) {
    const auto* key = reinterpret_cast<const uint64_t*>(rbx);
    std::fprintf(stderr,
                 "  [abort] emutls key=%p size=0x%llx align=0x%llx "
                 "index=0x%llx init=0x%llx\n",
                 reinterpret_cast<const void*>(key),
                 static_cast<unsigned long long>(key[0]),
                 static_cast<unsigned long long>(key[1]),
                 static_cast<unsigned long long>(key[2]),
                 static_cast<unsigned long long>(key[3]));
  }
  std::fflush(stderr);
  std::abort();
}
// our libc's own __system_property_get finds no property area, so roblox gets ours under that name
int blox7_system_property_get(const char* name, char* value) {
  if (value == nullptr) {
    return 0;
  }
  const char* result = "";
  if (name == nullptr) {
    result = "";
  } else if (std::strcmp(name, "ro.build.version.sdk") == 0) {
    result = "36";
  } else if (std::strcmp(name, "ro.build.version.release") == 0) {
    result = "16";
  } else if (std::strcmp(name, "ro.build.id") == 0) {
    result = "BP2A.250605.031.A3";
  } else if (std::strcmp(name, "ro.build.version.incremental") == 0) {
    result = "S908BXXSNGZD7";
  } else if (std::strcmp(name, "ro.build.fingerprint") == 0) {
    result = "samsung/b0sxeea/b0s:16/BP2A.250605.031.A3/S908BXXSNGZD7:user/release-keys";
  } else if (std::strcmp(name, "ro.build.type") == 0) {
    result = "user";
  } else if (std::strcmp(name, "ro.build.tags") == 0) {
    result = "release-keys";
  } else if (std::strcmp(name, "ro.soc.manufacturer") == 0) {
    result = "Samsung";
  } else if (std::strcmp(name, "ro.soc.model") == 0) {
    result = EnvironmentOr("BLOX7_DEVICE_SOC_MODEL", "s5e9925");
  } else if (std::strcmp(name, "ro.product.cpu.abi") == 0 ||
             std::strcmp(name, "ro.product.cpu.abilist") == 0 ||
             std::strcmp(name, "ro.product.cpu.abilist64") == 0) {
    result = GuestAbiPropertyValue();
  } else if (std::strcmp(name, "ro.product.cpu.abilist32") == 0) {
    result = "";
  } else if (std::strcmp(name, "ro.product.manufacturer") == 0) {
    result = EnvironmentOr("BLOX7_DEVICE_MANUFACTURER", "samsung");
  } else if (std::strcmp(name, "ro.product.model") == 0) {
    result = EnvironmentOr("BLOX7_DEVICE_MODEL", "SM-S908B");
  } else if (std::strcmp(name, "ro.product.brand") == 0) {
    result = EnvironmentOr("BLOX7_DEVICE_BRAND", "samsung");
  } else if (std::strcmp(name, "ro.product.device") == 0) {
    result = EnvironmentOr("BLOX7_DEVICE_CODE", "b0s");
  } else if (std::strcmp(name, "ro.product.name") == 0) {
    result = EnvironmentOr("BLOX7_DEVICE_SKU", "b0sxeea");
  } else if (std::strcmp(name, "ro.product.board") == 0 ||
             std::strcmp(name, "ro.hardware") == 0) {
    result = EnvironmentOr("BLOX7_DEVICE_SOC_MODEL", "s5e9925");
  } else if (std::strcmp(name, "debug.hwui.renderer") == 0) {
    result = "skiagl";
  }
  constexpr size_t kAndroidPropertyValueMax = 92;
  std::strncpy(value, result, kAndroidPropertyValueMax - 1);
  value[kAndroidPropertyValueMax - 1] = '\0';
  return static_cast<int>(std::strlen(value));
}

}  // extern "C"

extern "C" {
extern void* blox7_gameactivity_on_start_native;
extern void* blox7_gameactivity_on_resume_native;
extern void* blox7_gameactivity_on_surface_created_native;
extern void* blox7_gameactivity_on_surface_changed_native;
extern void* blox7_gameactivity_on_surface_redraw_needed_native;
extern void* blox7_gameactivity_on_trim_memory_native;
}  // extern "C"
