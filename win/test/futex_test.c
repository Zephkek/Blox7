#define _GNU_SOURCE
#include <errno.h>
#include <linux/futex.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

static int64_t now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static _Thread_local uint64_t t_seed;
static uint64_t rnd(void) {
  t_seed ^= t_seed << 13;
  t_seed ^= t_seed >> 7;
  t_seed ^= t_seed << 17;
  return t_seed;
}

static int g_fail;
#define CHECK(cond, ...)                 \
  do {                                   \
    if (!(cond)) {                       \
      printf("FAIL: " __VA_ARGS__);      \
      printf("\n");                      \
      g_fail = 1;                        \
    }                                    \
  } while (0)

static long futex(void* addr, int op, int val, const struct timespec* ts, void* addr2, int val3) {
  return syscall(SYS_futex, addr, op, val, ts, addr2, val3);
}

typedef struct {
  _Alignas(64) atomic_int word;
  atomic_ullong posts, takes;
} Sem;

static void post(Sem* s) {
  atomic_fetch_add(&s->posts, 1);
  if (atomic_fetch_add(&s->word, 1) == 0) futex(&s->word, FUTEX_WAKE | FUTEX_PRIVATE_FLAG, 1, NULL, NULL, 0);
}

static int take(Sem* s, int mode, int64_t give_up_at) {
  for (;;) {
    int x = atomic_load(&s->word);
    while (x != 0) {
      if (atomic_compare_exchange_weak(&s->word, &x, x - 1)) {
        atomic_fetch_add(&s->takes, 1);
        return 1;
      }
    }
    if (now_ns() > give_up_at) return 0;
    if (mode == 0) {
      struct timespec rel = {0, 2000000 + (long)(rnd() % 3000000)};
      futex(&s->word, FUTEX_WAIT | FUTEX_PRIVATE_FLAG, 0, &rel, NULL, 0);
    } else if (mode == 1) {
      struct timespec ts;
      clock_gettime(CLOCK_MONOTONIC, &ts);
      ts.tv_nsec += 1000000 + (long)(rnd() % 4000000);
      if (ts.tv_nsec >= 1000000000) {
        ts.tv_nsec -= 1000000000;
        ts.tv_sec++;
      }
      futex(&s->word, FUTEX_WAIT_BITSET | FUTEX_PRIVATE_FLAG, 0, &ts, NULL, -1);
    } else {
      struct timespec rel = {0, 20000000};
      futex(&s->word, FUTEX_WAIT | FUTEX_PRIVATE_FLAG, 0, mode == 3 ? &rel : NULL, NULL, 0);
    }
  }
}

enum { kThreads = 24, kRing = 24 };
static Sem g_ring[kRing];
static atomic_int g_stop;
static atomic_ullong g_hops;

static void* ring_thread(void* arg) {
  const int me = (int)(intptr_t)arg;
  t_seed = 0x9e3779b97f4a7c15ull * (uint64_t)(me + 1);
  for (;;) {
    const int got = take(&g_ring[me], me % 4, INT64_MAX);
    (void)got;
    if (atomic_load(&g_stop)) {
      post(&g_ring[(me + 1) % kRing]);
      return NULL;
    }
    atomic_fetch_add(&g_hops, 1);
    if ((rnd() & 255) == 0) sched_yield();
    post(&g_ring[(me + 1) % kRing]);
  }
}

static void ring(double seconds, int tokens) {
  pthread_t t[kRing];
  for (int i = 0; i < kRing; i++) pthread_create(&t[i], NULL, ring_thread, (void*)(intptr_t)i);
  for (int i = 0; i < tokens; i++) post(&g_ring[(i * 7) % kRing]);
  const int64_t end = now_ns() + (int64_t)(seconds * 1e9);
  unsigned long long last = 0;
  while (now_ns() < end) {
    usleep(200000);
    const unsigned long long hops = atomic_load(&g_hops);
    CHECK(hops != last, "ring stopped moving at %llu hops", hops);
    if (hops == last) break;
    last = hops;
  }
  atomic_store(&g_stop, 1);
  for (int i = 0; i < kRing; i++) post(&g_ring[i]);
  for (int i = 0; i < kRing; i++) pthread_join(t[i], NULL);
  unsigned long long posts = 0, takes = 0, left = 0;
  for (int i = 0; i < kRing; i++) {
    posts += atomic_load(&g_ring[i].posts);
    takes += atomic_load(&g_ring[i].takes);
    left += (unsigned long long)atomic_load(&g_ring[i].word);
  }
  CHECK(posts == takes + left, "ring lost a token: %llu posts, %llu takes, %llu left", posts, takes, left);
  printf("ring: %llu hops with %d tokens over %d threads, %llu posts = %llu takes + %llu left\n", atomic_load(&g_hops), tokens,
         kRing, posts, takes, left);
  atomic_store(&g_stop, 0);
}

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;
static long g_queue, g_produced, g_consumed;
static int g_done;

