#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "runtime/memory_pressure.h"

namespace {

using blox7::runtime::DeliverTrimMemory;
using blox7::runtime::MemoryPressureLevel;
using blox7::runtime::MemoryPressureRecovered;
using blox7::runtime::MemoryPressureSample;
using blox7::runtime::MemoryPressureWatcher;
using blox7::runtime::MemoryTrim;
using blox7::runtime::MemoryTrimPolicy;
using blox7::runtime::ResolveRobloxTrimMemorySymbols;
using blox7::runtime::RobloxSymbolLookup;
using blox7::runtime::RobloxTrimMemorySymbols;

constexpr std::uint64_t kMebibyte = 1024U * 1024U;

int g_failed;

void Expect(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAILED: %s\n", what);
    g_failed = 1;
  }
}

MemoryPressureSample Sample(std::uint64_t total_mb, std::uint64_t free_mb, bool low_memory = false,
                            bool high_commit = false, bool maximum_commit = false) {
  MemoryPressureSample sample;
  sample.total_ram_bytes = total_mb * kMebibyte;
  sample.available_ram_bytes = free_mb * kMebibyte;
  sample.low_memory = low_memory;
  sample.high_commit = high_commit;
  sample.maximum_commit = maximum_commit;
  return sample;
}

void TestLevels() {
  Expect(MemoryPressureLevel(Sample(3959, 600)) == 0, "4 GB with 600 MB free is no pressure");
  Expect(MemoryPressureLevel(Sample(3959, 500)) == 5, "4 GB with 500 MB free is moderate");
  Expect(MemoryPressureLevel(Sample(3959, 250)) == 10, "4 GB with 250 MB free is low");
  Expect(MemoryPressureLevel(Sample(3959, 900, true)) == 15, "windows' low memory condition is critical");
  Expect(MemoryPressureLevel(Sample(3959, 900, false, true)) == 10, "high commit is low");
  Expect(MemoryPressureLevel(Sample(3959, 900, false, false, true)) == 15, "maximum commit is critical");
  Expect(MemoryPressureLevel(Sample(8192, 1100)) == 0, "8 GB with 1100 MB free is no pressure");
  Expect(MemoryPressureLevel(Sample(8192, 900)) == 5, "8 GB with 900 MB free is moderate");
  Expect(MemoryPressureLevel(Sample(8192, 400)) == 10, "8 GB with 400 MB free is low");
  Expect(MemoryPressureLevel(Sample(65536, 3000)) == 0, "64 GB with 3 GB free is no pressure");
  Expect(MemoryPressureLevel(Sample(65536, 1500)) == 5, "64 GB with 1.5 GB free is moderate");
  Expect(MemoryPressureLevel(Sample(65536, 900)) == 10, "64 GB with 900 MB free is low");
  Expect(MemoryPressureRecovered(Sample(3959, 800)), "4 GB with 800 MB free has recovered");
  Expect(!MemoryPressureRecovered(Sample(3959, 700)), "4 GB with 700 MB free has not recovered");
  Expect(!MemoryPressureRecovered(Sample(3959, 900, false, true)), "high commit has not recovered");
  Expect(MemoryPressureRecovered(Sample(65536, 3100)), "64 GB with 3.1 GB free has recovered");
}

