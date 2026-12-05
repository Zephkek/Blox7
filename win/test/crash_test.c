#define _GNU_SOURCE
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

static sigjmp_buf g_back;

static void recover(int sig) { siglongjmp(g_back, sig); }

__attribute__((noinline)) static void crash(const char* how) {
  volatile int* null = NULL;
  if (strcmp(how, "write") == 0) *null = 1;
  if (strcmp(how, "read") == 0) printf("%d\n", null[4]);
  if (strcmp(how, "run") == 0) {
    void* page = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memset(page, 0xc3, 4096);
    ((void (*)(void))page)();
  }
  if (strcmp(how, "trap") == 0) __asm__ volatile("int3");
  if (strcmp(how, "ill") == 0) __asm__ volatile("ud2");
}

int main(int argc, char** argv) {
  const char* how = argc > 1 ? argv[1] : "write";
  setvbuf(stdout, NULL, _IONBF, 0);
  if (strcmp(how, "handled") == 0) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = recover;
    sigaction(SIGSEGV, &sa, NULL);
    if (sigsetjmp(g_back, 1) == 0) crash("write");
    printf("handled: the guest handler took the fault, nothing should be logged\n");
    return 0;
  }
  printf("crashing: %s\n", how);
  crash(how);
  printf("still alive after %s\n", how);
  return 1;
}
