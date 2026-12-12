#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <netdb.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

void* __w32_pe_open(const char* utf8_path);
void* __w32_pe_symbol(void* module, const char* name);

typedef int(__attribute__((ms_abi)) * WsaGetLastErrorFn)(void);
typedef void(__attribute__((ms_abi)) * WsaSetLastErrorFn)(int);

static int g_failed;

static void expect(int ok, const char* what) {
  printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) g_failed = 1;
}

static int64_t now_ns(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

static int loopback_answer(const char* host, const char* service, int family, int* port) {
  struct addrinfo hints = {0}, *res = NULL;
  hints.ai_family = family;
  hints.ai_socktype = SOCK_STREAM;
  if (getaddrinfo(host, service, &hints, &res) != 0 || res == NULL) return 0;
  int good = 1;
  for (struct addrinfo* ai = res; ai; ai = ai->ai_next) {
    if (ai->ai_family == AF_INET) {
      const struct sockaddr_in* a = (const struct sockaddr_in*)ai->ai_addr;
      good &= ai->ai_addrlen == sizeof *a && a->sin_addr.s_addr == htonl(INADDR_LOOPBACK);
      *port = ntohs(a->sin_port);
    } else if (ai->ai_family == AF_INET6) {
      const struct sockaddr_in6* a = (const struct sockaddr_in6*)ai->ai_addr;
      good &= ai->ai_addrlen == sizeof *a && memcmp(&a->sin6_addr, &in6addr_loopback, sizeof a->sin6_addr) == 0;
      *port = ntohs(a->sin6_port);
    } else {
      good = 0;
    }
    good &= ai->ai_socktype == SOCK_STREAM;
  }
  freeaddrinfo(res);
  return good;
}

static void* hammer(void* arg) {
  int* bad = arg;
  for (int i = 0; i < 100; i++) {
    int port = 0;
    if (!loopback_answer("localhost", "8080", AF_UNSPEC, &port) || port != 8080) ++*bad;
  }
  return NULL;
}

static int compare(const void* a, const void* b) {
  const int64_t x = *(const int64_t*)a, y = *(const int64_t*)b;
  return x < y ? -1 : x > y;
}

struct slow_lookup {
  char name[32];
  double seconds;
};

static volatile int g_looking;

static void* keep_looking(void* arg) {
  (void)arg;
  while (g_looking) {
    int port = 0;
    loopback_answer("localhost", "8080", AF_UNSPEC, &port);
  }
  return NULL;
}

static void lookup_fd_is_a_socket(void) {
  char known[1024] = {0};
  DIR* d = opendir("/proc/self/fd");
  for (struct dirent* e; d && (e = readdir(d));) {
    const int fd = atoi(e->d_name);
    if (fd >= 0 && fd < 1024) known[fd] = 1;
  }
  if (d) closedir(d);
  g_looking = 1;
  pthread_t looker;
  pthread_create(&looker, NULL, keep_looking, NULL);
  int seen = 0, wrong = 0;
  for (const int64_t end = now_ns() + 3000000000LL; now_ns() < end && seen < 50;) {
    d = opendir("/proc/self/fd");
    for (struct dirent* e; d && (e = readdir(d));) {
      const int fd = atoi(e->d_name);
      if (e->d_name[0] == '.' || fd < 0 || fd >= 1024 || known[fd] || fd == dirfd(d)) continue;
      char path[64], link[128];
      snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
      struct stat st;
      const ssize_t n = readlink(path, link, sizeof link - 1);
      if (n <= 0 || fstat(fd, &st) != 0) continue;
      link[n] = 0;
      const int seekable = lseek(fd, 0, SEEK_CUR) >= 0 || errno != ESPIPE;
      seen++;
      if (strncmp(link, "socket:[", 8) != 0 || !S_ISSOCK(st.st_mode) || seekable) {
        if (!wrong) printf("     fd %d during a lookup: %s, mode %o, lseek %s\n", fd, link, (unsigned)st.st_mode, seekable ? "works" : "ESPIPE");
        wrong++;
      }
    }
    if (d) closedir(d);
  }
  g_looking = 0;
  pthread_join(looker, NULL);
  expect(seen > 0, "a lookup's fd was seen while lookups ran");
  expect(seen > 0 && wrong == 0, "it reads as a socket: socket:[N], S_IFSOCK, lseek ESPIPE");
}

static void* look_up(void* arg) {
  struct slow_lookup* s = arg;
  struct addrinfo* res = NULL;
  const int64_t start = now_ns();
  if (getaddrinfo(s->name, "443", NULL, &res) == 0) freeaddrinfo(res);
  s->seconds = (now_ns() - start) / 1e9;
  return NULL;
}

int main(void) {
  int port = 0;
  expect(loopback_answer("localhost", "443", AF_UNSPEC, &port) && port == 443, "localhost resolves to loopback with its port");
  expect(loopback_answer("localhost", "https", AF_INET, &port) && port == 443, "an ipv4-only lookup by service name");
  expect(loopback_answer("localhost", NULL, AF_INET6, &port) && port == 0, "an ipv6-only lookup without a service");

  struct addrinfo hints = {0}, *res = NULL;
  hints.ai_flags = AI_CANONNAME;
  hints.ai_family = AF_INET;
  int r = getaddrinfo("localhost", NULL, &hints, &res);
  expect(r == 0 && res && res->ai_canonname && res->ai_canonname[0], "AI_CANONNAME comes back");
  if (r == 0) freeaddrinfo(res);

  res = NULL;
  r = getaddrinfo("blox7-test.invalid", "80", NULL, &res);
  expect(r != 0 && res == NULL, "a name that does not exist fails");

  struct hostent* he = gethostbyname("localhost");
  expect(he && he->h_addrtype == AF_INET && he->h_length == 4 && he->h_addr_list[0] &&
             ((const struct in_addr*)he->h_addr_list[0])->s_addr == htonl(INADDR_LOOPBACK),
         "gethostbyname answers localhost");

  void* ws2 = __w32_pe_open("ws2_32.dll");
  WsaGetLastErrorFn get_error = (WsaGetLastErrorFn)__w32_pe_symbol(ws2, "WSAGetLastError");
  WsaSetLastErrorFn set_error = (WsaSetLastErrorFn)__w32_pe_symbol(ws2, "WSASetLastError");
  if (get_error && set_error) {
    set_error(0);
    res = NULL;
    r = getaddrinfo("blox7-test.invalid", "80", NULL, &res);
    const int error = get_error();
    printf("     windows error on this thread after the failed lookup: %d\n", error);
    expect(r != 0 && error != 0, "the lookup ran on the calling thread");
  } else {
    expect(0, "ws2_32 WSAGetLastError and WSASetLastError resolve");
  }

  int bad[8] = {0};
  pthread_t threads[8];
  for (int i = 0; i < 8; i++) pthread_create(&threads[i], NULL, hammer, &bad[i]);
  int total = 0;
  for (int i = 0; i < 8; i++) {
    pthread_join(threads[i], NULL);
    total += bad[i];
  }
  expect(total == 0, "800 lookups from 8 threads at once all come back right");

  enum { kRuns = 300 };
  static int64_t took[kRuns];
  for (int i = 0; i < kRuns; i++) {
    const int64_t start = now_ns();
    res = NULL;
    if (getaddrinfo("localhost", "443", NULL, &res) == 0) freeaddrinfo(res);
    took[i] = now_ns() - start;
  }
  qsort(took, kRuns, sizeof took[0], compare);
  printf("     getaddrinfo(localhost) p50 %.0f us p90 %.0f us\n", took[kRuns / 2] / 1e3, took[kRuns * 9 / 10] / 1e3);

  int pipe_fds[2];
  if (pipe(pipe_fds) == 0) {
    fflush(stdout);
    const int saved = dup(2);
    dup2(pipe_fds[1], 2);
    res = NULL;
    if (getaddrinfo("localhost", "443", NULL, &res) == 0) freeaddrinfo(res);
    enum { kSlow = 8 };
    struct slow_lookup slow[kSlow];
    pthread_t lookups[kSlow];
    for (int i = 0; i < kSlow; i++) {
      snprintf(slow[i].name, sizeof slow[i].name, "blox7nosuchhost%d", i);
      pthread_create(&lookups[i], NULL, look_up, &slow[i]);
    }
    int over = 0;
    for (int i = 0; i < kSlow; i++) {
      pthread_join(lookups[i], NULL);
      over += slow[i].seconds >= 1.2;
    }
    dup2(saved, 2);
    close(saved);
    close(pipe_fds[1]);
    char said[4096] = {0};
    size_t have = 0;
    for (ssize_t n; have < sizeof said - 1 && (n = read(pipe_fds[0], said + have, sizeof said - 1 - have)) > 0;) have += (size_t)n;
    close(pipe_fds[0]);
    int lines = 0;
    for (const char* at = said; (at = strstr(at, "  [dns] looking up blox7nosuchhost")) != NULL; at++) lines++;
    printf("     %d of %d single-label names took over 1.2 s, the log got %d lines:\n%s", over, kSlow, lines, said);
    expect(strstr(said, "localhost") == NULL, "a fast lookup is not logged");
    if (over > 0) {
      expect(lines > 0, "a lookup over a second is logged with its name");
    } else {
      printf("skip a lookup over a second is logged: none took that long here\n");
    }
    if (over > 5) {
      expect(lines <= 5, "no more than five slow lookups are logged");
    } else {
      printf("skip no more than five slow lookups are logged: only %d took over a second here\n", over);
    }
  } else {
    expect(0, "a pipe for stderr");
  }

  lookup_fd_is_a_socket();
  printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
