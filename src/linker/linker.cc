#include "linker/linker.h"

#include "compat/bionic_dns_runtime.h"
#include "compat/bionic_abi_exports.h"
#include "libc_shim/libc_shim.h"

#include <dlfcn.h>
#include <elf.h>
#include <link.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <list>
#include <mutex>
#include <string_view>
#include <unordered_map>

#include <mcpelauncher/linker.h>

namespace linker::libdl {
std::unordered_map<std::string, void*> get_dl_symbols();
}  // namespace linker::libdl

namespace linker {

namespace {

std::unordered_map<std::string, LibraryHandle> g_symbol_table;

std::unordered_map<std::string, SymbolMap> g_synthetic_symbols;
std::unordered_map<std::string, LibraryHandle> g_synthetic_libraries;

SymbolMap g_legacy_bionic_symbols;

std::list<std::string> g_persistent_names;
std::mutex g_registry_mutex;
AndroidLibraryLoadObserver g_library_load_observer = nullptr;
void* g_library_load_observer_context = nullptr;

struct ProgramHeaderCapture {
  uintptr_t expected_base = 0;
  const ElfW(Phdr)* phdr = nullptr;
  size_t phnum = 0;
  bool found = false;
};

int CaptureProgramHeaders(dl_phdr_info* info, size_t, void* data) {
  auto* capture = static_cast<ProgramHeaderCapture*>(data);
  if (info == nullptr || capture == nullptr ||
      static_cast<uintptr_t>(info->dlpi_addr) != capture->expected_base) {
    return 0;
  }
  capture->phdr = info->dlpi_phdr;
  capture->phnum = info->dlpi_phnum;
  capture->found = true;
  return 1;
}

bool HasPrefix(std::string_view value, std::string_view prefix) {
  return value.size() >= prefix.size() &&
         value.compare(0, prefix.size(), prefix) == 0;
}

bool LinkerTraceEnabled() {
  static const bool enabled = std::getenv("BLOX7_TRACE_LINKER") != nullptr;
  return enabled;
}

void* BionicDlopenBoundary(const char* filename, int flags) {
  void* handle = ::linker::dlopen(filename, flags);
  if (__builtin_expect(LinkerTraceEnabled(), 0) && filename != nullptr &&
      std::strstr(filename, "vulkan") != nullptr) {
    std::cerr << "  [bionic-libdl] dlopen(" << filename << ") -> " << handle
              << '\n';
  }
  return handle;
}

void* BionicDlsymBoundary(void* handle, const char* symbol) {
  if (symbol != nullptr && IsBlockedRobloxCrashReportNativeSymbol(symbol)) {
    return nullptr;
  }
  void* address = ::linker::dlsym(handle, symbol);
  if (__builtin_expect(LinkerTraceEnabled(), 0) && symbol != nullptr &&
      std::strncmp(symbol, "vk", 2) == 0) {
    std::cerr << "  [bionic-libdl] dlsym(" << symbol << ") -> " << address
              << '\n';
  }
  return address;
}

int BionicDlcloseBoundary(void* handle) {
  return ::linker::dlclose(handle);
}

char* BionicDlerrorBoundary() { return ::linker::dlerror(); }

bool IsBionicLibcOnlySymbol(std::string_view symbol) {
  return symbol == "__readlink_chk" || HasPrefix(symbol, "pthread_");
}

bool MayExposeLegacySymbol(std::string_view soname,
                           std::string_view symbol) {
  return soname == "libc.so" || !IsBionicLibcOnlySymbol(symbol);
}

SymbolMap LegacyExportsForSyntheticLibrary(const std::string& soname,
                                           const SymbolMap& legacy_exports) {
  SymbolMap filtered;
  filtered.reserve(legacy_exports.size());
  for (const auto& [name, address] : legacy_exports) {
    if (MayExposeLegacySymbol(soname, name)) {
      filtered.emplace(name, address);
    }
  }
  return filtered;
}

void RemoveHandleFromRegistry(LibraryHandle handle) {
  for (auto it = g_symbol_table.begin(); it != g_symbol_table.end();) {
    if (it->second == handle) {
      it = g_symbol_table.erase(it);
    } else {
      ++it;
    }
  }
  for (auto it = g_synthetic_libraries.begin();
       it != g_synthetic_libraries.end();) {
    if (it->second == handle) {
      it = g_synthetic_libraries.erase(it);
    } else {
      ++it;
    }
  }
}

// libc already is bionic on windows, so the glibc translators stay out
bool WindowsPortDropsOverride(std::string_view name) {
  static constexpr std::string_view kKept[] = {
      "open",    "__open_2", "fopen",    "access",   "stat",    "lstat",          "statvfs",
      "statfs",  "mkdir",    "opendir",  "rename",   "unlink",  "rmdir",          "realpath",
      "readlink", "__readlink_chk", "dlopen", "dlsym", "dlclose", "dlerror", "dladdr",
      "dl_iterate_phdr", "android_dlopen_ext",
      "pthread_create", "pthread_setschedparam", "sched_setscheduler", "abort", "__stack_chk_fail",
      "getaddrinfo", "freeaddrinfo", "gethostbyname", "mprotect", "__system_property_get",
  };
  for (std::string_view kept : kKept) {
    if (name == kept) return false;
  }
  static void* const libc = ::dlopen("libc.so", RTLD_NOW);
  return ::dlsym(libc, std::string(name).c_str()) != nullptr;
}

}  // namespace

void RegisterSymbol(const std::string& name, void* addr) {
  if (WindowsPortDropsOverride(name)) return;
  std::lock_guard<std::mutex> lock(g_registry_mutex);
  g_legacy_bionic_symbols[name] = addr;
}

const SymbolMap& GetBionicSymbols() {
  return g_legacy_bionic_symbols;
}

void* BionicDlIteratePhdrAddress() {
  using Callback = int (*)(dl_phdr_info*, size_t, void*);
  using Function = int (*)(Callback, void*);
  return reinterpret_cast<void*>(
      static_cast<Function>(&::linker::dl_iterate_phdr));
}

ProgramHeaderValidation ValidateBionicProgramHeaders(LibraryHandle handle) {
  if (handle == nullptr) {
    return {false, "null Android library handle"};
  }
  const uintptr_t base = ::linker::get_library_base(handle);
  if (base == 0) {
    return {false, "Bionic linker returned a zero load base"};
  }
  const auto* elf_header = reinterpret_cast<const ElfW(Ehdr)*>(base);
  if (std::memcmp(elf_header->e_ident, ELFMAG, SELFMAG) != 0 ||
      elf_header->e_phoff == 0 || elf_header->e_phnum == 0) {
    return {false, "loaded Android ELF has invalid program headers"};
  }

  ProgramHeaderCapture capture;
  capture.expected_base = base;
  ::linker::dl_iterate_phdr(&CaptureProgramHeaders, &capture);
  if (!capture.found) {
    return {false, "Bionic dl_iterate_phdr cannot see the loaded Android ELF"};
  }
  const auto* expected_phdr =
      reinterpret_cast<const ElfW(Phdr)*>(base + elf_header->e_phoff);
  if (capture.phdr != expected_phdr || capture.phnum != elf_header->e_phnum) {
    return {false, "Bionic dl_iterate_phdr returned inconsistent ELF metadata"};
  }
  bool has_unwind_header = false;
  for (size_t index = 0; index < capture.phnum; ++index) {
    if (capture.phdr[index].p_type == PT_GNU_EH_FRAME) {
      has_unwind_header = true;
      break;
    }
  }
  if (!has_unwind_header) {
    return {false, "loaded Android ELF has no PT_GNU_EH_FRAME"};
  }
  return {true, {}};
}

std::uintptr_t FindLoadedAndroidLibraryBase(
    const std::string& logical_name) {
  std::lock_guard<std::mutex> lock(g_registry_mutex);
  const auto loaded = g_symbol_table.find(logical_name);
  if (loaded == g_symbol_table.end() || loaded->second == nullptr) {
    return 0;
  }
  return static_cast<std::uintptr_t>(
      ::linker::get_library_base(loaded->second));
}

void RegisterSyntheticSymbol(const std::string& soname,
                             const std::string& name, void* address) {
  if (WindowsPortDropsOverride(name)) return;
  LibraryHandle loaded_handle = nullptr;
  {
    std::lock_guard<std::mutex> lock(g_registry_mutex);
    g_synthetic_symbols[soname][name] = address;
    auto loaded = g_synthetic_libraries.find(soname);
    if (loaded != g_synthetic_libraries.end()) {
      loaded_handle = loaded->second;
    }
  }

  if (loaded_handle != nullptr) {
    ::linker::relocate(loaded_handle, SymbolMap{{name, address}});
  }
}

void RegisterBionicHostLibcRuntimeForLibc() {
  RegisterSyntheticSymbol("libc.so", "getaddrinfo",
                          reinterpret_cast<void*>(blox7_bionic_getaddrinfo));
  RegisterSyntheticSymbol(
      "libc.so", "freeaddrinfo",
      reinterpret_cast<void*>(blox7_bionic_freeaddrinfo));
  RegisterSyntheticSymbol(
      "libc.so", "gethostbyname",
      reinterpret_cast<void*>(blox7_bionic_gethostbyname));
  RegisterSymbol("getaddrinfo",
                 reinterpret_cast<void*>(blox7_bionic_getaddrinfo));
  RegisterSymbol("freeaddrinfo",
                 reinterpret_cast<void*>(blox7_bionic_freeaddrinfo));
  RegisterSymbol("gethostbyname",
                 reinterpret_cast<void*>(blox7_bionic_gethostbyname));
  RegisterSyntheticSymbol("libc.so", "__readlink_chk",
                          reinterpret_cast<void*>(blox7___readlink_chk));
}

void RegisterBionicDynamicLoaderForLibdl() {
  for (const auto& [name, address] : libdl::get_dl_symbols()) {
    RegisterSyntheticSymbol("libdl.so", name, address);
  }
  RegisterSyntheticSymbol("libdl.so", "dlopen",
                          reinterpret_cast<void*>(BionicDlopenBoundary));
  RegisterSymbol("dlopen", reinterpret_cast<void*>(BionicDlopenBoundary));
  RegisterSyntheticSymbol("libdl.so", "dlsym",
                          reinterpret_cast<void*>(BionicDlsymBoundary));
  RegisterSymbol("dlsym", reinterpret_cast<void*>(BionicDlsymBoundary));
  RegisterSyntheticSymbol("libdl.so", "dlclose",
                          reinterpret_cast<void*>(BionicDlcloseBoundary));
  RegisterSymbol("dlclose", reinterpret_cast<void*>(BionicDlcloseBoundary));
  RegisterSyntheticSymbol("libdl.so", "dlerror",
                          reinterpret_cast<void*>(BionicDlerrorBoundary));
  RegisterSymbol("dlerror", reinterpret_cast<void*>(BionicDlerrorBoundary));
}

LibraryHandle AddSyntheticLibrary(const std::string& soname,
                                  const SymbolMap& exports) {
  LibraryHandle existing_handle = nullptr;
  SymbolMap owned_exports;
  {
    std::lock_guard<std::mutex> lock(g_registry_mutex);
    auto& registered_exports = g_synthetic_symbols[soname];
    for (const auto& [name, address] : exports) {
      registered_exports[name] = address;
    }
    owned_exports = registered_exports;
    auto existing = g_synthetic_libraries.find(soname);
    if (existing != g_synthetic_libraries.end()) {
      existing_handle = existing->second;
    }
  }

  if (existing_handle != nullptr) {
    if (!exports.empty()) {
      ::linker::relocate(existing_handle, exports);
    }
    return existing_handle;
  }

  const char* persistent_soname = nullptr;
  {
    std::lock_guard<std::mutex> lock(g_registry_mutex);
    g_persistent_names.push_back(soname);
    persistent_soname = g_persistent_names.back().c_str();
  }
  LibraryHandle handle =
      ::linker::load_library(persistent_soname, owned_exports);
  if (!handle) {
    std::cerr << "  [bionic-linker] failed to register synthetic library '"
              << soname << "': " << ::linker::dlerror() << '\n';
    return nullptr;
  }

  {
    std::lock_guard<std::mutex> lock(g_registry_mutex);
    g_synthetic_libraries[soname] = handle;
    g_symbol_table[soname] = handle;
  }
  std::cout << "  [linker] Registered synthetic library '" << soname
            << "' with " << owned_exports.size() << " export(s)\n";
  return handle;
}

void UpdateAndroidLibraryPath(const std::string& search_path) {
  if (!search_path.empty()) {
    ::linker::update_LD_LIBRARY_PATH(search_path.c_str());
  }
}

bool SetAndroidLibraryLoadObserver(AndroidLibraryLoadObserver observer,
                                   void* context) {
  if (observer == nullptr || context == nullptr) {
    return false;
  }
  std::lock_guard<std::mutex> lock(g_registry_mutex);
  if (g_library_load_observer != nullptr) {
    return false;
  }
  g_library_load_observer = observer;
  g_library_load_observer_context = context;
  return true;
}

void ClearAndroidLibraryLoadObserver(void* context) {
  std::lock_guard<std::mutex> lock(g_registry_mutex);
  if (context == nullptr || context != g_library_load_observer_context) {
    return;
  }
  g_library_load_observer = nullptr;
  g_library_load_observer_context = nullptr;
}

LibraryHandle OpenAndroidLibrary(const std::string& real_path,
                                 const std::string& logical_name) {
  const std::size_t separator = real_path.find_last_of('/');
  if (separator != std::string::npos) {
    UpdateAndroidLibraryPath(separator == 0 ? "/"
                                             : real_path.substr(0, separator));
  }

  LibraryHandle handle = ::linker::dlopen(real_path.c_str(), RTLD_NOW);
  if (!handle) {
    std::cerr << "  [bionic-linker] failed to load '" << real_path
              << "': " << ::linker::dlerror() << '\n';
    return nullptr;
  }

  const std::string& registry_name =
      logical_name.empty() ? real_path : logical_name;
  AndroidLibraryLoadObserver observer = nullptr;
  void* observer_context = nullptr;
  {
    std::lock_guard<std::mutex> lock(g_registry_mutex);
    g_symbol_table[registry_name] = handle;
    observer = g_library_load_observer;
    observer_context = g_library_load_observer_context;
  }

  std::uintptr_t image_base = 0;
  image_base = static_cast<std::uintptr_t>(::linker::get_library_base(handle));
  if (observer != nullptr &&
      !observer(observer_context, registry_name, image_base)) {
    {
      std::lock_guard<std::mutex> lock(g_registry_mutex);
      RemoveHandleFromRegistry(handle);
    }
    ::linker::dlclose(handle);
    std::cerr << "  [linker] Android image observer rejected '" << real_path
              << "'\n";
    return nullptr;
  }
  std::cout << "  [linker] Loaded '" << real_path
            << "' as '" << registry_name << "'\n";
  return handle;
}

LibraryHandle LoadLibrary(const std::string& real_path,
                          const std::string& host_alias) {
  if (host_alias == "libroblox") {
    return OpenAndroidLibrary(real_path, host_alias);
  }

  if (real_path == "libc.so") {
    RegisterBionicHostLibcRuntimeForLibc();
  }

  SymbolMap legacy_exports;
  {
    std::lock_guard<std::mutex> lock(g_registry_mutex);
    legacy_exports =
        LegacyExportsForSyntheticLibrary(real_path, g_legacy_bionic_symbols);
    auto specific = g_synthetic_symbols.find(real_path);
    if (specific != g_synthetic_symbols.end()) {
      for (const auto& [name, address] : specific->second) {
        legacy_exports[name] = address;
      }
    }
  }
  LibraryHandle handle = AddSyntheticLibrary(real_path, legacy_exports);
  if (handle != nullptr && host_alias != real_path) {
    std::lock_guard<std::mutex> lock(g_registry_mutex);
    g_symbol_table[host_alias] = handle;
  }
  return handle;
}

bool IsBlockedRobloxCrashReportNativeSymbol(
    std::string_view symbol_name) noexcept {
  constexpr std::string_view kPrefix =
      "Java_com_roblox_engine_jni_NativeSettingsInterface_";
  constexpr std::string_view kBlockedMethods[] = {
      "nativeInitCrashpad",
      "nativeInitAppCrashpadReporter",
      "nativeRunCrashpadHandler",
  };
  if (symbol_name.size() <= kPrefix.size() ||
      symbol_name.substr(0, kPrefix.size()) != kPrefix) {
    return false;
  }
  const std::string_view method = symbol_name.substr(kPrefix.size());
  for (const std::string_view blocked : kBlockedMethods) {
    if (method == blocked || (method.size() > blocked.size() &&
                              method.substr(0, blocked.size()) == blocked &&
                              method.substr(blocked.size(), 2) == "__")) {
      return true;
    }
  }
  return false;
}

void* FindSymbol(LibraryHandle handle, const std::string& symbol_name) {
  if (!handle || IsBlockedRobloxCrashReportNativeSymbol(symbol_name)) {
    return nullptr;
  }
  return ::linker::dlsym(handle, symbol_name.c_str());
}

void* ResolveSymbol(LibraryHandle handle, const std::string& symbol_name) {
  if (!handle || IsBlockedRobloxCrashReportNativeSymbol(symbol_name)) {
    return nullptr;
  }
  void* sym = FindSymbol(handle, symbol_name);
  if (!sym) {
    char* err = ::linker::dlerror();
    std::cerr << "  [linker] symbol '" << symbol_name << "' not found. dlerror: "
              << (err ? err : "unknown error") << '\n';
  }
  return sym;
}

}  // namespace linker