void TestPolicy() {
  MemoryTrimPolicy policy;
  std::uint64_t now = 5000;
  const auto poll = [&](const MemoryPressureSample& sample) { return policy.Next(sample, now += 1000); };
  Expect(poll(Sample(3959, 500)) == 0, "the first moderate poll waits for a second one");
  Expect(poll(Sample(3959, 500)) == 5, "two moderate polls in a row send 5");
  Expect(poll(Sample(3959, 500)) == 0, "moderate is sent once");
  Expect(poll(Sample(3959, 200)) == 0, "the first low poll after moderate waits");
  Expect(poll(Sample(3959, 200)) == 10, "two low polls in a row send 10");
  Expect(poll(Sample(3959, 200, true)) == 15, "critical is sent at once");
  Expect(poll(Sample(3959, 200, true)) == 0, "critical is sent once");
  Expect(poll(Sample(3959, 200)) == 0, "low after critical is not sent");
  for (int i = 0; i < 30; ++i) Expect(poll(Sample(3959, 1000)) == 0, "recovering sends nothing");
  Expect(poll(Sample(3959, 200)) == 0, "30 polls of recovery are not enough to forget critical");
  Expect(poll(Sample(3959, 200)) == 0, "low still does not come back after a short recovery");
  for (int i = 0; i < 31; ++i) Expect(poll(Sample(3959, 1000)) == 0, "recovering sends nothing");
  Expect(poll(Sample(3959, 500)) == 0, "after 30 s of recovery the first moderate poll waits");
  Expect(poll(Sample(3959, 500)) == 5, "after 30 s of recovery moderate is sent again");
  MemoryTrimPolicy flicker;
  now = 5000;
  const auto flick = [&](const MemoryPressureSample& sample) { return flicker.Next(sample, now += 1000); };
  Expect(flick(Sample(3959, 200)) == 0, "a single low poll waits");
  Expect(flick(Sample(3959, 600)) == 0, "pressure that goes away right away sends nothing");
  Expect(flick(Sample(3959, 200)) == 0, "low needs two polls in a row");
  Expect(flick(Sample(3959, 500)) == 5, "low then moderate sends the lower of the two");
}

struct Calls {
  int low_memory = 0;
  int render_view = 0;
  int mode = -1;
  int level = -1;
} g_calls;

void FakeOnLowMemory(JNIEnv*, jclass) { ++g_calls.low_memory; }

void FakeOnLowMemoryForRenderView(JNIEnv*, jclass, jint mode, jint level) {
  ++g_calls.render_view;
  g_calls.mode = mode;
  g_calls.level = level;
}

void* FakeLookup(void* context, const char* name) {
  if (context == nullptr) return nullptr;
  if (std::strcmp(name, "Java_com_roblox_engine_jni_NativeGLInterface_nativeAppBridgeV2OnLowMemory") == 0) {
    return reinterpret_cast<void*>(&FakeOnLowMemory);
  }
  if (std::strcmp(name, "Java_com_roblox_engine_jni_NativeGLInterface_nativeAppBridgeV2OnLowMemoryForRenderView") ==
      0) {
    return reinterpret_cast<void*>(&FakeOnLowMemoryForRenderView);
  }
  return nullptr;
}

void TestDelivery() {
  int present = 1;
  const RobloxTrimMemorySymbols symbols = ResolveRobloxTrimMemorySymbols(RobloxSymbolLookup(&FakeLookup, &present));
  Expect(symbols.on_low_memory == &FakeOnLowMemory, "OnLowMemory resolves");
  Expect(symbols.on_low_memory_for_render_view == &FakeOnLowMemoryForRenderView, "OnLowMemoryForRenderView resolves");
  auto* env = reinterpret_cast<JNIEnv*>(&present);
  auto* clazz = reinterpret_cast<jclass>(&present);
  MemoryTrim trim;
  trim.sample = Sample(3959, 40, true);
  trim.level = 15;
  DeliverTrimMemory(symbols, env, clazz, true, trim);
  Expect(g_calls.low_memory == 1 && g_calls.render_view == 1 && g_calls.mode == 0 && g_calls.level == 15,
         "critical in a game calls OnLowMemory, then OnLowMemoryForRenderView(0, 15)");
  trim.level = 10;
  DeliverTrimMemory(symbols, env, clazz, true, trim);
  Expect(g_calls.low_memory == 1 && g_calls.render_view == 2 && g_calls.mode == 0 && g_calls.level == 10,
         "low in a game only calls OnLowMemoryForRenderView(0, 10)");
  trim.level = 15;
  DeliverTrimMemory(symbols, env, clazz, false, trim);
  Expect(g_calls.low_memory == 1 && g_calls.render_view == 3 && g_calls.mode == 1 && g_calls.level == 15,
         "critical in the app only calls OnLowMemoryForRenderView(1, 15)");
  DeliverTrimMemory(symbols, nullptr, clazz, true, trim);
  Expect(g_calls.low_memory == 1 && g_calls.render_view == 3, "no JNIEnv calls nothing");
  const RobloxTrimMemorySymbols missing = ResolveRobloxTrimMemorySymbols(RobloxSymbolLookup(&FakeLookup, nullptr));
  Expect(missing.on_low_memory == nullptr && missing.on_low_memory_for_render_view == nullptr,
         "a build without the natives resolves nothing");
  DeliverTrimMemory(missing, env, clazz, true, trim);
  Expect(g_calls.low_memory == 1 && g_calls.render_view == 3, "missing natives are not called");
}

