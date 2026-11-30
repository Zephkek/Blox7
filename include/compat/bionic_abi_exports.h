#ifndef BLOX7_COMPAT_BIONIC_ABI_EXPORTS_H_
#define BLOX7_COMPAT_BIONIC_ABI_EXPORTS_H_

#include <dlfcn.h>
#include <link.h>
#include <pthread.h>
#include <sys/types.h>
#include <time.h>

#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>

extern volatile uintptr_t g_blox7_abort_libroblox_base;

extern "C" {
int blox7_system_property_get(const char* name, char* value);
}

namespace blox7::compat {

void SetLegacyBionicDiagnosticsEnabled(bool enabled);

}  // namespace blox7::compat

struct Blox7BionicPthreadAttr {
  std::uint32_t flags;
  void* stack_base;
  std::size_t stack_size;
  std::size_t guard_size;
  std::int32_t sched_policy;
  std::int32_t sched_priority;
  char reserved[16];
};
static_assert(sizeof(Blox7BionicPthreadAttr) == 56);

inline constexpr std::uint32_t kBlox7BionicAttrFlagDetached = 0x1;

extern "C" {

void blox7_set_current_jni_env(void* env);
void* blox7_get_current_jni_env();

[[noreturn]] void blox7_abort();

extern void* blox7_gameactivity_on_start_native;
extern void* blox7_gameactivity_on_resume_native;
extern void* blox7_gameactivity_on_surface_created_native;
extern void* blox7_gameactivity_on_surface_changed_native;
extern void* blox7_gameactivity_on_surface_redraw_needed_native;

}  // extern "C"

#endif  // BLOX7_COMPAT_BIONIC_ABI_EXPORTS_H_
