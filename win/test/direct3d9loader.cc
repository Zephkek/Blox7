#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>

#include "direct3d9/card_caps.h"
#include "direct3d9/host.h"
#include "runtime/d3d9_failure.h"
#include "runtime/direct3d9_start.h"

#ifdef STAND_IN

namespace {

const Blox7D3D9Host* g_host = nullptr;
std::string g_path;
std::string g_said;

bool Is(const char* what) {
  const char* const now = std::getenv("STAND_IN");
  return now != nullptr && std::strcmp(now, what) == 0;
}

const Blox7D3D9Started* Start(const Blox7D3D9Start* start) {
  static Blox7D3D9Started started;
  g_path = start->failure_path != nullptr ? start->failure_path : "";
  g_said = std::to_string(start->card_chosen) + " " + std::to_string(start->vendor) + " " + std::to_string(start->device);
  started = Blox7D3D9Started{};
  started.kind = Is("refused") ? "refused" : "";
  started.reason = Is("refused") ? "no such card" : "";
  started.log = "  [d3d9] a line\n";
  started.record = "a line\nanother one\n";
  started.card = "A Card";
  started.driver_name = "card.sys";
  started.vendor = Is("no card") ? 0 : 0x1002;
  started.device = 0x71c5;
  const std::uint32_t driver[4] = {8, 593, 100, 0};
  std::memcpy(started.driver, driver, sizeof driver);
  started.adapter = 1;
  started.adapter_count = 2;
  started.features = Is("old card") ? B9_FEATURE_REQUIRED & ~B9_FEATURE_SM3 : B9_FEATURE_REQUIRED;
  started.video_memory = 256ull << 20;
  return &started;
}

bool Install(std::uintptr_t libroblox, const char* cache_root, void* out, Blox7D3D9Text error) {
  if (libroblox == 0x1000 && std::strcmp(cache_root, "/cache") == 0) return true;
  error(out, "not this build");
  return false;
}

bool Merge(const char* json, std::uint32_t* pinned, std::uint32_t* replaced, void* out, Blox7D3D9Text text) {
  *pinned = 14;
  *replaced = 2;
  const bool good = json[0] == '{';
  text(out, good ? "{\"merged\":true}" : "not an object");
  return good;
}

void Memory(std::uint64_t* card, std::uint32_t* streamed_mb) {
  *card = 192ull << 20;
  *streamed_mb = g_host->memory() != 0 ? 124 : 0;
}

void Drain() { g_host->log("  [d3d9] drained"); }
void Quit() { setenv("STAND_IN_QUIT", "1", 1); }
void Detail(void* out, Blox7D3D9Text text) { text(out, (g_path + "|" + g_said).c_str()); }
void Note(char* out, std::size_t capacity) { std::snprintf(out, capacity, "note"); }
void Trace(std::uintptr_t, const char* cache_root) { setenv("STAND_IN_TRACED", cache_root, 1); }

}  // namespace

extern "C" __attribute__((visibility("default"))) int stand_in_direct3d9 = 1;

extern "C" __attribute__((visibility("default"))) const Blox7D3D9Backend* blox7_direct3d9_backend(const Blox7D3D9Host* host) {
  static Blox7D3D9Backend backend;
  g_host = host;
  backend = {sizeof backend, BLOX7_D3D9_VERSION, &Start, &Install, &Merge, &Memory, &Drain, &Quit, &Detail, &Note, &Trace};
  if (Is("newer")) ++backend.version;
  if (Is("larger")) backend.size += 8;
  return Is("nothing") || host->size != sizeof *host || host->version != BLOX7_D3D9_VERSION ? nullptr : &backend;
}

#else