static void* consumer(void* arg) {
  t_seed = 0xabcdef1234567ull * (uint64_t)((intptr_t)arg + 1);
  long mine = 0;
  pthread_mutex_lock(&g_mu);
  for (;;) {
    while (g_queue == 0 && !g_done) {
      if (rnd() & 1) {
        pthread_cond_wait(&g_cv, &g_mu);
      } else {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 1000000 + (long)(rnd() % 3000000);
        if (ts.tv_nsec >= 1000000000) {
          ts.tv_nsec -= 1000000000;
          ts.tv_sec++;
        }
        pthread_cond_timedwait(&g_cv, &g_mu, &ts);
      }
    }
    if (g_queue == 0 && g_done) break;
    g_queue--;
    g_consumed++;
    mine++;
  }
  pthread_mutex_unlock(&g_mu);
  return (void*)mine;
}

static void condvar(double seconds) {
  enum { kConsumers = 16 };
  pthread_t t[kConsumers];
  for (int i = 0; i < kConsumers; i++) pthread_create(&t[i], NULL, consumer, (void*)(intptr_t)i);
  t_seed = 12345;
  const int64_t end = now_ns() + (int64_t)(seconds * 1e9);
  while (now_ns() < end) {
    const int n = 1 + (int)(rnd() % 8);
    pthread_mutex_lock(&g_mu);
    g_queue += n;
    g_produced += n;
    pthread_mutex_unlock(&g_mu);
    if (rnd() & 1) {
      pthread_cond_broadcast(&g_cv);
    } else {
      for (int i = 0; i < n; i++) pthread_cond_signal(&g_cv);
    }
    if ((rnd() & 63) == 0) usleep((useconds_t)(rnd() % 300));
  }
  pthread_mutex_lock(&g_mu);
  g_done = 1;
  pthread_mutex_unlock(&g_mu);
  pthread_cond_broadcast(&g_cv);
  long total = 0;
  for (int i = 0; i < kConsumers; i++) {
    void* r;
    pthread_join(t[i], &r);
    total += (long)r;
  }
  CHECK(total == g_produced && g_consumed == g_produced, "condvar: produced %ld, consumed %ld (%ld)", g_produced, g_consumed, total);
  printf("condvar: %ld items through 16 consumers\n", g_produced);
}

static atomic_int g_gate, g_gate2;
static atomic_int g_parked, g_released;

static void* gate_waiter(void* arg) {
  (void)arg;
  atomic_fetch_add(&g_parked, 1);
  while (atomic_load(&g_gate) == 0) {
    if (futex(&g_gate, FUTEX_WAIT | FUTEX_PRIVATE_FLAG, 0, NULL, NULL, 0) == 0 || errno != EAGAIN) {
      if (atomic_load(&g_gate) == 0 && atomic_load(&g_gate2) != 0) break;
    }
  }
  atomic_fetch_add(&g_released, 1);
  return NULL;
}

static void requeue(void) {
  enum { kWaiters = 12 };
  for (int round = 0; round < 200; round++) {
    pthread_t t[kWaiters];
    atomic_store(&g_gate, 0);
    atomic_store(&g_gate2, 0);
    atomic_store(&g_parked, 0);
    atomic_store(&g_released, 0);
    for (int i = 0; i < kWaiters; i++) pthread_create(&t[i], NULL, gate_waiter, NULL);
    while (atomic_load(&g_parked) < kWaiters) sched_yield();
    usleep(2000);
    const long moved = futex(&g_gate, FUTEX_CMP_REQUEUE | FUTEX_PRIVATE_FLAG, 2, (void*)(intptr_t)100, &g_gate2, 0);
    CHECK(moved >= 0, "requeue failed: %d", errno);
    atomic_store(&g_gate2, 1);
    atomic_store(&g_gate, 1);
    futex(&g_gate2, FUTEX_WAKE | FUTEX_PRIVATE_FLAG, 1000, NULL, NULL, 0);
    futex(&g_gate, FUTEX_WAKE | FUTEX_PRIVATE_FLAG, 1000, NULL, NULL, 0);
    for (int i = 0; i < kWaiters; i++) pthread_join(t[i], NULL);
    CHECK(atomic_load(&g_released) == kWaiters, "requeue round %d released %d of %d", round, atomic_load(&g_released), kWaiters);
  }
  printf("requeue: 200 rounds of 12 waiters\n");
}

