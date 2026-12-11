#include <poll.h>
#include <pthread.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static char g_from[1 << 18], g_to[1 << 18];
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_never = PTHREAD_COND_INITIALIZER;
static int g_pipe[2] = {-1, -1};
volatile unsigned long g_roblox_sink;

static double now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static struct timespec after_ms(clockid_t clock, double ms) {
  struct timespec t;
  clock_gettime(clock, &t);
  const long long at = t.tv_sec * 1000000000LL + t.tv_nsec + (long long)(ms * 1e6);
  t.tv_sec = (time_t)(at / 1000000000);
  t.tv_nsec = (long)(at % 1000000000);
  return t;
}

void roblox_spin(double ms) {
  const double end = now_ms() + ms;
  while (now_ms() < end) {
    for (unsigned long i = 0; i < 20000; i++) g_roblox_sink += i * 7;
  }
}

void roblox_copy(double ms) {
  const double end = now_ms() + ms;
  while (now_ms() < end) {
    memcpy(g_to, g_from, sizeof g_to);
    memcpy(g_from, g_to, sizeof g_from);
  }
}

void roblox_sleep(double ms) {
  const long long ns = (long long)(ms * 1e6);
  struct timespec t = {(time_t)(ns / 1000000000), (long)(ns % 1000000000)};
  nanosleep(&t, NULL);
}

void roblox_pace(double fps) {
  static struct timespec next;
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  const long long period = (long long)(1e9 / fps);
  long long at = next.tv_sec * 1000000000LL + next.tv_nsec + period;
  const long long current = now.tv_sec * 1000000000LL + now.tv_nsec;
  if (at < current) at = current;
  next.tv_sec = (time_t)(at / 1000000000);
  next.tv_nsec = (long)(at % 1000000000);
  clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
}

void roblox_wait(double ms) {
  const struct timespec until = after_ms(CLOCK_REALTIME, ms);
  pthread_mutex_lock(&g_lock);
  pthread_cond_timedwait(&g_never, &g_lock, &until);
  pthread_mutex_unlock(&g_lock);
}

void roblox_poll(double ms) {
  if (g_pipe[0] < 0 && pipe(g_pipe) != 0) return;
  struct pollfd idle = {g_pipe[0], POLLIN, 0};
  poll(&idle, 1, (int)ms);
}

static void* nap(void* ms) {
  roblox_sleep(*(double*)ms);
  return NULL;
}

void roblox_join(double ms) {
  pthread_t thread;
  if (pthread_create(&thread, NULL, nap, &ms) == 0) pthread_join(thread, NULL);
}
