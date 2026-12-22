#include "runtime/direct3d9_start.h"

#include <dlfcn.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <system_error>
#include <thread>

#include "runtime/d3d9_checks.h"
#include "runtime/d3d9_failure.h"
#include "runtime/texture_memory_policy.h"
#include "window/direct3d9_capture_feed.h"
#include "window/window.h"

extern "C" int __w32_win32_path(const char* path, char* out, size_t capacity);
extern "C" void __w32_crash_note(void (*note)(char* out, size_t capacity));
extern "C" bool blox7_window_holds_presents();

namespace blox7 {
namespace runtime {
namespace {

constexpr char kLibrary[] = "libb7d3d9.so";
constexpr std::uint32_t kLogLevel = 2;

const Blox7D3D9Backend* g_backend = nullptr;
std::atomic<bool> g_started{false};
std::atomic<bool> g_draining{false};

void Record(const char* kind, const char* reason, const char* detail) {
  RecordDirect3D9Failure(kind, reason, detail);
}

void End(const char* kind, const char* reason, const char* detail) {
  EndDirect3D9(kind, reason, detail);
}

void Log(const char* line) { std::fprintf(stderr, "%s\n", line); }

void Keep(void* out, const char* text) {
  static_cast<std::string*>(out)->assign(text);
}

constexpr Blox7D3D9Host kHost = {
    sizeof(Blox7D3D9Host),
    BLOX7_D3D9_VERSION,
    &window::Direct3D9Window,
    &blox7_window_holds_presents,
    &window::Direct3D9WindowClosing,
    &window::BeginDirect3D9Present,
    &window::EndDirect3D9Frame,
    &window::Direct3D9SwapInterval,
    &window::Direct3D9ModeChangedLately,
    &Record,
    &End,
    &Log,
    &window::OpenDirect3D9Capture,
    &window::Direct3D9CaptureIdle,
    &window::StepDirect3D9Capture,
    &window::StopDirect3D9Capture,
    &DetectHostMemoryBytes,
};

const Blox7D3D9Backend* OpenBackend(Direct3D9StartResult* result) {
  void* const library = dlopen(kLibrary, RTLD_NOW | RTLD_LOCAL);
  if (library == nullptr) {
    const char* const why = dlerror();
    result->kind = "bridge";
    result->reason = "this Blox7 has no Direct3D 9";
    result->log = std::string("  [d3d9] ") + (why != nullptr ? why : "") + '\n';
    return nullptr;
  }
  const auto entry = reinterpret_cast<decltype(&blox7_direct3d9_backend)>(
      dlsym(library, "blox7_direct3d9_backend"));
  const Blox7D3D9Backend* const backend =
      entry != nullptr ? entry(&kHost) : nullptr;
  if (backend == nullptr || backend->size != sizeof *backend ||
      backend->version != BLOX7_D3D9_VERSION) {
    result->kind = "bridge";
    result->reason = std::string(kLibrary) + " is from another Blox7 build";
    return nullptr;
  }
  return backend;
}

}  // namespace

const Blox7D3D9Host& Direct3D9Host() { return kHost; }

Direct3D9StartResult StartDirect3D9(const std::filesystem::path& failure_file,
                                    const std::string& gpu_choice,
                                    const std::string& refusal) {
  Direct3D9StartResult result;
  g_backend = OpenBackend(&result);
  if (g_backend == nullptr) return result;
  std::error_code ignored;
  if (failure_file.has_parent_path()) {
    std::filesystem::create_directories(failure_file.parent_path(), ignored);
  }
  char win32_record[4096] = "";
  if (__w32_win32_path(failure_file.c_str(), win32_record,
                       sizeof win32_record) != 0) {
    win32_record[0] = '\0';
  }
  Blox7D3D9Start start{};
  start.failure_path = win32_record[0] != '\0' ? win32_record : nullptr;
  start.log_level = kLogLevel;
  start.card_chosen =
      ParseDirect3D9GpuChoice(gpu_choice, &start.vendor, &start.device);
  const Blox7D3D9Started& started = *g_backend->start(&start);
  result.kind = started.kind;
  result.reason = started.reason;
  result.log = started.log;
  result.record = started.record;
  char gpu[16];
  std::snprintf(gpu, sizeof gpu, "%04x:%04x", started.vendor, started.device);
  if (started.vendor != 0) {
    SetDirect3D9FailureAdapter(gpu, Direct3D9DriverText(started.driver));
  }
  if (!result.kind.empty()) return result;
  const std::string missing = Direct3D9MissingFeature(started.features);
  if (!missing.empty()) {
    result.kind = "refused";
    result.reason = "the graphics card lacks " + missing;
    return result;
  }
  if (!refusal.empty()) {
    result.kind = "refused";
    result.reason = refusal;
    return result;
  }
  char line[512];
  std::snprintf(line, sizeof line,
                "  [d3d9] Direct3D 9 on %s (%s), driver %s %s, %llu MB video "
                "memory, adapter %u of %u\n",
                started.card, gpu, started.driver_name,
                Direct3D9DriverText(started.driver).c_str(),
                static_cast<unsigned long long>(started.video_memory >> 20),
                started.adapter + 1, started.adapter_count);
  result.log += line;
  result.ok = true;
  __w32_crash_note(g_backend->crash_note);
  g_started.store(true, std::memory_order_release);
  return result;
}

bool Direct3D9Started() { return g_started.load(std::memory_order_acquire); }

bool InstallDirect3D9(std::uintptr_t libroblox_base,
                      const std::filesystem::path& cache_root,
                      std::string* error) {
  if (!Direct3D9Started()) {
    *error = "the Direct3D 9 core did not start";
    return false;
  }
  return g_backend->install(libroblox_base, cache_root.c_str(), error, &Keep);
}

bool MergeDirect3D9ClientSettingsOverrides(const std::string& base_json,
                                           std::string* merged_json,
                                           std::uint32_t* pinned,
                                           std::uint32_t* replaced,
                                           std::string* error) {
  std::string text;
  const bool merged = g_backend->merge_client_settings(
      base_json.c_str(), pinned, replaced, &text, &Keep);
  *(merged ? merged_json : error) = text;
  return merged;
}

Direct3D9TextureMemory Direct3D9TexturesNow() {
  Direct3D9TextureMemory memory;
  if (Direct3D9Started()) {
    g_backend->texture_memory(&memory.card, &memory.streamed_mb);
  }
  return memory;
}

std::string Direct3D9FailureDetail() {
  std::string detail;
  if (Direct3D9Started()) g_backend->failure_detail(&detail, &Keep);
  return detail;
}

void StartDirect3D9LogDrain() {
  if (!Direct3D9Started() ||
      g_draining.exchange(true, std::memory_order_acq_rel)) {
    return;
  }
  std::thread([] {
    for (;;) {
      std::this_thread::sleep_for(std::chrono::milliseconds(500));
      DrainDirect3D9Log();
    }
  }).detach();
}

void DrainDirect3D9Log() {
  if (Direct3D9Started()) g_backend->drain_log();
}

void QuitDirect3D9() {
  if (Direct3D9Started()) g_backend->quit();
}

void TraceOpenGl(std::uintptr_t libroblox_base,
                 const std::filesystem::path& cache_root) {
  const char* const file = std::getenv("BLOX7_D3D9_TRACE");
  if (file == nullptr || *file == '\0') return;
  Direct3D9StartResult ignored;
  const Blox7D3D9Backend* const backend = OpenBackend(&ignored);
  if (backend != nullptr && backend->trace_opengl != nullptr) {
    backend->trace_opengl(libroblox_base, cache_root.c_str());
  }
}

}  // namespace runtime
}  // namespace blox7
