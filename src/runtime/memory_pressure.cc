#include "runtime/memory_pressure.h"

#include <time.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>

extern "C" void* __w32_pe_open(const char* utf8_path);
extern "C" void* __w32_pe_symbol(void* module, const char* name);

namespace blox7 {
namespace runtime {
namespace {

constexpr std::uint64_t kMebibyte = 1024U * 1024U;
constexpr std::uint64_t kRecoveryMilliseconds = 30000;
constexpr std::uint64_t kCommitReserve = 256 * kMebibyte;
constexpr std::uint32_t kPollMilliseconds = 1000;
constexpr std::uint32_t kWaitObject0 = 0;
constexpr std::uint32_t kWaitFailed = 0xffffffffU;
constexpr std::uint32_t kSynchronize = 0x00100000U;
constexpr std::uint32_t kEventQueryState = 0x0001U;
constexpr std::uint32_t kObjectCaseInsensitive = 0x40U;
constexpr std::size_t kWatcherStackBytes = 256U * 1024U;

constexpr char kOnLowMemorySymbol[] =
    "Java_com_roblox_engine_jni_NativeGLInterface_"
    "nativeAppBridgeV2OnLowMemory";
constexpr char kOnLowMemoryForRenderViewSymbol[] =
    "Java_com_roblox_engine_jni_NativeGLInterface_"
    "nativeAppBridgeV2OnLowMemoryForRenderView";
constexpr const char16_t* kConditionNames[] = {
    u"\\KernelObjects\\LowMemoryCondition",
    u"\\KernelObjects\\HighCommitCondition",
    u"\\KernelObjects\\MaximumCommitCondition",
};

struct MemoryStatusEx {
  std::uint32_t length;
  std::uint32_t load;
  std::uint64_t total_phys;
  std::uint64_t avail_phys;
  std::uint64_t total_page_file;
  std::uint64_t avail_page_file;
  std::uint64_t total_virtual;
  std::uint64_t avail_virtual;
  std::uint64_t avail_extended_virtual;
};
static_assert(sizeof(MemoryStatusEx) == 64);

struct UnicodeString {
  std::uint16_t length;
  std::uint16_t maximum_length;
  const char16_t* buffer;
};
static_assert(sizeof(UnicodeString) == 16);

struct ObjectAttributes {
  std::uint32_t length;
  void* root_directory;
  UnicodeString* object_name;
  std::uint32_t attributes;
  void* security_descriptor;
  void* security_quality_of_service;
};
static_assert(sizeof(ObjectAttributes) == 48);

using GlobalMemoryStatusExFn = int(__attribute__((ms_abi)) *)(MemoryStatusEx*);
using CreateEventWFn = void*(__attribute__((ms_abi)) *)(void*, int, int,
                                                        const char16_t*);
using HandleFn = int(__attribute__((ms_abi)) *)(void*);
using WaitForSingleObjectFn =
    std::uint32_t(__attribute__((ms_abi)) *)(void*, std::uint32_t);
using WaitForMultipleObjectsFn = std::uint32_t(__attribute__((ms_abi)) *)(
    std::uint32_t, void* const*, int, std::uint32_t);
using NtOpenEventFn = std::int32_t(__attribute__((ms_abi)) *)(
    void**, std::uint32_t, ObjectAttributes*);

struct WindowsMemoryApi {
  GlobalMemoryStatusExFn global_memory_status;
  CreateEventWFn create_event;
  HandleFn set_event;
  HandleFn close_handle;
  WaitForSingleObjectFn wait_one;
  WaitForMultipleObjectsFn wait_many;
  NtOpenEventFn open_event;
};

WindowsMemoryApi g_api{};

template <typename Function>
bool LoadFunction(void* module, const char* name, Function* function) {
  *function = module != nullptr
                  ? reinterpret_cast<Function>(__w32_pe_symbol(module, name))
                  : nullptr;
  return *function != nullptr;
}

bool LoadWindowsMemoryApi() {
  void* kernel32 = __w32_pe_open("kernel32.dll");
  void* ntdll = __w32_pe_open("ntdll.dll");
  return LoadFunction(kernel32, "GlobalMemoryStatusEx",
                      &g_api.global_memory_status) &&
         LoadFunction(kernel32, "CreateEventW", &g_api.create_event) &&
         LoadFunction(kernel32, "SetEvent", &g_api.set_event) &&
         LoadFunction(kernel32, "CloseHandle", &g_api.close_handle) &&
         LoadFunction(kernel32, "WaitForSingleObject", &g_api.wait_one) &&
         LoadFunction(kernel32, "WaitForMultipleObjects", &g_api.wait_many) &&
         LoadFunction(ntdll, "NtOpenEvent", &g_api.open_event);
}

void* OpenCondition(const char16_t* name) {
  std::size_t units = 0;
  while (name[units] != u'\0') {
    ++units;
  }
  UnicodeString object_name{static_cast<std::uint16_t>(units * 2),
                            static_cast<std::uint16_t>(units * 2 + 2), name};
  ObjectAttributes attributes{sizeof(ObjectAttributes), nullptr,
                              &object_name, kObjectCaseInsensitive,
                              nullptr, nullptr};
  void* handle = nullptr;
  if (g_api.open_event(&handle, kSynchronize | kEventQueryState,
                       &attributes) < 0) {
    return nullptr;
  }
  return handle;
}

bool ReadSample(void* const* conditions, MemoryPressureSample* sample) {
  MemoryStatusEx status{};
  status.length = sizeof(status);
  if (g_api.global_memory_status(&status) == 0) {
    return false;
  }
  sample->total_ram_bytes = status.total_phys;
  sample->available_ram_bytes = status.avail_phys;
  sample->commit_limit_bytes = status.total_page_file;
  sample->commit_bytes = status.total_page_file - status.avail_page_file;
  const bool used_up = status.avail_page_file < kCommitReserve;
  const bool without_event[] = {false, used_up, used_up};
  bool* const flags[] = {&sample->low_memory, &sample->high_commit,
                         &sample->maximum_commit};
  for (std::size_t i = 0; i < 3; ++i) {
    *flags[i] = conditions[i] != nullptr
                    ? g_api.wait_one(conditions[i], 0) == kWaitObject0
                    : without_event[i];
  }
  return true;
}

std::uint64_t ModerateLine(std::uint64_t total) {
  return std::clamp<std::uint64_t>(total / 8, 512 * kMebibyte,
                                   2048 * kMebibyte);
}

std::uint64_t LowLine(std::uint64_t total) {
  return std::clamp<std::uint64_t>(total / 16, 256 * kMebibyte,
                                   1024 * kMebibyte);
}

std::uint64_t MonotonicMilliseconds() {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return static_cast<std::uint64_t>(now.tv_sec) * 1000U +
         static_cast<std::uint64_t>(now.tv_nsec) / 1000000U;
}

}  // namespace

int MemoryPressureLevel(const MemoryPressureSample& sample) {
  if (sample.low_memory || sample.maximum_commit) {
    return kTrimMemoryRunningCritical;
  }
  if (sample.high_commit ||
      sample.available_ram_bytes < LowLine(sample.total_ram_bytes)) {
    return kTrimMemoryRunningLow;
  }
  if (sample.available_ram_bytes < ModerateLine(sample.total_ram_bytes)) {
    return kTrimMemoryRunningModerate;
  }
  return 0;
}

bool MemoryPressureRecovered(const MemoryPressureSample& sample) {
  return !sample.low_memory && !sample.high_commit && !sample.maximum_commit &&
         sample.available_ram_bytes >=
             ModerateLine(sample.total_ram_bytes) / 2 * 3;
}

int MemoryTrimPolicy::Next(const MemoryPressureSample& sample,
                           std::uint64_t now_ms) {
  const int level = MemoryPressureLevel(sample);
  if (!MemoryPressureRecovered(sample)) {
    recovering_ = false;
  } else if (!recovering_) {
    recovering_ = true;
    recovered_since_ms_ = now_ms;
  } else if (now_ms - recovered_since_ms_ >= kRecoveryMilliseconds) {
    sent_level_ = 0;
  }
  const int confirmed = level == kTrimMemoryRunningCritical
                            ? level
                            : std::min(level, previous_level_);
  previous_level_ = level;
  if (confirmed <= sent_level_) {
    return 0;
  }
  sent_level_ = confirmed;
  return confirmed;
}

MemoryPressureWatcher::~MemoryPressureWatcher() { Stop(); }

bool MemoryPressureWatcher::Start(std::string* error) {
  if (running_) {
    if (error != nullptr) {
      *error = "memory pressure watcher is already running";
    }
    return false;
  }
  if (!LoadWindowsMemoryApi()) {
    if (error != nullptr) {
      *error = "memory pressure watcher cannot load the Windows functions";
    }
    return false;
  }
  stop_event_ = g_api.create_event(nullptr, 1, 0, nullptr);
  if (stop_event_ == nullptr) {
    if (error != nullptr) {
      *error = "memory pressure watcher cannot create its stop event";
    }
    return false;
  }
  for (std::size_t i = 0; i < 3; ++i) {
    conditions_[i] = OpenCondition(kConditionNames[i]);
  }
  const int start_error = worker_.Start(&MemoryPressureWatcher::ThreadEntry,
                                        this, kWatcherStackBytes);
  if (start_error != 0) {
    CloseHandles();
    if (error != nullptr) {
      *error = std::string("cannot start memory pressure watcher: ") +
               std::strerror(start_error);
    }
    return false;
  }
  running_ = true;
  return true;
}

void MemoryPressureWatcher::Stop() {
  if (!running_) {
    return;
  }
  g_api.set_event(stop_event_);
  const OwnedPthreadWaitResult wait = worker_.WaitFor(-1, 10);
  if (!wait.joined()) {
    std::_Exit(EXIT_FAILURE);
  }
  CloseHandles();
  running_ = false;
}

bool MemoryPressureWatcher::Take(MemoryTrim* trim) {
  if (!pending_.load(std::memory_order_relaxed)) {
    return false;
  }
  std::lock_guard<std::mutex> lock(pending_lock_);
  *trim = pending_trim_;
  pending_.store(false, std::memory_order_relaxed);
  return true;
}

void* MemoryPressureWatcher::ThreadEntry(void* context) {
  static_cast<MemoryPressureWatcher*>(context)->Run();
  return nullptr;
}

void MemoryPressureWatcher::Run() {
  MemoryTrimPolicy policy;
  while (true) {
    void* waits[4] = {stop_event_};
    std::uint32_t count = 1;
    for (void* condition : conditions_) {
      if (condition != nullptr &&
          g_api.wait_one(condition, 0) != kWaitObject0) {
        waits[count++] = condition;
      }
    }
    const std::uint32_t woke =
        g_api.wait_many(count, waits, 0, kPollMilliseconds);
    if (woke == kWaitObject0 ||
        (woke == kWaitFailed &&
         g_api.wait_one(stop_event_, kPollMilliseconds) == kWaitObject0)) {
      return;
    }
    MemoryTrim trim;
    if (!ReadSample(conditions_, &trim.sample)) {
      continue;
    }
    trim.level = policy.Next(trim.sample, MonotonicMilliseconds());
    if (trim.level == 0) {
      continue;
    }
    std::lock_guard<std::mutex> lock(pending_lock_);
    pending_trim_ = trim;
    pending_.store(true, std::memory_order_relaxed);
  }
}

void MemoryPressureWatcher::CloseHandles() {
  for (void*& condition : conditions_) {
    if (condition != nullptr) {
      g_api.close_handle(condition);
      condition = nullptr;
    }
  }
  if (stop_event_ != nullptr) {
    g_api.close_handle(stop_event_);
    stop_event_ = nullptr;
  }
}

RobloxTrimMemorySymbols ResolveRobloxTrimMemorySymbols(
    const RobloxSymbolLookup& lookup) {
  RobloxTrimMemorySymbols symbols;
  if (!lookup.valid()) {
    return symbols;
  }
  symbols.on_low_memory = reinterpret_cast<NativeAppBridgeV2OnLowMemoryFn>(
      lookup.Find(kOnLowMemorySymbol));
  symbols.on_low_memory_for_render_view =
      reinterpret_cast<NativeAppBridgeV2OnLowMemoryForRenderViewFn>(
          lookup.Find(kOnLowMemoryForRenderViewSymbol));
  return symbols;
}

void DeliverTrimMemory(const RobloxTrimMemorySymbols& symbols, JNIEnv* env,
                       jclass clazz, bool in_game, const MemoryTrim& trim) {
  if (env == nullptr || clazz == nullptr ||
      symbols.on_low_memory_for_render_view == nullptr) {
    return;
  }
  if (in_game && trim.level == kTrimMemoryRunningCritical &&
      symbols.on_low_memory != nullptr) {
    symbols.on_low_memory(env, clazz);
  }
  symbols.on_low_memory_for_render_view(env, clazz, in_game ? 0 : 1,
                                        trim.level);
  const MemoryPressureSample& sample = trim.sample;
  std::cout << "  [memory] trim level " << trim.level << " to the "
            << (in_game ? "game" : "app") << ": "
            << sample.available_ram_bytes / kMebibyte << "/"
            << sample.total_ram_bytes / kMebibyte << " MB free, commit "
            << sample.commit_bytes / kMebibyte << "/"
            << sample.commit_limit_bytes / kMebibyte << " MB"
            << (sample.low_memory ? ", low memory" : "")
            << (sample.high_commit ? ", high commit" : "")
            << (sample.maximum_commit ? ", maximum commit" : "") << '\n'
            << std::flush;
}

}  // namespace runtime
}  // namespace blox7
