#include <jni.h>

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

#include "jnivm/jnivm.h"

namespace {

int g_failures = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

std::string Region(JNIEnv* env, jstring text, jsize start, jsize length) {
  char buffer[32];
  std::memset(buffer, '#', sizeof buffer);
  env->GetStringUTFRegion(text, start, length, buffer);
  std::size_t written = sizeof buffer;
  while (written > 0 && buffer[written - 1] == '#') --written;
  return std::string(buffer, written);
}

}  // namespace

int main() {
  auto vm = std::make_shared<jnivm::VM>();
  JNIEnv* env = nullptr;
  vm->GetJavaVM()->AttachCurrentThread(reinterpret_cast<void**>(&env),
                                       nullptr);

  const jstring plain = env->NewStringUTF("blox7");
  Expect(Region(env, plain, 0, 5) == std::string("blox7\0", 6),
         "a whole string ends with a zero");
  Expect(Region(env, plain, 1, 3) == std::string("lox\0", 4),
         "so does a piece from the middle");
  Expect(Region(env, plain, 2, 0) == std::string("\0", 1),
         "an empty piece is just the zero");
  Expect(Region(env, plain, 5, 0) == std::string("\0", 1),
         "also at the very end");
  Expect(Region(env, env->NewStringUTF(""), 0, 0) == std::string("\0", 1),
         "and for an empty string");

  const jchar wide[] = {0xe9, 0, 0xd83d, 0xde00, 'a'};
  const jstring mixed = env->NewString(wide, 5);
  Expect(Region(env, mixed, 0, 5) ==
             std::string("\xc3\xa9\xc0\x80\xed\xa0\xbd\xed\xb8\x80"
                         "a\0",
                         12),
         "accents, a zero inside and emoji keep their java bytes");

  Expect(Region(env, plain, -1, 2).empty() &&
             Region(env, plain, 0, -1).empty() &&
             Region(env, plain, 6, 0).empty(),
         "a piece outside the string writes nothing");
  env->GetStringUTFRegion(plain, 0, 0, nullptr);

  std::printf("%s\n", g_failures == 0 ? "ok" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