static void bitsets(void) {
  static atomic_int word;
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  ts.tv_nsec += 3000000;
  if (ts.tv_nsec >= 1000000000) {
    ts.tv_nsec -= 1000000000;
    ts.tv_sec++;
  }
  const int64_t a = now_ns();
  long r = futex(&word, FUTEX_WAIT_BITSET | FUTEX_PRIVATE_FLAG, 0, &ts, NULL, 1);
  const int64_t waited = now_ns() - a;
  CHECK(r == -1 && errno == ETIMEDOUT, "timed bitset wait: r=%ld errno=%d", r, errno);
  CHECK(waited >= 2900000 && waited < 60000000, "timed bitset wait took %lld ns", (long long)waited);
  r = futex(&word, FUTEX_WAIT | FUTEX_PRIVATE_FLAG, 5, NULL, NULL, 0);
  CHECK(r == -1 && errno == EAGAIN, "changed word: r=%ld errno=%d", r, errno);
  r = futex(&word, FUTEX_WAKE | FUTEX_PRIVATE_FLAG, 10, NULL, NULL, 0);
  CHECK(r == 0, "wake with nobody: %ld", r);
  r = futex(&word, FUTEX_WAIT_BITSET | FUTEX_PRIVATE_FLAG, 0, NULL, NULL, 0);
  CHECK(r == -1 && errno == EINVAL, "zero bitset: r=%ld errno=%d", r, errno);
  printf("bitsets: timeouts and errors as linux has them\n");
}

static sem_t g_sem_a, g_sem_b;
static void* sem_pong(void* arg) {
  const long rounds = (long)arg;
  for (long i = 0; i < rounds; i++) {
    sem_wait(&g_sem_a);
    sem_post(&g_sem_b);
  }
  return NULL;
}

static void semaphores(void) {
  sem_init(&g_sem_a, 0, 0);
  sem_init(&g_sem_b, 0, 0);
  const long rounds = 300000;
  pthread_t t;
  pthread_create(&t, NULL, sem_pong, (void*)rounds);
  const int64_t a = now_ns();
  for (long i = 0; i < rounds; i++) {
    sem_post(&g_sem_a);
    sem_wait(&g_sem_b);
  }
  pthread_join(t, NULL);
  printf("semaphores: %ld round trips, %.2f us each\n", rounds, (now_ns() - a) / 1e3 / rounds);
}

static atomic_int g_crowd_word, g_crowd_in, g_crowd_out;

static void* crowd_waiter(void* arg) {
  struct timespec patience = {20, 0};
  atomic_fetch_add(&g_crowd_in, 1);
  while (atomic_load(&g_crowd_word) == 0)
    futex(&g_crowd_word, FUTEX_WAIT | FUTEX_PRIVATE_FLAG, 0, arg ? &patience : NULL, NULL, 0);
  atomic_fetch_add(&g_crowd_out, 1);
  return NULL;
}

static void crowd(int count, int timed) {
  static pthread_t t[1100];
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, 64 * 1024);
  atomic_store(&g_crowd_word, 0);
  atomic_store(&g_crowd_in, 0);
  atomic_store(&g_crowd_out, 0);
  int made = 0;
  for (; made < count; made++)
    if (pthread_create(&t[made], &attr, crowd_waiter, timed ? (void*)1 : NULL) != 0) break;
  while (atomic_load(&g_crowd_in) < made) usleep(1000);
  usleep(200000);
  atomic_store(&g_crowd_word, 1);
  const int64_t a = now_ns();
  const long woken = futex(&g_crowd_word, FUTEX_WAKE | FUTEX_PRIVATE_FLAG, 0x7fffffff, NULL, NULL, 0);
  for (int i = 0; i < made; i++) pthread_join(t[i], NULL);
  const int64_t took = now_ns() - a;
  CHECK(made == count, "crowd: only %d of %d threads started", made, count);
  CHECK(atomic_load(&g_crowd_out) == made, "crowd: %d of %d waiters came back", atomic_load(&g_crowd_out), made);
  CHECK(took < 10000000000ll, "crowd: the broadcast took %.1f s to bring every %s waiter back", took / 1e9, timed ? "timed" : "untimed");
  printf("crowd: %d %s waiters on one word, %ld woken by one broadcast, all back in %.1f ms\n", made,
         timed ? "timed" : "untimed", woken, took / 1e6);
}

