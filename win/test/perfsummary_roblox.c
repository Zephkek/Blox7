#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

static char g_from[1 << 18], g_to[1 << 18];
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_never = PTHREAD_COND_INITIALIZER;
static int g_pipe[2] = {-1, -1}, g_feed[2] = {-1, -1};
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

static void* feed(void* ms) {
  for (;;) {
    roblox_sleep(*(double*)ms);
    if (write(g_feed[1], "x", 1) != 1) return NULL;
  }
}

void roblox_read(double ms) {
  static double every;
  char byte;
  if (g_feed[0] < 0) {
    pthread_t thread;
    every = ms;
    if (pipe(g_feed) != 0 || pthread_create(&thread, NULL, feed, &every) != 0) return;
  }
  if (read(g_feed[0], &byte, 1) != 1) return;
}

static const unsigned char kLoop[] = {0x48, 0x89, 0xf8, 0x48, 0x31, 0xc9, 0x48, 0xff, 0xc1, 0x48, 0x01, 0xc8,
                                      0x48, 0x81, 0xf9, 0x00, 0x00, 0x01, 0x00, 0x75, 0xf1, 0xc3};

void roblox_jit(double ms) {
  static unsigned long (*code)(unsigned long);
  if (!code) {
    void* page = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (page == MAP_FAILED) return;
    memcpy(page, kLoop, sizeof kLoop);
    code = (unsigned long (*)(unsigned long))page;
  }
  const double end = now_ms() + ms;
  while (now_ms() < end) g_roblox_sink += code(g_roblox_sink);
}

void roblox_call(unsigned long (*code)(unsigned long), double ms) {
  const double end = now_ms() + ms;
  while (now_ms() < end) g_roblox_sink += code(g_roblox_sink);
}

static pthread_mutex_t g_hand_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_hand_cv = PTHREAD_COND_INITIALIZER;
static int g_hand_asked, g_hand_done;
static double g_hand_ms;

static void* hand_worker(void* unused) {
  (void)unused;
  for (;;) {
    pthread_mutex_lock(&g_hand_lock);
    while (!g_hand_asked) pthread_cond_wait(&g_hand_cv, &g_hand_lock);
    g_hand_asked = 0;
    pthread_mutex_unlock(&g_hand_lock);
    const double end = now_ms() + g_hand_ms;
    while (now_ms() < end) {
      char text[4096];
      const int fd = open("/proc/self/maps", O_RDONLY);
      while (fd >= 0 && read(fd, text, sizeof text) > 0) {
      }
      if (fd >= 0) close(fd);
    }
    pthread_mutex_lock(&g_hand_lock);
    g_hand_done = 1;
    pthread_cond_broadcast(&g_hand_cv);
    pthread_mutex_unlock(&g_hand_lock);
  }
  return NULL;
}

void roblox_handoff(double ms) {
  static pthread_t worker;
  if (!worker) {
    g_hand_ms = ms;
    if (pthread_create(&worker, NULL, hand_worker, NULL) != 0) return;
  }
  pthread_mutex_lock(&g_hand_lock);
  g_hand_done = 0;
  g_hand_asked = 1;
  pthread_cond_broadcast(&g_hand_cv);
  while (!g_hand_done) pthread_cond_wait(&g_hand_cv, &g_hand_lock);
  pthread_mutex_unlock(&g_hand_lock);
}

static pthread_mutex_t g_ping_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_ping_cv = PTHREAD_COND_INITIALIZER;
static int g_ping_turn;
static double g_ping_ms;

static void* ping_side(void* side) {
  const int me = side != NULL;
  for (;;) {
    pthread_mutex_lock(&g_ping_lock);
    while (g_ping_turn != me) pthread_cond_wait(&g_ping_cv, &g_ping_lock);
    pthread_mutex_unlock(&g_ping_lock);
    roblox_spin(g_ping_ms);
    pthread_mutex_lock(&g_ping_lock);
    g_ping_turn = !me;
    pthread_cond_broadcast(&g_ping_cv);
    pthread_mutex_unlock(&g_ping_lock);
  }
  return NULL;
}

void roblox_pingpong(double ms) {
  static int started;
  if (started) return;
  started = 1;
  g_ping_ms = ms;
  pthread_t a, b;
  pthread_create(&a, NULL, ping_side, NULL);
  pthread_create(&b, NULL, ping_side, &g_ping_ms);
}

void roblox_join(double ms) {
  pthread_t thread;
  if (pthread_create(&thread, NULL, nap, &ms) == 0) pthread_join(thread, NULL);
}
