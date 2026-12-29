#include <jni.h>

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>

#include "jnivm/jnivm.h"
#include "runtime/display_size.h"

extern "C" void* __w32_pe_open(const char* utf8_path);
extern "C" void* __w32_pe_symbol(void* module, const char* name);

namespace {

using blox7::runtime::DisplaySize;

int g_failures = 0;
void* g_window = nullptr;
DisplaySize g_screen{388, 242};

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

std::string Text(DisplaySize size) { return std::to_string(size.width) + "x" + std::to_string(size.height); }

bool Same(DisplaySize a, DisplaySize b) { return a.width == b.width && a.height == b.height; }

std::int64_t Diagonal(DisplaySize size) {
  return static_cast<std::int64_t>(size.width) * size.width + static_cast<std::int64_t>(size.height) * size.height;
}

DisplaySize FakeScreen() { return g_screen; }

DisplaySize PrimaryMillimeters() {
  using GetDcFn = void*(__attribute__((ms_abi))*)(void*);
  using GetDeviceCapsFn = int(__attribute__((ms_abi))*)(void*, int);
  using ReleaseDcFn = int(__attribute__((ms_abi))*)(void*, void*);
  void* user32 = __w32_pe_open("user32.dll");
  void* gdi32 = __w32_pe_open("gdi32.dll");
  const auto get_dc = reinterpret_cast<GetDcFn>(__w32_pe_symbol(user32, "GetDC"));
  const auto release_dc = reinterpret_cast<ReleaseDcFn>(__w32_pe_symbol(user32, "ReleaseDC"));
  const auto caps = reinterpret_cast<GetDeviceCapsFn>(__w32_pe_symbol(gdi32, "GetDeviceCaps"));
  void* dc = get_dc(nullptr);
  const DisplaySize size{caps(dc, 4), caps(dc, 6)};
  release_dc(nullptr, dc);
  return size;
}

bool AskLikeRoblox(JNIEnv* env, DisplaySize* answer) {
  jclass utils = env->FindClass("com/roblox/platform/util/DeviceUtils");
  jmethodID method = env->GetStaticMethodID(utils, "getScreenPhysicalSizeInMillimeters",
                                            "(Landroid/content/Context;)Landroid/graphics/Point;");
  jobject point = env->CallStaticObjectMethod(utils, method, nullptr);
  env->DeleteLocalRef(utils);
  if (point == nullptr) return false;
  jclass point_class = env->FindClass("android/graphics/Point");
  answer->width = env->GetIntField(point, env->GetFieldID(point_class, "x", "I"));
  answer->height = env->GetIntField(point, env->GetFieldID(point_class, "y", "I"));
  env->DeleteLocalRef(point_class);
  env->DeleteLocalRef(point);
  return true;
}

const std::int64_t* g_objects = nullptr;

}  // namespace

extern "C" void* blox7_native_window() { return g_window; }

extern "C" void __w32_perf_jni(const std::int64_t* objects, const std::int64_t*) { g_objects = objects; }

int main() {
  using blox7::runtime::HostDisplayMillimeters;
  using blox7::runtime::RealisticMillimeters;
  constexpr std::int64_t kMedium = 266 * 266;
  constexpr std::int64_t kLarge = 685 * 685;

  for (DisplaySize kept : {DisplaySize{388, 242}, DisplaySize{242, 388}, DisplaySize{155, 87}, DisplaySize{1439, 809}}) {
    Expect(Same(RealisticMillimeters(kept), kept), Text(kept) + " stays");
  }
  for (DisplaySize made_up : {DisplaySize{0, 0}, DisplaySize{0, 242}, DisplaySize{388, 0}, DisplaySize{-1, 242},
                              DisplaySize{160, 90}, DisplaySize{90, 160}, DisplaySize{160, 100}}) {
    const DisplaySize used = RealisticMillimeters(made_up);
    Expect(Diagonal(used) >= kMedium && Diagonal(used) < kLarge, Text(made_up) + " counts as a monitor, " + Text(used));
  }

  const DisplaySize primary = PrimaryMillimeters();
  const DisplaySize host = HostDisplayMillimeters();
  std::printf("      windows says %s, roblox gets %s\n", Text(primary).c_str(), Text(host).c_str());
  Expect(Same(host, RealisticMillimeters(primary)), "no window yet uses the primary screen");
  g_window = reinterpret_cast<void*>(0x7ffe);
  Expect(Same(HostDisplayMillimeters(), RealisticMillimeters({0, 0})), "a window that is gone counts as a monitor");
  g_window = nullptr;

  auto vm = std::make_shared<jnivm::VM>();
  JNIEnv* env = nullptr;
  vm->GetJavaVM()->AttachCurrentThread(reinterpret_cast<void**>(&env), nullptr);
  DisplaySize answer{0, 0};
  Expect(!AskLikeRoblox(env, &answer), "no answer before the game has a screen");
  vm->SetDisplayMillimetersGetter(&FakeScreen);
  Expect(AskLikeRoblox(env, &answer) && Same(answer, {388, 242}), "roblox gets the size from java, " + Text(answer));
  g_screen = {1439, 809};
  Expect(AskLikeRoblox(env, &answer) && Same(answer, {1439, 809}), "a tv later on is a new answer, " + Text(answer));
  const std::int64_t before = g_objects != nullptr ? *g_objects : -1;
  for (int i = 0; i < 1000; ++i) AskLikeRoblox(env, &answer);
  Expect(g_objects != nullptr && *g_objects == before, "asking 1000 times leaves no objects behind");
  vm->SetDisplayMillimetersGetter(&HostDisplayMillimeters);
  Expect(AskLikeRoblox(env, &answer) && Same(answer, host), "the real getter goes through java, " + Text(answer));

  std::printf("%s\n", g_failures == 0 ? "ok" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
