#include <jni.h>
#include <pthread.h>

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "jnivm/jnivm.h"

namespace {

int g_failures = 0;
const int64_t* g_objects = nullptr;
const int64_t* g_locals = nullptr;
JavaVM* g_java_vm = nullptr;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

int64_t Objects() { return g_objects != nullptr ? *g_objects : -1; }

void* LeakOnAThread(void*) {
  JNIEnv* env = nullptr;
  g_java_vm->AttachCurrentThread(reinterpret_cast<void**>(&env), nullptr);
  for (int i = 0; i < 5; ++i) env->NewStringUTF("left behind");
  g_java_vm->DetachCurrentThread();
  return nullptr;
}

}  // namespace

extern "C" void __w32_perf_jni(const int64_t* objects, const int64_t* locals) {
  g_objects = objects;
  g_locals = locals;
}

int main() {
  auto vm = std::make_shared<jnivm::VM>();
  g_java_vm = vm->GetJavaVM();
  JNIEnv* env = nullptr;
  g_java_vm->AttachCurrentThread(reinterpret_cast<void**>(&env), nullptr);
  Expect(g_objects != nullptr && g_locals != nullptr, "the vm hands its counters to the perf summary");
  if (g_objects == nullptr || g_locals == nullptr) return 1;

  const int64_t before = Objects();
  std::vector<jstring> strings;
  for (int i = 0; i < 100; ++i) strings.push_back(env->NewStringUTF("pump"));
  Expect(Objects() == before + 100, "100 new strings are 100 live objects");
  Expect(*g_locals >= 100, "they are 100 local refs in one frame");
  for (jstring text : strings) env->DeleteLocalRef(text);
  Expect(Objects() == before, "deleting them frees them");

  jbyteArray bytes = env->NewByteArray(64);
  Expect(Objects() == before + 1, "a byte array counts");
  env->DeleteLocalRef(bytes);
  Expect(Objects() == before, "and goes away");

  env->PushLocalFrame(16);
  for (int i = 0; i < 10; ++i) env->NewStringUTF("framed");
  Expect(Objects() == before + 10, "locals in a pushed frame count");
  env->PopLocalFrame(nullptr);
  Expect(Objects() == before, "popping the frame frees them");

  jclass cls = env->FindClass("java/lang/Object");
  const int64_t with_class = Objects();
  jobject global = env->NewGlobalRef(env->AllocObject(cls));
  Expect(Objects() == with_class + 1, "a new object counts once");
  env->DeleteLocalRef(global);
  Expect(Objects() == with_class + 1, "it stays while the global ref holds it");
  env->DeleteGlobalRef(global);
  Expect(Objects() == with_class, "and goes with the global ref");

  pthread_t thread;
  pthread_create(&thread, nullptr, LeakOnAThread, nullptr);
  pthread_join(thread, nullptr);
  Expect(Objects() == with_class + 5, "locals a detached thread left behind stay visible in the count");

  std::printf("%s\n", g_failures == 0 ? "ok" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