static _Alignas(64) atomic_int g_round;
static _Alignas(64) atomic_int g_answered;
static atomic_int g_rounds_over;

static void* round_waiter(void* arg) {
  const int waiters = (int)(intptr_t)arg;
  int seen = 0;
  for (;;) {
    int now;
    while ((now = atomic_load(&g_round)) == seen) futex(&g_round, FUTEX_WAIT | FUTEX_PRIVATE_FLAG, seen, NULL, NULL, 0);
    seen = now;
    if (atomic_load(&g_rounds_over)) return NULL;
    if (atomic_fetch_add(&g_answered, 1) + 1 == waiters) futex(&g_answered, FUTEX_WAKE | FUTEX_PRIVATE_FLAG, 1, NULL, NULL, 0);
  }
}

static void broadcast(void) {
  enum { kWaiters = 40, kRounds = 2000 };
  pthread_t t[kWaiters];
  for (int i = 0; i < kWaiters; i++) pthread_create(&t[i], NULL, round_waiter, (void*)(intptr_t)kWaiters);
  usleep(100000);
  const int64_t a = now_ns();
  int rounds = 0;
  for (; rounds < kRounds && now_ns() - a < 30000000000ll; rounds++) {
    atomic_store(&g_answered, 0);
    atomic_fetch_add(&g_round, 1);
    futex(&g_round, FUTEX_WAKE | FUTEX_PRIVATE_FLAG, 0x7fffffff, NULL, NULL, 0);
    int answered;
    while ((answered = atomic_load(&g_answered)) != kWaiters)
      futex(&g_answered, FUTEX_WAIT | FUTEX_PRIVATE_FLAG, answered, NULL, NULL, 0);
  }
  const int64_t took = now_ns() - a;
  atomic_store(&g_rounds_over, 1);
  atomic_fetch_add(&g_round, 1);
  futex(&g_round, FUTEX_WAKE | FUTEX_PRIVATE_FLAG, 0x7fffffff, NULL, NULL, 0);
  for (int i = 0; i < kWaiters; i++) pthread_join(t[i], NULL);
  CHECK(rounds == kRounds, "broadcast: only %d of %d rounds in 30 s", rounds, kRounds);
  printf("broadcast: %d rounds to %d waiters that wait again at once, %.1f us a round\n", rounds, kWaiters,
         took / 1e3 / (rounds ? rounds : 1));
}

static atomic_int g_hand;

static void* hand_back(void* arg) {
  const long rounds = (long)arg;
  for (long i = 0; i < rounds; i++) {
    while (atomic_load(&g_hand) != 1) futex(&g_hand, FUTEX_WAIT | FUTEX_PRIVATE_FLAG, 0, NULL, NULL, 0);
    atomic_store(&g_hand, 0);
    futex(&g_hand, FUTEX_WAKE | FUTEX_PRIVATE_FLAG, 1, NULL, NULL, 0);
  }
  return NULL;
}

static void handoff(void) {
  for (int delay_us = 0; delay_us <= 200; delay_us = delay_us ? delay_us * 10 : 2) {
    const long rounds = delay_us >= 200 ? 2000 : 20000;
    pthread_t t;
    pthread_create(&t, NULL, hand_back, (void*)rounds);
    const int64_t a = now_ns();
    for (long i = 0; i < rounds; i++) {
      const int64_t until = now_ns() + delay_us * 1000;
      while (now_ns() < until) {
      }
      atomic_store(&g_hand, 1);
      futex(&g_hand, FUTEX_WAKE | FUTEX_PRIVATE_FLAG, 1, NULL, NULL, 0);
      while (atomic_load(&g_hand) != 0) futex(&g_hand, FUTEX_WAIT | FUTEX_PRIVATE_FLAG, 1, NULL, NULL, 0);
    }
    pthread_join(t, NULL);
    printf("handoff after %3d us: %.2f us a round trip beyond the delay\n", delay_us,
           (now_ns() - a) / 1e3 / rounds - delay_us);
  }
}

