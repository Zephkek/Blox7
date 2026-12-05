#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static sigjmp_buf g_back;
static int g_copy_from, g_copy_to;

static void recover(int sig) { siglongjmp(g_back, sig); }

static void* copy_stream(void* unused) {
  (void)unused;
  char buffer[4096];
  ssize_t n;
  while ((n = read(g_copy_from, buffer, sizeof buffer)) > 0)
    if (write(g_copy_to, buffer, (size_t)n) != n) break;
  return NULL;
}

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
  if (strcmp(how, "fatal") == 0) {
    if (argc > 2) {
      int fd = open(argv[2], O_WRONLY | O_CREAT | O_TRUNC, 0644);
      int pipe_fds[2];
      pthread_t copier;
      if (fd >= 0 && argc > 3 && strcmp(argv[3], "pipe") == 0) {
        g_copy_to = fd;
        fd = pipe(pipe_fds) == 0 ? pipe_fds[1] : -1;
        g_copy_from = pipe_fds[0];
        if (fd >= 0 && pthread_create(&copier, NULL, copy_stream, NULL) != 0) fd = -1;
      }
      if (fd < 0 || dup2(fd, 2) != 2) {
        printf("cannot put stderr on %s\n", argv[2]);
        return 1;
      }
    }
    void (*fatal)(const char*) = (void (*)(const char*))dlsym(RTLD_DEFAULT, "__w32_fatal");
    if (!fatal) {
      printf("no __w32_fatal in this libc\n");
      return 1;
    }
    printf("fatal: expect exit 127 and one blox7: line on %s\n", argc > 2 ? argv[2] : "stderr");
    fatal("Fatal from crash_test. The launcher shows only the first sentence.");
    printf("still alive after fatal\n");
    return 1;
  }
  printf("crashing: %s\n", how);
  crash(how);
  printf("still alive after %s\n", how);
  return 1;
}
