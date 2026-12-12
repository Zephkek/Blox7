#include <sys/mman.h>

static int answer(void) { return 42; }

__attribute__((visibility("hidden"))) int (*crashlock_resolve(void))(void) {
  volatile int* gone = mmap(0, 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  return *gone ? answer : answer;
}

__attribute__((visibility("hidden"))) int crashlock_answer(void) __attribute__((ifunc("crashlock_resolve")));

int crashlock_call(void) { return crashlock_answer(); }
