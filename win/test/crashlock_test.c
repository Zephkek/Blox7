#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char** environ;

static int g_failed;

static void check(int ok, const char* what) {
  printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) g_failed = 1;
}

static double now_s(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static void slurp(const char* path, char* text, size_t cap) {
  const int fd = open(path, O_RDONLY | O_CLOEXEC);
  const ssize_t got = fd >= 0 ? read(fd, text, cap - 1) : 0;
  text[got > 0 ? got : 0] = 0;
  if (fd >= 0) close(fd);
}

static void windows_path(const char* linux_path, char* out, size_t cap) {
  snprintf(out, cap, "%c:%s", linux_path[5] - 32, linux_path + 6);
  for (char* p = out; *p; p++)
    if (*p == '/') *p = '\\';
}

static char self[4096], said[8192], logged[65536];

static void crash_child(const char* mode) {
  char err[4096 + 32], log[4096 + 32], log_env[4096 + 64];
  snprintf(err, sizeof err, "%s.stderr", self);
  snprintf(log, sizeof log, "%s.w32log", self);
  unlink(err);
  unlink(log);
  memcpy(log_env, "BLOX7_W32_LOG=", 14);
  windows_path(log, log_env + 14, sizeof log_env - 14);

  size_t count = 0;
  while (environ[count]) count++;
  char** env = calloc(count + 2, sizeof *env);
  size_t used = 0;
  for (size_t i = 0; i < count; i++)
    if (strncmp(environ[i], "BLOX7_W32_LOG=", 14) != 0) env[used++] = environ[i];
  env[used] = log_env;

  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_addopen(&actions, 2, err, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  char* child_argv[] = {self, (char*)mode, NULL};
  pid_t pid = 0;
  if (posix_spawn(&pid, self, &actions, NULL, child_argv, env) != 0) {
    check(0, "the child starts");
    return;
  }
  const double start = now_s();
  int status = 0;
  pid_t done = 0;
  while ((done = waitpid(pid, &status, WNOHANG)) == 0 && now_s() - start < 20) usleep(10000);
  const double took = now_s() - start;
  if (done == 0) {
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
  }
  slurp(err, said, sizeof said);
  slurp(log, logged, sizeof logged);
  printf("%s stderr: %s", mode, said[0] ? said : "nothing\n");
  char what[160];
  snprintf(what, sizeof what, "the process ends instead of hanging in the report (%s after %.1f s)",
           done == pid ? "exited" : "still running", took);
  check(done == pid, what);
  check(strstr(said, "still alive") == NULL, "the child does not go on after the fault");
  unlink(err);
  unlink(log);
}

int main(int argc, char** argv) {
  char lib[4096 + 32], name[64];
  const ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
  self[n > 0 ? n : 0] = 0;
  if (argc > 1 && strcmp(argv[1], "program") == 0) {
    *(volatile int*)(uintptr_t)argc = 1;
    fprintf(stderr, "still alive after the write\n");
    return 0;
  }
  if (argc > 1) {
    snprintf(lib, sizeof lib, "%s", self);
    snprintf(strrchr(lib, '/') + 1, 32, "%s",
             strcmp(argv[1], "view") == 0       ? "view/libroblox.so"
             : strcmp(argv[1], "nosoname") == 0 ? "nosoname/libcrashlock.so"
                                                : "libcrashlock.so");
    void* handle = dlopen(lib, RTLD_NOW);
    fprintf(stderr, "still alive, dlopen returned %p\n", handle);
    return 0;
  }
  if (strncmp(self, "/mnt/", 5) != 0 || self[6] != '/') {
    printf("run it from a /mnt/<drive>/ folder\nFAILED\n");
    return 2;
  }
  const char* slash = strrchr(self, '/');
  snprintf(name, sizeof name, " at %.40s+0x", slash ? slash + 1 : self);
  crash_child("child");
  const char* report = strstr(logged, "crash: signal 11");
  check(strstr(said, "[crash] exception 0xc0000005 ") != NULL,
        "a fault in an ifunc resolver while the loader is busy is reported");
  check(report && strstr(report, "  at ") && strstr(report, "libcrashlock.so+0x"),
        "the report names the faulting library without the loader");
  check(report && strstr(report, "called from"), "the report walks the stack");
  crash_child("nosoname");
  check(strstr(said, " at ?+0x") && !strstr(said, name),
        "a library without a soname is not named after the program");
  crash_child("program");
  check(strstr(said, name) != NULL, "a fault in the program itself is named after the program");
  crash_child("view");
  report = strstr(logged, "crash: signal 11");
  check(strstr(logged, "libroblox.so, file view of 65536 bytes") != NULL,
        "libroblox.so is loaded with a 64 KB file view and the rest of its code after it");
  check(strstr(said, "[crash] exception 0xc0000005 running ") && strstr(said, " at libroblox.so+0x1"),
        "a fault past libroblox's file view is named in the crash line");
  check(report && strstr(report, "  at ") && strstr(report, "libroblox.so+0x1"),
        "and in the report");
  printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
