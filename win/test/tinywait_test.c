#define _GNU_SOURCE
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

void __w32_present_begin(void);
void __w32_frame_beat(void);

static int g_failed;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv;
static int64_t g_done_at;
static atomic_int g_stop;
static int64_t g_frame_ns;

static int64_t clock_ns(clockid_t clock) {
  struct timespec ts;
  clock_gettime(clock, &ts);
  return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static struct timespec at(int64_t ns) {
  return (struct timespec){ns / 1000000000, ns % 1000000000};
}

static void* render(void* arg) {
  (void)arg;
  int64_t next = clock_ns(CLOCK_MONOTONIC);
  while (!atomic_load(&g_stop)) {
    next += g_frame_ns;
    const struct timespec due = at(next);
    clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &due, NULL);
    __w32_present_begin();
    __w32_frame_beat();
    pthread_mutex_lock(&g_mu);
    g_done_at = clock_ns(CLOCK_MONOTONIC);
    pthread_cond_signal(&g_cv);
    pthread_mutex_unlock(&g_mu);
  }
  return NULL;
}

static int by_size(const void* a, const void* b) {
  const int64_t x = *(const int64_t*)a, y = *(const int64_t*)b;
  return (x > y) - (x < y);
}

enum { kRoom = 200000, kSpunTicks = 2500 };
static int64_t g_late[kRoom], g_reacted[kRoom];

typedef struct {
  double cpu, ticks, late_us, reacted_us;
} Loop;

static Loop scheduler(const char* name, int64_t tick_ns, int64_t frame_ns, int64_t last_part_ns) {
  pthread_t thread;
  atomic_store(&g_stop, 0);
  g_frame_ns = frame_ns;
  g_done_at = 0;
  if (frame_ns) pthread_create(&thread, NULL, render, NULL);
  const int64_t warm = clock_ns(CLOCK_MONOTONIC) + 300000000, end = warm + 1000000000;
  int64_t next = clock_ns(CLOCK_MONOTONIC) + tick_ns, cpu = 0, begin = 0, now;
  int ticks = 0, reactions = 0;
  pthread_mutex_lock(&g_mu);
  while ((now = clock_ns(CLOCK_MONOTONIC)) < end) {
    if (!begin && now >= warm) {
      begin = now;
      cpu = clock_ns(CLOCK_THREAD_CPUTIME_ID);
    }
    if (g_done_at) {
      if (begin && reactions < kRoom) g_reacted[reactions++] = now - g_done_at;
      g_done_at = 0;
    }
    if (now >= next) {
      if (begin && ticks < kRoom) g_late[ticks++] = now - next;
      next += ((now - next) / tick_ns + 1) * tick_ns;
    }
    if (last_part_ns) {
      const struct timespec early = at(next - last_part_ns - 1000000);
      while (clock_ns(CLOCK_MONOTONIC) < next - last_part_ns - 1000000) pthread_cond_timedwait(&g_cv, &g_mu, &early);
      while (clock_ns(CLOCK_MONOTONIC) < next - last_part_ns) {
      }
      g_done_at = 0;
    }
    const struct timespec due = at(next);
    while (!g_done_at && clock_ns(CLOCK_MONOTONIC) < next) pthread_cond_timedwait(&g_cv, &g_mu, &due);
  }
  Loop loop = {0};
  const double seconds = (double)(now - begin) / 1e9;
  loop.cpu = (double)(clock_ns(CLOCK_THREAD_CPUTIME_ID) - cpu) / 1e7 / seconds;
  loop.ticks = ticks / seconds;
  pthread_mutex_unlock(&g_mu);
  atomic_store(&g_stop, 1);
  if (frame_ns) pthread_join(thread, NULL);
  qsort(g_late, (size_t)ticks, sizeof *g_late, by_size);
  qsort(g_reacted, (size_t)reactions, sizeof *g_reacted, by_size);
  if (ticks) loop.late_us = (double)g_late[ticks / 2] / 1e3;
  if (reactions) loop.reacted_us = (double)g_reacted[reactions / 2] / 1e3;
  printf("%-46s %5.1f%% of a thread, %6.0f ticks/s, half of them within %6.1f us, a finished frame seen after "
         "%5.1f us\n", name, loop.cpu, loop.ticks, loop.late_us, loop.reacted_us);
  return loop;
}

static void expect(int good, const char* what) {
  printf("%s: %s\n", good ? "ok" : "FAIL", what);
  if (!good) g_failed = 1;
}

int main(void) {
  setvbuf(stdout, NULL, _IONBF, 0);
  pthread_condattr_t clock;
  pthread_condattr_init(&clock);
  pthread_condattr_setclock(&clock, CLOCK_MONOTONIC);
  pthread_cond_init(&g_cv, &clock);
  const char* cap = getenv("BLOX7_ROBLOX_FRAMERATE_CAP");
  const int unlimited = cap && atoi(cap) == 9999;
  printf("Roblox's frame cap: %s\n", cap ? cap : "none given");
  const Loop slow = scheduler("a tick every 0.1 ms, 125 fps", 100000, 8000000, 0);
  const Loop middle = scheduler("a tick every 0.1 ms, 400 fps", 100000, 2500000, 0);
  const Loop fast = scheduler("a tick every 0.1 ms, 2000 fps", 100000, 500000, 0);
  const Loop idle = scheduler("a tick every 0.1 ms, no frames any more", 100000, 0, 0);
  const Loop capped = scheduler("a tick every 4.17 ms, 125 fps", 4166667, 8000000, 0);
  const Loop rest = scheduler("the same, waiting from 0.15 ms before the tick", 4166667, 8000000, 150000);
  if (unlimited) {
    expect(slow.cpu < 30, "waiting costs little at 125 fps");
    expect(middle.cpu < 40, "waiting costs little at 400 fps");
    expect(idle.cpu < 30, "waiting costs little without frames");
    expect(middle.ticks > 800, "no tick is longer than a frame at 400 fps");
  } else {
    expect(slow.ticks > kSpunTicks && middle.ticks > kSpunTicks && slow.late_us < 50,
           "short waits stay exact with a frame cap");
  }
  expect(fast.ticks > kSpunTicks && fast.late_us < 50, "short waits stay exact at 2000 fps");
  expect(capped.late_us < 1000, "a tick of 4.17 ms is on time");
  expect(rest.late_us < 50, "the short rest of a longer tick stays exact");
  expect(slow.reacted_us < 200 && middle.reacted_us < 200 && fast.reacted_us < 200,
         "a finished frame ends the wait at once");
  printf(g_failed ? "FAILED\n" : "PASS\n");
  return g_failed;
}
