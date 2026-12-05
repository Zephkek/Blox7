#include <cstdio>
#include <string>

#include "runtime/roblox_user_agent.h"

namespace {

int g_failed;

void expect(const char* in, int memory_mb, const char* out) {
  const std::string got = blox7::runtime::WithDeviceMemory(in, memory_mb);
  const bool ok = got == out;
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", got.c_str());
  if (!ok) {
    std::printf("     expected %s\n", out);
    g_failed = 1;
  }
}

}  // namespace

int main() {
  expect("Mozilla/5.0 (10724MB; 1440x3120; 505x503; 384x832; Samsung SM-S928B; 16) AppleWebKit/537.36", 2048,
         "Mozilla/5.0 (2048MB; 1440x3120; 505x503; 384x832; Samsung SM-S928B; 16) AppleWebKit/537.36");
  expect("Mozilla/5.0 (512MB; 1x1)", 2048, "Mozilla/5.0 (2048MB; 1x1)");
  expect("Roblox/2.748.1527 (Linux; Android 16; SM-S908B)", 2048, "Roblox/2.748.1527 (Linux; Android 16; SM-S908B)");
  expect("Mozilla/5.0 (Linux; Android 16; SM-S928B)", 2048, "Mozilla/5.0 (Linux; Android 16; SM-S928B)");
  expect("Mozilla/5.0 (MB; 1x1)", 2048, "Mozilla/5.0 (MB; 1x1)");
  expect("Mozilla/5.0 (10724", 2048, "Mozilla/5.0 (10724");
  expect("Mozilla/5.0 (10724GB; 1x1)", 2048, "Mozilla/5.0 (10724GB; 1x1)");
  expect("x Mozilla/5.0 (10724MB; 1x1)", 2048, "x Mozilla/5.0 (10724MB; 1x1)");
  expect("", 2048, "");
  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
