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
void blox7_import_trace_once(const char* what, const char* question, const char* answer,
                                const void* caller);
unsigned long blox7_traced_getauxval(unsigned long type);
long blox7_traced_sysconf(int name);
void blox7_set_traced_dl_iterate_phdr(void* real);
int blox7_traced_dl_iterate_phdr(int (*callback)(dl_phdr_info*, size_t, void*), void* data);
int blox7_traced_dladdr(const void* address, Dl_info* info);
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
int __system_property_get(const char* name, char* value);

void* __memcpy_chk(void* dst, const void* src, size_t count, size_t dst_len);
char* __strcpy_chk(char* dst, const char* src, size_t dst_len);
int __vsprintf_chk(char* dst, int flags, size_t dst_len, const char* format,
                   va_list args);
int __vsnprintf_chk(char* dst, size_t count, int flags, size_t dst_len,
                    const char* format, va_list args);
ssize_t __read_chk(int fd, void* buf, size_t count, size_t buf_len);

extern void* blox7_gameactivity_on_start_native;
extern void* blox7_gameactivity_on_resume_native;
extern void* blox7_gameactivity_on_surface_created_native;
extern void* blox7_gameactivity_on_surface_changed_native;
extern void* blox7_gameactivity_on_surface_redraw_needed_native;

}  // extern "C"

#endif  // BLOX7_COMPAT_BIONIC_ABI_EXPORTS_H_