void TestWatcher() {
  MemoryPressureWatcher watcher;
  std::string error;
  Expect(watcher.Start(&error), "the watcher starts");
  Expect(!watcher.Start(&error), "the watcher does not start twice");
  usleep(1500 * 1000);
  watcher.Stop();
  watcher.Stop();
  Expect(watcher.Start(&error), "the watcher starts again after a stop");
}

int Live(std::size_t step_mb, std::size_t max_mb, bool touch) {
  MemoryPressureWatcher watcher;
  std::string error;
  if (!watcher.Start(&error)) {
    std::printf("FAILED: %s\n", error.c_str());
    return 1;
  }
  std::vector<void*> blocks;
  std::size_t held_mb = 0;
  int highest = 0, last = 0;
  bool in_order = true;
  while (held_mb < max_mb && highest < 15) {
    void* block = mmap(nullptr, step_mb * kMebibyte, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (block == MAP_FAILED) {
      std::printf("mmap stopped at %zu MB held\n", held_mb);
      break;
    }
    if (touch) std::memset(block, 0x5a, step_mb * kMebibyte);
    blocks.push_back(block);
    held_mb += step_mb;
    usleep(250 * 1000);
    MemoryTrim trim;
    while (watcher.Take(&trim)) {
      const MemoryPressureSample& s = trim.sample;
      std::printf("%5zu MB held: trim level %d, %llu/%llu MB free, commit %llu/%llu MB%s%s%s\n", held_mb, trim.level,
                  static_cast<unsigned long long>(s.available_ram_bytes / kMebibyte),
                  static_cast<unsigned long long>(s.total_ram_bytes / kMebibyte),
                  static_cast<unsigned long long>(s.commit_bytes / kMebibyte),
                  static_cast<unsigned long long>(s.commit_limit_bytes / kMebibyte), s.low_memory ? ", low memory" : "",
                  s.high_commit ? ", high commit" : "", s.maximum_commit ? ", maximum commit" : "");
      in_order = in_order && trim.level > last;
      last = trim.level;
      highest = std::max(highest, trim.level);
    }
  }
  for (void* block : blocks) munmap(block, step_mb * kMebibyte);
  watcher.Stop();
  std::printf("highest trim level %d with %zu MB held\n", highest, held_mb);
  if (!in_order) std::printf("FAILED: trim levels did not rise in order\n");
  if (highest != 15) std::printf("FAILED: never reached the critical level\n");
  return highest == 15 && in_order ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IONBF, 0);
  const bool touch = argc > 1 && std::strcmp(argv[1], "live") == 0;
  if (touch || (argc > 1 && std::strcmp(argv[1], "commit") == 0)) {
    return Live(argc > 2 ? std::strtoul(argv[2], nullptr, 10) : 64, argc > 3 ? std::strtoul(argv[3], nullptr, 10) : 7168,
                touch);
  }
  TestLevels();
  TestPolicy();
  TestDelivery();
  TestWatcher();
  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
