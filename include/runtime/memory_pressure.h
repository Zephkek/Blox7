#ifndef BLOX7_RUNTIME_MEMORY_PRESSURE_H_
#define BLOX7_RUNTIME_MEMORY_PRESSURE_H_

#include <jni.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

#include "runtime/owned_pthread.h"
#include "runtime/roblox_capability_resolver.h"

namespace blox7 {
namespace runtime {

inline constexpr int kTrimMemoryRunningModerate = 5;
inline constexpr int kTrimMemoryRunningLow = 10;
inline constexpr int kTrimMemoryRunningCritical = 15;

struct MemoryPressureSample {
  std::uint64_t total_ram_bytes = 0;
  std::uint64_t available_ram_bytes = 0;
  std::uint64_t commit_bytes = 0;
  std::uint64_t commit_limit_bytes = 0;
  bool low_memory = false;
  bool high_commit = false;
  bool maximum_commit = false;
};

int MemoryPressureLevel(const MemoryPressureSample& sample);
bool MemoryPressureRecovered(const MemoryPressureSample& sample);

class MemoryTrimPolicy final {
 public:
  int Next(const MemoryPressureSample& sample, std::uint64_t now_ms);

 private:
  int previous_level_ = 0;
  int sent_level_ = 0;
  bool recovering_ = false;
  std::uint64_t recovered_since_ms_ = 0;
};

struct MemoryTrim {
  int level = 0;
  MemoryPressureSample sample;
};

class MemoryPressureWatcher final {
 public:
  MemoryPressureWatcher() = default;
  ~MemoryPressureWatcher();

  MemoryPressureWatcher(const MemoryPressureWatcher&) = delete;
  MemoryPressureWatcher& operator=(const MemoryPressureWatcher&) = delete;

  bool Start(std::string* error);
  void Stop();
  bool Take(MemoryTrim* trim);

 private:
  static void* ThreadEntry(void* context);
  void Run();
  void CloseHandles();

  void* stop_event_ = nullptr;
  void* conditions_[3] = {};
  std::atomic<bool> pending_{false};
  std::mutex pending_lock_;
  MemoryTrim pending_trim_;
  OwnedPthread worker_;
  bool running_ = false;
};

using NativeAppBridgeV2OnLowMemoryFn = void (*)(JNIEnv* env, jclass clazz);
using NativeAppBridgeV2OnLowMemoryForRenderViewFn =
    void (*)(JNIEnv* env, jclass clazz, jint mode, jint level);

struct RobloxTrimMemorySymbols {
  NativeAppBridgeV2OnLowMemoryFn on_low_memory = nullptr;
  NativeAppBridgeV2OnLowMemoryForRenderViewFn on_low_memory_for_render_view =
      nullptr;
};

RobloxTrimMemorySymbols ResolveRobloxTrimMemorySymbols(
    const RobloxSymbolLookup& lookup);

void DeliverTrimMemory(const RobloxTrimMemorySymbols& symbols, JNIEnv* env,
                       jclass clazz, bool in_game, const MemoryTrim& trim);

}  // namespace runtime
}  // namespace blox7

#endif  // BLOX7_RUNTIME_MEMORY_PRESSURE_H_
