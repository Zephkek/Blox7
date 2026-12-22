#pragma once

#include <cstring>

inline bool in_vm() {
  unsigned a = 1, b = 0, c = 0, d = 0;
  __asm__("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
  if (!(c >> 31)) return false;
  a = 0x40000000;
  c = 0;
  __asm__("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
  const unsigned maker[3] = {b, c, d};
  return !std::memcmp(maker, "VMwareVMware", sizeof maker);
}
