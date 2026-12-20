#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

struct job_limits {
  int64_t times[2];
  uint32_t flags;
  size_t working_set[2];
  uint32_t processes;
  uintptr_t affinity;
  uint32_t priority, scheduling;
  uint64_t io[6];
  size_t process_memory, job_memory, peaks[2];
};

static void* windows_function(const char* name) {
  void* (*pe_open)(const char*) = (void* (*)(const char*))dlsym(RTLD_DEFAULT, "__w32_pe_open");
  void* (*pe_symbol)(void*, const char*) = (void* (*)(void*, const char*))dlsym(RTLD_DEFAULT, "__w32_pe_symbol");
  void* function = pe_open && pe_symbol ? pe_symbol(pe_open("kernel32.dll"), name) : NULL;
  if (!function) _exit(90);
  return function;
}

static void limit_this_process(size_t bytes) {
  struct job_limits limits;
  memset(&limits, 0, sizeof limits);
  limits.flags = 0x100;
  limits.process_memory = bytes;
  void*(__attribute__((ms_abi)) * create)(void*, void*) = windows_function("CreateJobObjectW");
  int(__attribute__((ms_abi)) * set)(void*, int, void*, uint32_t) = windows_function("SetInformationJobObject");
  int(__attribute__((ms_abi)) * assign)(void*, void*) = windows_function("AssignProcessToJobObject");
  void* job = create(NULL, NULL);
  if (!job || !set(job, 9, &limits, sizeof limits) || !assign(job, (void*)-1)) _exit(91);
}

static int ask_for(size_t megabytes) {
  return mmap(NULL, megabytes << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) != MAP_FAILED;
}

static void driver_takes(size_t megabytes) {
  void*(__attribute__((ms_abi)) * allocate)(void*, size_t, uint32_t, uint32_t) = windows_function("VirtualAlloc");
  while (megabytes >= 8 && allocate(NULL, (size_t)8 << 20, 0x3000, 4)) megabytes -= 8;
}

static int child(const char* how) {
  if (strcmp(how, "plain") == 0) abort();
  limit_this_process((size_t)512 << 20);
  if (strcmp(how, "driver") == 0 || strcmp(how, "both") == 0) {
    if (strcmp(how, "both") == 0 && ask_for((size_t)4 << 20)) _exit(92);
    driver_takes(4096);
    abort();
  }
  if (strcmp(how, "roomy") == 0) {
    driver_takes(256);
    abort();
  }
  if (strcmp(how, "absurd") == 0) {
    if (ask_for((size_t)4 << 20)) _exit(92);
    abort();
  }
  if (!ask_for(400) || ask_for(200) || errno != ENOMEM) _exit(93);
  if (strcmp(how, "abort") == 0) abort();
  if (strcmp(how, "crash") == 0) *(volatile int*)8 = 1;
  if (strcmp(how, "fatal") == 0) ((void (*)(const char*))dlsym(RTLD_DEFAULT, "__w32_fatal"))("the test ends here");
  return strcmp(how, "fails") == 0 ? 1 : 0;
}

static int check(const char* self, const char* how, int expected) {
  int fds[2];
  posix_spawn_file_actions_t actions;
  char* argv[] = {(char*)self, (char*)how, NULL};
  char text[8192] = "";
  size_t size = 0;
  pid_t pid = 0;
  if (pipe2(fds, O_CLOEXEC) != 0) return 1;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, fds[1], 2);
  const int spawned = posix_spawn(&pid, self, &actions, NULL, argv, environ);
  posix_spawn_file_actions_destroy(&actions);
  close(fds[1]);
  for (ssize_t n; size < sizeof text - 1 && (n = read(fds[0], text + size, sizeof text - 1 - size)) > 0;) size += (size_t)n;
  close(fds[0]);
  int status = 0;
  if (spawned != 0 || waitpid(pid, &status, 0) != pid) return 1;
  const int code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
  const char* line = strstr(text, "[memory] Windows ran out of memory: it refused ");
  const char* crash = strstr(text, "[crash] ");
  const char* again = line ? strstr(line + 1, "[memory] ") : NULL;
  const int ok = code < 90 || code > 99 ? (line != NULL) == expected && !again && (!line || !crash || line < crash) : 0;
  printf("%s %-7s ended with %d, %.*s\n", ok ? "ok  " : "FAIL", how, code, line ? (int)strcspn(line, "\n") : 9,
         line ? line : "no memory line");
  return !ok;
}

int main(int argc, char** argv) {
  if (argc < 2) {
    printf("usage: refusedmemory_test <path of this program>\n");
    return 2;
  }
  if (argv[1][0] != '/') return child(argv[1]);
  setvbuf(stdout, NULL, _IONBF, 0);
  setenv("BLOX7_NO_DIALOGS", "1", 1);
  int failed = 0;
  failed += check(argv[1], "abort", 1);
  failed += check(argv[1], "crash", 1);
  failed += check(argv[1], "fails", 1);
  failed += check(argv[1], "fatal", 1);
  failed += check(argv[1], "driver", 1);
  failed += check(argv[1], "both", 1);
  failed += check(argv[1], "roomy", 0);
  failed += check(argv[1], "fine", 0);
  failed += check(argv[1], "plain", 0);
  failed += check(argv[1], "absurd", 0);
  printf("%s\n", failed ? "FAILED" : "ok");
  return failed != 0;
}
