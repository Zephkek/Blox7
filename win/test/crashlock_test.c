#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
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

int main(int argc, char** argv) {
  char self[4096], lib[4096 + 32], err[4096 + 32], log[4096 + 32], log_env[4096 + 64], said[8192], logged[65536];
  const ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
  self[n > 0 ? n : 0] = 0;
  snprintf(lib, sizeof lib, "%s", self);
  snprintf(strrchr(lib, '/') + 1, 32, "libcrashlock.so");
  if (argc > 1 && strcmp(argv[1], "child") == 0) {
    void* handle = dlopen(lib, RTLD_NOW);
    fprintf(stderr, "still alive, dlopen returned %p\n", handle);
    return 0;
  }
  if (strncmp(self, "/mnt/", 5) != 0 || self[6] != '/') {
    printf("run it from a /mnt/<drive>/ folder\nFAILED\n");
    return 2;
  }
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
  char* child_argv[] = {self, "child", NULL};
  pid_t pid = 0;
  if (posix_spawn(&pid, self, &actions, NULL, child_argv, env) != 0) {
    printf("cannot start the child\nFAILED\n");
    return 1;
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
  printf("child stderr: %s", said[0] ? said : "nothing\n");
  const char* report = strstr(logged, "crash: signal 11");
  char what[160];
  check(strstr(said, "[crash] exception 0xc0000005 ") != NULL,
        "a fault in an ifunc resolver while the loader is busy is reported");
  snprintf(what, sizeof what, "the process ends instead of hanging in the report (%s after %.1f s)",
           done == pid ? "exited" : "still running", took);
  check(done == pid, what);
  check(report && strstr(report, "  at ") && strstr(report, "libcrashlock.so+0x"),
        "the report names the faulting library without the loader");
  check(report && strstr(report, "called from"), "the report walks the stack");
  check(strstr(said, "still alive") == NULL, "dlopen does not return after the fault");
  unlink(err);
  unlink(log);
  printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
