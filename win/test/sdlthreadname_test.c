#include <stdio.h>

#define MS __attribute__((ms_abi))

void* __w32_pe_open(const char* utf8_path);
void* __w32_pe_symbol(void* module, const char* name);

enum { kThreads = 200, kThreadName = 0x406D1388 };

typedef void*(MS* AddContinueHandlerFn)(unsigned first, void* handler);
typedef void*(MS* CreateThreadFn)(void* fn, const char* name, void* data, void* begin, void* end);
typedef void(MS* WaitThreadFn)(void* thread, int* status);

static int g_raised;

static long MS count(unsigned** exception) {
  if (exception[0][0] == kThreadName) __atomic_add_fetch(&g_raised, 1, __ATOMIC_RELAXED);
  return 0;
}

int main(void) {
  void* kernel32 = __w32_pe_open("kernel32.dll");
  void* sdl = __w32_pe_open("SDL3.dll");
  AddContinueHandlerFn add = (AddContinueHandlerFn)__w32_pe_symbol(kernel32, "AddVectoredContinueHandler");
  CreateThreadFn create = (CreateThreadFn)__w32_pe_symbol(sdl, "SDL_CreateThreadRuntime");
  WaitThreadFn wait = (WaitThreadFn)__w32_pe_symbol(sdl, "SDL_WaitThread");
  void* nothing = __w32_pe_symbol(kernel32, "GetCurrentThreadId");
  if (!add || !create || !wait || !nothing || !add(1, (void*)count)) return 2;
  int ran = 0;
  for (int i = 0; i < kThreads; i++) {
    int status = 0;
    void* thread = create(nothing, "named", NULL, NULL, NULL);
    if (thread) wait(thread, &status);
    ran += status != 0;
  }
  const int raised = __atomic_load_n(&g_raised, __ATOMIC_RELAXED);
  printf("%d of %d sdl threads ran, %d exceptions to name them\n", ran, kThreads, raised);
  const int ok = ran == kThreads && raised == 0;
  printf("%s\n", ok ? "all passed" : "FAILED");
  return !ok;
}
