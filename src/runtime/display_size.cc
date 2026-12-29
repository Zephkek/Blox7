#include "runtime/display_size.h"

#include <algorithm>

extern "C" void* __w32_pe_open(const char* utf8_path);
extern "C" void* __w32_pe_symbol(void* module, const char* name);
extern "C" void* blox7_native_window();

namespace blox7 {
namespace runtime {
namespace {

constexpr DisplaySize kTypicalMonitorMillimeters{531, 299};

struct MonitorInfo {
  std::uint32_t size = sizeof(MonitorInfo);
  std::int32_t monitor[4] = {};
  std::int32_t work_area[4] = {};
  std::uint32_t flags = 0;
  char16_t device[32] = {};
};

template <typename Function>
Function LoadFunction(void* module, const char* name) {
  return module != nullptr
             ? reinterpret_cast<Function>(__w32_pe_symbol(module, name))
             : nullptr;
}

DisplaySize MonitorMillimeters(void* window) {
  using MonitorFromWindowFn =
      void*(__attribute__((ms_abi)) *)(void*, std::uint32_t);
  using GetMonitorInfoFn =
      std::int32_t(__attribute__((ms_abi)) *)(void*, MonitorInfo*);
  using CreateDcFn = void*(__attribute__((ms_abi)) *)(
      const char16_t*, const char16_t*, const char16_t*, const void*);
  using GetDeviceCapsFn =
      std::int32_t(__attribute__((ms_abi)) *)(void*, std::int32_t);
  using DeleteDcFn = std::int32_t(__attribute__((ms_abi)) *)(void*);
  static void* const user32 = __w32_pe_open("user32.dll");
  static void* const gdi32 = __w32_pe_open("gdi32.dll");
  static const auto monitor_from_window =
      LoadFunction<MonitorFromWindowFn>(user32, "MonitorFromWindow");
  static const auto get_monitor_info =
      LoadFunction<GetMonitorInfoFn>(user32, "GetMonitorInfoW");
  static const auto create_dc = LoadFunction<CreateDcFn>(gdi32, "CreateDCW");
  static const auto get_device_caps =
      LoadFunction<GetDeviceCapsFn>(gdi32, "GetDeviceCaps");
  static const auto delete_dc = LoadFunction<DeleteDcFn>(gdi32, "DeleteDC");
  if (monitor_from_window == nullptr || get_monitor_info == nullptr ||
      create_dc == nullptr || get_device_caps == nullptr ||
      delete_dc == nullptr) {
    return {0, 0};
  }

  constexpr std::uint32_t kMonitorDefaultToPrimary = 1;
  constexpr std::int32_t kHorzSize = 4;
  constexpr std::int32_t kVertSize = 6;
  MonitorInfo info;
  if (get_monitor_info(monitor_from_window(window, kMonitorDefaultToPrimary),
                       &info) == 0) {
    return {0, 0};
  }
  void* dc = create_dc(info.device, nullptr, nullptr, nullptr);
  if (dc == nullptr) {
    return {0, 0};
  }
  const DisplaySize millimeters{get_device_caps(dc, kHorzSize),
                                get_device_caps(dc, kVertSize)};
  delete_dc(dc);
  return millimeters;
}

}  // namespace

DisplaySize RealisticMillimeters(DisplaySize reported) {
  const auto [shorter, longer] =
      std::minmax({reported.width, reported.height});
  const bool only_aspect_ratio =
      longer == 160 && (shorter == 90 || shorter == 100);
  return shorter > 0 && !only_aspect_ratio ? reported
                                           : kTypicalMonitorMillimeters;
}

DisplaySize HostDisplayMillimeters() {
  return RealisticMillimeters(MonitorMillimeters(blox7_native_window()));
}

}  // namespace runtime
}  // namespace blox7
