#define _GNU_SOURCE
#include <dlfcn.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define WINDOWS __attribute__((ms_abi))

enum { kStack = 256 << 10, kPage = 4096, kRounds = 200 };

struct startup {
  uint32_t size;
  void* names[3];
  uint32_t window[8];
  uint16_t show, reserved_size;
  void* reserved;
  void* standard[3];
  void* attributes;
};

struct started {
  void *process, *thread;
  uint32_t pid, tid;
};

static char* g_shut;
static int g_opened;
static uintptr_t g_canary;

static void* windows_function(const char* name) {
  void* (*pe_open)(const char*) = (void* (*)(const char*))dlsym(RTLD_DEFAULT, "__w32_pe_open");
  void* (*pe_symbol)(void*, const char*) = (void* (*)(void*, const char*))dlsym(RTLD_DEFAULT, "__w32_pe_symbol");
  return pe_open && pe_symbol ? pe_symbol(pe_open("kernel32.dll"), name) : NULL;
}

static uintptr_t canary(void) {
  uintptr_t value;
  __asm__ volatile("mov %%fs:0x28, %0" : "=r"(value));
  return value;
}

static void open_page(int sig, siginfo_t* info, void* context) {
  (void)sig;
  (void)context;
  if ((char*)info->si_addr != g_shut || mprotect(g_shut, kPage, PROT_READ | PROT_WRITE) != 0) _exit(94);
  g_opened++;
}

static void hit_a_shut_page(void) {
  if (mprotect(g_shut, kPage, PROT_NONE) != 0 || *(volatile char*)g_shut != 0) _exit(95);
}

static void nap(void) {
  usleep(1000);
  if (canary() != g_canary) _exit(96);
}

static void on_stack(char* top, void (*run)(void)) {
  __asm__ volatile(
      "mov %%rsp, %%rbx\n"
      "mov %0, %%rsp\n"
      "call *%1\n"
      "mov %%rbx, %%rsp"
      :
      : "r"(top), "r"(run)
      : "rax", "rbx", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "cc", "memory", "xmm0", "xmm1", "xmm2",
        "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15");
}

static int guarded(void) {
  int(WINDOWS * policy)(void*, int, void*, size_t) = windows_function("GetProcessMitigationPolicy");
  uint32_t guard = 0;
  if (!policy || !policy((void*)-1, 7, &guard, sizeof guard) || !(guard & 1)) return 97;
  struct sigaction action;
  memset(&action, 0, sizeof action);
  action.sa_sigaction = open_page;
  action.sa_flags = SA_SIGINFO;
  char* stack = mmap(NULL, kStack, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  g_shut = mmap(NULL, kPage, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  g_canary = canary();
  if (stack == MAP_FAILED || g_shut == MAP_FAILED || sigaction(SIGSEGV, &action, NULL) != 0) return 98;
  for (int i = 0; i < kRounds; i++) {
    on_stack(stack + kStack, hit_a_shut_page);
    on_stack(stack + kStack, nap);
    hit_a_shut_page();
    nap();
  }
  return g_opened == 2 * kRounds ? 0 : 99;
}

static int start_guarded(uint32_t* ended) {
  const uint16_t*(WINDOWS * command_line)(void) = windows_function("GetCommandLineW");
  int(WINDOWS * list)(void*, uint32_t, uint32_t, size_t*) = windows_function("InitializeProcThreadAttributeList");
  int(WINDOWS * update)(void*, uint32_t, size_t, void*, size_t, void*, size_t*) =
      windows_function("UpdateProcThreadAttribute");
  int(WINDOWS * create)(const void*, void*, void*, void*, int, uint32_t, void*, void*, void*, void*) =
      windows_function("CreateProcessW");
  uint32_t(WINDOWS * wait)(void*, uint32_t) = windows_function("WaitForSingleObject");
  int(WINDOWS * exit_code)(void*, uint32_t*) = windows_function("GetExitCodeProcess");
  static uint16_t command[32768];
  static char attributes[1024];
  size_t length = 0, size = sizeof attributes;
  uint64_t guard_on = 1ull << 40;
  struct startup startup;
  struct started child;
  const uint16_t* own = command_line();
  for (; own[length] && length < 32000; length++) command[length] = own[length];
  for (const char* more = " guarded"; *more; more++) command[length++] = (uint16_t)*more;
  memset(&startup, 0, sizeof startup);
  startup.size = sizeof startup;
  startup.attributes = attributes;
  if (!list || !update || !list(attributes, 1, 0, &size)) return 0;
  if (!update(attributes, 0, 0x20007, &guard_on, sizeof guard_on, NULL, NULL)) return 0;
  if (!create(NULL, command, NULL, NULL, 1, 0x80000, NULL, NULL, &startup, &child)) return 0;
  return wait(child.process, 60000) == 0 && exit_code(child.process, ended);
}

int main(int argc, char** argv) {
  uint32_t ended = 0;
  if (argc > 1 && strcmp(argv[1], "guarded") == 0) return guarded();
  if (!start_guarded(&ended)) {
    printf("skipped, this windows cannot force control flow guard on\n");
    return 0;
  }
  printf("%s interrupted on its own stacks with control flow guard forced on, ended with 0x%x\n",
         ended ? "FAIL" : "ok  ", ended);
  printf(ended ? "FAILED\n" : "ok\n");
  return ended != 0;
}
