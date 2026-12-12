#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern char** environ;
static int g_failed, g_stop;
static long g_missing, g_torn, g_reads;

static void check(int ok, const char* what) {
  printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) g_failed = 1;
}

static void* reader(void* arg) {
  (void)arg;
  long missing = 0, torn = 0, reads = 0;
  while (!__atomic_load_n(&g_stop, __ATOMIC_RELAXED)) {
    const char* fixed = getenv("BLOX7_TEST_FIXED");
    missing += !fixed || strcmp(fixed, "here the whole time") != 0;
    const char* moving = getenv("BLOX7_TEST_MOVING");
    if (!moving) {
      missing++;
    } else {
      const size_t n = strlen(moving);
      int same = n >= 1 && n <= 400;
      for (size_t i = 1; same && i < n; i++) same = moving[i] == moving[0];
      torn += !same || (size_t)(moving[0] - 'a') != n % 26;
    }
    missing += getenv("BLOX7_TEST_NEVER") != NULL;
    reads++;
  }
  __atomic_add_fetch(&g_missing, missing, __ATOMIC_RELAXED);
  __atomic_add_fetch(&g_torn, torn, __ATOMIC_RELAXED);
  __atomic_add_fetch(&g_reads, reads, __ATOMIC_RELAXED);
  return NULL;
}

static void move(int i) {
  char value[401];
  const int n = 1 + i * 7 % 400;
  memset(value, 'a' + n % 26, (size_t)n);
  value[n] = 0;
  setenv("BLOX7_TEST_MOVING", value, 1);
}

int main(void) {
  setvbuf(stdout, NULL, _IONBF, 0);
  char name[64];
  check(setenv("BLOX7_A", "1", 0) == 0 && strcmp(getenv("BLOX7_A"), "1") == 0, "setenv adds");
  check(setenv("BLOX7_A", "2", 0) == 0 && strcmp(getenv("BLOX7_A"), "1") == 0, "keeps the value without overwrite");
  check(setenv("BLOX7_A", "longer than before", 1) == 0 && strcmp(getenv("BLOX7_A"), "longer than before") == 0, "replaces it with");
  check(setenv("BLOX7_A=B", "x", 1) < 0 && errno == EINVAL && setenv("", "x", 1) < 0 && errno == EINVAL && unsetenv("X=Y") < 0,
        "refuses = and an empty name");
  check(getenv("BLOX7_") == NULL && getenv("BLOX7_AB") == NULL, "does not match parts of names");
  static char put[] = "BLOX7_PUT=mine";
  check(putenv(put) == 0 && getenv("BLOX7_PUT") == put + 10, "putenv uses the string itself");
  put[10] = 'f';
  check(strcmp(getenv("BLOX7_PUT"), "fine") == 0, "so changing it changes the value");
  check(putenv("novalue") < 0 || getenv("novalue") == NULL, "putenv without = is refused");
  check(unsetenv("BLOX7_PUT") == 0 && getenv("BLOX7_PUT") == NULL && unsetenv("BLOX7_PUT") == 0, "unsetenv removes");
  char* own[] = {"BLOX7_OWN=1", "BLOX7_TWICE=1", "BLOX7_TWICE=2", NULL};
  environ = own;
  check(strcmp(getenv("BLOX7_OWN"), "1") == 0 && getenv("BLOX7_A") == NULL, "a program can bring its own environ");
  check(setenv("BLOX7_TWICE", "3", 1) == 0 && strcmp(getenv("BLOX7_TWICE"), "3") == 0 && unsetenv("BLOX7_TWICE") == 0 &&
            getenv("BLOX7_TWICE") == NULL && strcmp(getenv("BLOX7_OWN"), "1") == 0,
        "and change it, doubles included");
  check(clearenv() == 0 && getenv("BLOX7_OWN") == NULL && setenv("BLOX7_B", "1", 1) == 0 && strcmp(getenv("BLOX7_B"), "1") == 0,
        "clearenv empties it");

  setenv("BLOX7_TEST_FIXED", "here the whole time", 1);
  move(0);
  pthread_t t[6];
  for (int i = 0; i < 6; i++) pthread_create(&t[i], NULL, reader, NULL);
  for (int round = 0; round < 60; round++) {
    for (int i = 0; i < 300; i++) {
      snprintf(name, sizeof name, "BLOX7_FILL_%d_%d", round, i);
      setenv(name, "x", 1);
      move(round * 300 + i);
    }
    for (int i = 0; i < 300; i++) {
      snprintf(name, sizeof name, "BLOX7_FILL_%d_%d", round, i);
      unsetenv(name);
    }
  }
  __atomic_store_n(&g_stop, 1, __ATOMIC_RELAXED);
  for (int i = 0; i < 6; i++) pthread_join(t[i], NULL);
  printf("     %ld reads from 6 threads during 54000 changes: %ld wrong, %ld torn\n", g_reads, g_missing, g_torn);
  check(g_missing == 0 && g_torn == 0, "getenv is right while another thread changes the environment");
  printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
