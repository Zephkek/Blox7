#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;
void __w32_before_exit(void (*hook)(int limit_ms));

static sigjmp_buf g_back;
static int g_copy_from, g_copy_to, g_copy_wait_us;
static pthread_t g_copier;
static pthread_barrier_t g_line_up;

static void recover(int sig) { siglongjmp(g_back, sig); }

static void* copy_stream(void* unused) {
  (void)unused;
  char buffer[4096];
  ssize_t n;
  while ((n = read(g_copy_from, buffer, sizeof buffer)) > 0) {
    if (g_copy_wait_us) usleep((useconds_t)g_copy_wait_us);
    if (write(g_copy_to, buffer, (size_t)n) != n) break;
  }
  return NULL;
}

static void finish_copy(int limit_ms) {
  (void)limit_ms;
  close(2);
  pthread_join(g_copier, NULL);
}

static int report(const char* self, const char* how, int sig, const char* what, const char* where) {
  int fds[2];
  posix_spawn_file_actions_t actions;
  char mode[16], text[4096] = "";
  char* argv[] = {(char*)self, mode, NULL};
  size_t size = 0;
  pid_t child = 0;
  snprintf(mode, sizeof mode, "%s", how);
  if (pipe2(fds, O_CLOEXEC) != 0) return 1;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, fds[1], 2);
  const int spawned = posix_spawn(&child, self, &actions, NULL, argv, environ);
  posix_spawn_file_actions_destroy(&actions);
  close(fds[1]);
  for (ssize_t n; size < sizeof text - 1 && (n = read(fds[0], text + size, sizeof text - 1 - size)) > 0;) size += (size_t)n;
  close(fds[0]);
  int status = 0;
  if (spawned != 0 || waitpid(child, &status, 0) != child) return 1;
  const char* line = strstr(text, "[crash] ");
  const char* end = line ? strchr(line, '\n') : NULL;
  const int ended = WIFSIGNALED(status) && WTERMSIG(status) == sig;
  const int named = line && end && strstr(line, what) && strstr(line, where) && strstr(line, where) < end;
  printf("%s %-6s ends by signal %d, %.*s\n", ended && named ? "ok  " : "FAIL", how,
         WIFSIGNALED(status) ? WTERMSIG(status) : -1, line && end ? (int)(end - line) : 9, line && end ? line : "no report");
  return !(ended && named);
}

static int reports(void) {
  char self[4096] = "";
  if (readlink("/proc/self/exe", self, sizeof self - 1) <= 0) return 1;
  int failed = 0;
  failed += report(self, "write", SIGSEGV, "exception 0xc0000005 writing 0x0", " at crash_test+0x");
  failed += report(self, "read", SIGSEGV, "exception 0xc0000005 reading 0x10", " at crash_test+0x");
  failed += report(self, "call", SIGSEGV, "exception 0xc0000005 ", " 0x0 called from crash_test+0x");
  failed += report(self, "ill", SIGILL, "exception 0xc000001d", " at crash_test+0x");
  failed += report(self, "trap", SIGTRAP, "exception 0x80000003", " at crash_test+0x");
  failed += report(self, "abort", SIGABRT, "signal 6 ", "raised by thread ");
  failed += report(self, "nested", SIGSEGV, "exception 0xc0000005 writing 0x0", " at crash_test+0x");
  failed += report(self, "ignored", SIGSEGV, "exception 0xc0000005 writing 0x0", " at crash_test+0x");
  failed += report(self, "reporter", SIGSEGV, "exception 0xc0000005 writing 0x0", " at crash_test+0x");
  for (int i = 0; i < 10; i++)
    failed += report(self, "together", SIGSEGV, "exception 0xc0000005 writing 0x0", " at crash_test+0x");
  printf(failed ? "FAILED\n" : "ok\n");
  return failed != 0;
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
  if (strcmp(how, "abort") == 0) abort();
  if (strcmp(how, "call") == 0) {
    void (*volatile nothing)(void) = NULL;
    nothing();
    printf("still here\n");
  }
}

static void crash_again(int sig) {
  (void)sig;
  crash("write");
}

static void report_and_return(int sig) {
  signal(sig, SIG_DFL);
}

static void* crash_in_line(void* unused) {
  (void)unused;
  pthread_barrier_wait(&g_line_up);
  crash("write");
  return NULL;
}

static int log_through_a_pipe(int out, int wait_us) {
  int ends[2];
  if (out < 0 || pipe(ends) != 0) return 0;
  g_copy_from = ends[0];
  g_copy_to = out;
  g_copy_wait_us = wait_us;
  if (pthread_create(&g_copier, NULL, copy_stream, NULL) != 0 || dup2(ends[1], 2) != 2) return 0;
  close(ends[1]);
  __w32_before_exit(finish_copy);
  return 1;
}

static int crash_together(void) {
  enum { kThreads = 16 };
  pthread_t threads[kThreads];
  if (!log_through_a_pipe(dup(2), 30000)) return 1;
  pthread_barrier_init(&g_line_up, NULL, kThreads);
  for (int i = 0; i < kThreads; i++)
    if (pthread_create(&threads[i], NULL, crash_in_line, NULL) != 0) return 1;
  for (int i = 0; i < kThreads; i++) pthread_join(threads[i], NULL);
  return 1;
}

static void handle_segv(void (*handler)(int)) {
  struct sigaction sa;
  memset(&sa, 0, sizeof sa);
  sa.sa_handler = handler;
  sigaction(SIGSEGV, &sa, NULL);
}

int main(int argc, char** argv) {
  const char* how = argc > 1 ? argv[1] : "write";
  setvbuf(stdout, NULL, _IONBF, 0);
  if (strcmp(how, "reports") == 0) return reports();
  if (strcmp(how, "handled") == 0) {
    handle_segv(recover);
    for (int i = 0; i < 3; i++)
      if (sigsetjmp(g_back, 1) == 0) crash("write");
    printf("handled: the guest handler took the fault, nothing should be logged\n");
    return 0;
  }
  if (strcmp(how, "together") == 0) return crash_together();
  if (strcmp(how, "nested") == 0 || strcmp(how, "ignored") == 0 || strcmp(how, "reporter") == 0) {
    handle_segv(how[0] == 'n' ? crash_again : how[0] == 'i' ? SIG_IGN : report_and_return);
    crash("write");
    return 1;
  }
  if (strcmp(how, "fatal") == 0) {
    if (argc > 2) {
      const int fd = open(argv[2], O_WRONLY | O_CREAT | O_TRUNC, 0644);
      const int piped = argc > 3 && strcmp(argv[3], "pipe") == 0;
      if (fd < 0 || (piped ? !log_through_a_pipe(fd, 0) : dup2(fd, 2) != 2)) {
        printf("cannot put stderr on %s\n", argv[2]);
        return 1;
      }
      if (!piped) close(fd);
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
