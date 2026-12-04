#define _GNU_SOURCE
#include <dlfcn.h>
#include <inttypes.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

typedef unsigned(__attribute__((ms_abi)) * get_variable_fn)(const unsigned short*, unsigned short*, unsigned);

static unsigned short g_wide[32768];

static int windows_path(uint64_t* hash) {
  void* (*pe_open)(const char*) = (void* (*)(const char*))dlsym(RTLD_DEFAULT, "__w32_pe_open");
  void* (*pe_symbol)(void*, const char*) = (void* (*)(void*, const char*))dlsym(RTLD_DEFAULT, "__w32_pe_symbol");
  if (!pe_open || !pe_symbol) return -1;
  void* kernel32 = pe_open("kernel32.dll");
  get_variable_fn get = kernel32 ? (get_variable_fn)pe_symbol(kernel32, "GetEnvironmentVariableW") : NULL;
  if (!get) return -1;
  static const unsigned short name[] = {'P', 'a', 't', 'h', 0};
  unsigned n = get(name, g_wide, 32768);
  if (n == 0 || n >= 32768) return 0;
  uint64_t h = 1469598103934665603ull;
  for (unsigned i = 0; i < n; i++) {
    h = (h ^ (g_wide[i] & 0xff)) * 1099511628211ull;
    h = (h ^ (g_wide[i] >> 8)) * 1099511628211ull;
  }
  *hash = h;
  return 1;
}

static uint64_t text_hash(const char* text) {
  uint64_t h = 1469598103934665603ull;
  for (const unsigned char* p = (const unsigned char*)text; *p; p++) {
    h = (h ^ *p) * 1099511628211ull;
    h = (h ^ 0) * 1099511628211ull;
  }
  return h;
}

static int child_result(const char* self, uint64_t want, char** env) {
  char hex[32];
  snprintf(hex, sizeof hex, "%016" PRIx64, want);
  char* argv[] = {(char*)self, "child", hex, NULL};
  pid_t pid;
  if (posix_spawn(&pid, self, NULL, NULL, argv, env) != 0) return -1;
  int status = 0;
  if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status)) return -1;
  return WEXITSTATUS(status);
}

int main(int argc, char** argv) {
  uint64_t hash = 0;
  if (argc > 2 && strcmp(argv[1], "child") == 0) {
    const int seen = windows_path(&hash);
    if (seen < 0) return 40;
    if (!seen) return 30;
    return strtoull(argv[2], NULL, 16) == hash ? 10 : 20;
  }
  if (argc < 2) {
    printf("usage: path_test <path of this program>\n");
    return 2;
  }
  const int own = windows_path(&hash);
  if (own <= 0) {
    printf("%s\n", own < 0 ? "cannot read the Windows environment" : "no Path here to hand down");
    return 2;
  }
  char* own_env[] = {"HOME=/tmp", "BLOX7_NO_DIALOGS=1", NULL};
  char* guest_env[] = {"PATH=/usr/bin:/bin", "BLOX7_NO_DIALOGS=1", NULL};
  const int results[] = {
      child_result(argv[1], hash, NULL),
      child_result(argv[1], hash, own_env),
      child_result(argv[1], text_hash("/usr/bin:/bin"), guest_env),
  };
  const char* names[] = {"inherited environment", "own list without PATH", "own list with PATH=/usr/bin:/bin"};
  int failed = 0;
  for (int i = 0; i < 3; i++) {
    const char* what = results[i] == 10   ? "expected Path"
                       : results[i] == 20 ? "OTHER PATH"
                       : results[i] == 30 ? "NO PATH"
                       : results[i] == 40 ? "cannot read"
                                          : "DIED";
    if (results[i] == 10 || results[i] == 20 || results[i] == 30 || results[i] == 40)
      printf("child spawned with %s: %s\n", names[i], what);
    else
      printf("child spawned with %s: %s, status %d\n", names[i], what, results[i]);
    failed |= results[i] != 10;
  }
  return failed;
}