namespace {

using blox7::runtime::Direct3D9StartResult;

int g_failures = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

const std::string kRecord = "/tmp/direct3d9loader/deep/d3d9-failure.txt";

Direct3D9StartResult As(const char* what, const char* gpu = "", const char* refusal = "") {
  setenv("STAND_IN", what, 1);
  return blox7::runtime::StartDirect3D9(kRecord, gpu, refusal);
}

std::string Written() {
  blox7::runtime::ConfigureDirect3D9Failure(kRecord, "");
  As("refused");
  blox7::runtime::RecordDirect3D9Failure("refused", "a reason");
  std::ifstream in(kRecord);
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::string Drained() {
  const char* const file = "/tmp/direct3d9loader/drained.txt";
  std::fflush(stderr);
  const int saved = dup(2);
  const int out = open(file, O_CREAT | O_TRUNC | O_WRONLY, 0600);
  dup2(out, 2);
  close(out);
  blox7::runtime::DrainDirect3D9Log();
  std::fflush(stderr);
  dup2(saved, 2);
  close(saved);
  std::ifstream in(file);
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

}  // namespace

int main() {
  void* const library = dlopen("libb7d3d9.so", RTLD_NOW);
  if (library == nullptr || dlsym(library, "stand_in_direct3d9") == nullptr) {
    std::printf("this file built with -DSTAND_IN as libb7d3d9.so has to lie next to the test\n");
    return 2;
  }
  for (const char* other : {"newer", "larger", "nothing"}) {
    const Direct3D9StartResult result = As(other);
    Expect(!result.ok && result.kind == "bridge" && result.reason == "libb7d3d9.so is from another Blox7 build",
           std::string("a library that is ") + other + ": " + result.reason);
  }
  Expect(!blox7::runtime::Direct3D9Started() && blox7::runtime::Direct3D9FailureDetail().empty() && Drained().empty() &&
             blox7::runtime::Direct3D9TexturesNow().streamed_mb == 0,
         "nothing is asked of a renderer that isn't started");
  std::string error;
  Expect(!blox7::runtime::InstallDirect3D9(0x1000, "/cache", &error) && error == "the Direct3D 9 core did not start", "nor installed: " + error);

  const std::string text = Written();
  Expect(text.find("\ngpu: 1002:71c5\ndriver: 8.593.100.0\n") != std::string::npos, "a failure names the card the renderer found");
  Direct3D9StartResult result = As("refused");
  Expect(!result.ok && result.kind == "refused" && result.reason == "no such card" && result.record == "a line\nanother one\n" &&
             result.log == "  [d3d9] a line\n",
         "a refusal comes through with its log");
  result = As("old card");
  Expect(!result.ok && result.kind == "refused" && result.reason == "the graphics card lacks shader model 3.0", result.reason);
  result = As("fine", "", "refused on request");
  Expect(!result.ok && result.kind == "refused" && result.reason == "refused on request", result.reason);
  Expect(!blox7::runtime::Direct3D9Started(), "none of them counts as started");

  result = As("fine", "10de:2c59");
  Expect(result.ok && result.kind.empty() && result.reason.empty() &&
             result.log == "  [d3d9] a line\n  [d3d9] Direct3D 9 on A Card (1002:71c5), driver card.sys 8.593.100.0, 256 MB video memory, "
                           "adapter 2 of 2\n",
         result.log);
  const std::string detail = blox7::runtime::Direct3D9FailureDetail();
  Expect(blox7::runtime::Direct3D9Started() && detail.find("\\deep\\d3d9-failure.txt|1 4318 11353") != std::string::npos,
         "it gets the record's Windows path and the picked card: " + detail);
  Expect(blox7::runtime::InstallDirect3D9(0x1000, "/cache", &error) && !blox7::runtime::InstallDirect3D9(0x2000, "/cache", &error) &&
             error == "not this build",
         "installed, or not with the reason: " + error);
  std::string merged;
  std::uint32_t pinned = 0, replaced = 0;
  Expect(blox7::runtime::MergeDirect3D9ClientSettingsOverrides("{}", &merged, &pinned, &replaced, &error) && merged == "{\"merged\":true}" &&
             pinned == 14 && replaced == 2,
         "settings are merged: " + merged);
  Expect(!blox7::runtime::MergeDirect3D9ClientSettingsOverrides("[", &merged, &pinned, &replaced, &error) && error == "not an object", error);
  Expect(blox7::runtime::Direct3D9TexturesNow().card == 192ull << 20 && blox7::runtime::Direct3D9TexturesNow().streamed_mb == 124,
         "the memory for textures comes back, made from this PC's memory");
  Expect(Drained() == "  [d3d9] drained\n", "its lines land in the log");
  blox7::runtime::QuitDirect3D9();
  Expect(std::getenv("STAND_IN_QUIT") != nullptr, "it hears about the end");

  unsetenv("BLOX7_D3D9_TRACE");
  blox7::runtime::TraceOpenGl(0x1000, "/cache");
  Expect(std::getenv("STAND_IN_TRACED") == nullptr, "OpenGL is left alone");
  setenv("BLOX7_D3D9_TRACE", "/tmp/trace.txt", 1);
  blox7::runtime::TraceOpenGl(0x1000, "/cache");
  Expect(std::getenv("STAND_IN_TRACED") != nullptr && std::strcmp(std::getenv("STAND_IN_TRACED"), "/cache") == 0, "but traced on request");
  std::printf("%s\n", g_failures == 0 ? "ok" : "FAILED");
  std::fflush(nullptr);
  _exit(g_failures == 0 ? 0 : 1);
}

#endif
