#include <stdint.h>
#include <stdio.h>

void* __w32_pe_open(const char* utf8_path);
void* __w32_pe_symbol(void* module, const char* name);

typedef int(__attribute__((ms_abi)) * VersionFn)(uint32_t*);

static int version(const char* dll, const char* name, uint32_t* out) {
  VersionFn get = (VersionFn)__w32_pe_symbol(__w32_pe_open(dll), name);
  out[0] = 276;
  return get ? get(out) : -1;
}

int main(void) {
  uint32_t told[71] = {0}, real[71] = {0};
  const int asked = version("kernel32.dll", "GetVersionExW", told) == 1 && version("ntdll.dll", "RtlGetVersion", real) == 0;
  const int same = asked && told[1] == real[1] && told[2] == real[2] && told[3] == real[3];
  printf("Windows is %u.%u.%u and says %u.%u.%u to this program\n", real[1], real[2], real[3], told[1], told[2], told[3]);
  printf(same ? "PASS\n" : "FAIL: programs that ask get an older Windows\n");
  return !same;
}
