#include <cstdio>

extern "C" void* __w32_pe_open(const char* utf8_path);
extern "C" int blox7_reshade_loaded(void);

namespace {

int g_failures = 0;

void Expect(bool ok, const char* what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) ++g_failures;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 3) {
    std::printf("FAIL  usage: reshadeloaded <plain dxgi.dll> <reshade's dxgi.dll>\n");
    return 1;
  }
  Expect(blox7_reshade_loaded() == 0, "no reshade at the start");
  Expect(__w32_pe_open(argv[1]) != nullptr && blox7_reshade_loaded() == 0, "any other dxgi.dll is not reshade");
  Expect(__w32_pe_open(argv[2]) != nullptr && blox7_reshade_loaded() == 1, "reshade is found under the name dxgi.dll");
  std::printf("%s\n", g_failures == 0 ? "ok" : "FAILED");
  return g_failures == 0 ? 0 : 1;
}