enum { kQueue = 6 };
static atomic_int g_line, g_line_in, g_line_out;
static int g_line_order[kQueue];

static void* line_waiter(void* arg) {
  struct timespec patience = {20, 0};
  const int me = (int)(intptr_t)arg;
  atomic_fetch_add(&g_line_in, 1);
  futex(&g_line, FUTEX_WAIT | FUTEX_PRIVATE_FLAG, 0, me % 2 ? &patience : NULL, NULL, 0);
  g_line_order[atomic_fetch_add(&g_line_out, 1)] = me;
  return NULL;
}

static void in_line(void) {
  pthread_t t[kQueue];
  atomic_store(&g_line_out, 0);
  for (int i = 0; i < kQueue; i++) {
    atomic_store(&g_line_in, 0);
    pthread_create(&t[i], NULL, line_waiter, (void*)(intptr_t)i);
    while (!atomic_load(&g_line_in)) usleep(1000);
    usleep(20000);
  }
  int right = 1;
  for (int i = 0; i < kQueue; i++) {
    const long woken = futex(&g_line, FUTEX_WAKE | FUTEX_PRIVATE_FLAG, 1, NULL, NULL, 0);
    for (int k = 0; atomic_load(&g_line_out) <= i && k < 2000; k++) usleep(1000);
    right &= woken == 1 && atomic_load(&g_line_out) == i + 1 && g_line_order[i] == i;
  }
  CHECK(right, "line: waiters came back as %d %d %d %d %d %d, not in the order they came", g_line_order[0], g_line_order[1],
        g_line_order[2], g_line_order[3], g_line_order[4], g_line_order[5]);
  if (atomic_load(&g_line_out) == kQueue)
    for (int i = 0; i < kQueue; i++) pthread_join(t[i], NULL);
  printf("line: %d waiters, one wake each, %s\n", kQueue, right ? "longest wait first" : "wrong order");
}

static pthread_mutex_t g_busy = PTHREAD_MUTEX_INITIALIZER;
static atomic_int g_busy_stop;
static atomic_llong g_busy_longest;

static void burn(int64_t ns) {
  const int64_t end = now_ns() + ns;
  while (now_ns() < end) {
  }
}

static void* busy_user(void* arg) {
  int* turns = arg;
  while (!atomic_load(&g_busy_stop)) {
    const int64_t start = now_ns();
    pthread_mutex_lock(&g_busy);
    const int64_t waited = now_ns() - start;
    if (waited > atomic_load(&g_busy_longest)) atomic_store(&g_busy_longest, waited);
    burn(5000);
    pthread_mutex_unlock(&g_busy);
    ++*turns;
    burn(5000);
  }
  return NULL;
}

static void busy_lock(void) {
  enum { kUsers = 16 };
  pthread_t t[kUsers];
  int turns[kUsers] = {0}, least = 1 << 30, most = 0;
  for (int i = 0; i < kUsers; i++) pthread_create(&t[i], NULL, busy_user, &turns[i]);
  usleep(2000000);
  atomic_store(&g_busy_stop, 1);
  for (int i = 0; i < kUsers; i++) {
    pthread_join(t[i], NULL);
    least = turns[i] < least ? turns[i] : least;
    most = turns[i] > most ? turns[i] : most;
  }
  CHECK(least * 20 > most, "busy lock: one thread got it %d times while another got it %d times", least, most);
  printf("busy lock: %d threads, %d to %d turns each, longest wait %.1f ms\n", kUsers, least, most, atomic_load(&g_busy_longest) / 1e6);
}

int main(int argc, char** argv) {
  const double seconds = argc > 1 ? atof(argv[1]) : 3;
  bitsets();
  semaphores();
  handoff();
  ring(seconds, 1);
  ring(seconds, 6);
  ring(seconds, 40);
  condvar(seconds);
  requeue();
  broadcast();
  crowd(200, 1);
  crowd(1100, 0);
  in_line();
  busy_lock();
  printf(g_fail ? "FAILED\n" : "all futex checks passed\n");
  return g_fail;
}
