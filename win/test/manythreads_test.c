#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <unistd.h>

enum { kThreads = 6000, kAtOnce = 24 };
static int g_wrong_nice, g_wrong_name, g_ids;
static unsigned char g_seen[1 << 20];

static void* one(void* arg) {
  const int nice = (int)(long)arg % 19 + 1, id = gettid();
  char want[16], got[16] = "";
  if (!__atomic_exchange_n(&g_seen[id % (int)sizeof g_seen], 1, __ATOMIC_RELAXED)) __atomic_add_fetch(&g_ids, 1, __ATOMIC_RELAXED);
  errno = 0;
  const int fresh = getpriority(PRIO_PROCESS, 0);
  setpriority(PRIO_PROCESS, 0, nice);
  const int kept = getpriority(PRIO_PROCESS, 0);
  if (fresh != 0 || kept != nice || errno) __atomic_add_fetch(&g_wrong_nice, 1, __ATOMIC_RELAXED);
  snprintf(want, sizeof want, "t%ld", (long)arg);
  prctl(PR_SET_NAME, want);
  prctl(PR_GET_NAME, got);
  if (strcmp(got, want) != 0) __atomic_add_fetch(&g_wrong_name, 1, __ATOMIC_RELAXED);
  return NULL;
}

int main(void) {
  static pthread_t t[kAtOnce];
  setvbuf(stdout, NULL, _IONBF, 0);
  for (int i = 0; i < kThreads; i += kAtOnce) {
    for (int k = 0; k < kAtOnce; k++)
      if (pthread_create(&t[k], NULL, one, (void*)(long)(i + k)) != 0) {
        printf("FAIL thread %d did not start\n", i + k);
        return 1;
      }
    for (int k = 0; k < kAtOnce; k++) pthread_join(t[k], NULL);
  }
  printf("%d threads with %d different ids: %d wrong nice values, %d wrong names\n", kThreads, g_ids, g_wrong_nice, g_wrong_name);
  printf(g_wrong_nice || g_wrong_name ? "FAILED\n" : "ok\n");
  return g_wrong_nice || g_wrong_name;
}
