#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

static int g_failed, g_checks;

static void check(int ok, const char* what) {
  g_checks++;
  if (ok) return;
  g_failed++;
  printf("FAIL %s (errno %d %s)\n", what, errno, strerror(errno));
}

static double now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

static double cpu_ms(void) {
  struct rusage u;
  getrusage(RUSAGE_SELF, &u);
  return (double)(u.ru_utime.tv_sec + u.ru_stime.tv_sec) * 1e3 + (double)(u.ru_utime.tv_usec + u.ru_stime.tv_usec) / 1e3;
}

static struct sockaddr_in loopback(int port) {
  struct sockaddr_in a;
  memset(&a, 0, sizeof a);
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  a.sin_port = htons((uint16_t)port);
  return a;
}

static int port_of(int fd) {
  struct sockaddr_in a;
  socklen_t n = sizeof a;
  getsockname(fd, (struct sockaddr*)&a, &n);
  return ntohs(a.sin_port);
}

static int listener(void) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  struct sockaddr_in a = loopback(0);
  bind(fd, (struct sockaddr*)&a, sizeof a);
  listen(fd, 16);
  return fd;
}

static void tcp_pair(int out[2]) {
  int l = listener();
  struct sockaddr_in a = loopback(port_of(l));
  out[0] = socket(AF_INET, SOCK_STREAM, 0);
  check(connect(out[0], (struct sockaddr*)&a, sizeof a) == 0, "connect");
  out[1] = accept(l, NULL, NULL);
  check(out[1] >= 0, "accept");
  close(l);
}

static void udp_pair(int out[2], int pktinfo) {
  int one = 1;
  for (int i = 0; i < 2; i++) {
    struct sockaddr_in a = loopback(0);
    out[i] = socket(AF_INET, SOCK_DGRAM, 0);
    bind(out[i], (struct sockaddr*)&a, sizeof a);
    if (pktinfo) setsockopt(out[i], IPPROTO_IP, IP_PKTINFO, &one, sizeof one);
  }
  struct sockaddr_in to = loopback(port_of(out[0]));
  connect(out[1], (struct sockaddr*)&to, sizeof to);
}

enum { TCP, UDP, UDP_INFO, UNIX_STREAM, UNIX_DGRAM, UNIX_PACKETS, PIPE, KINDS };
static const char* const kKind[] = {"tcp", "udp", "udp with pktinfo", "unix stream", "unix datagrams", "unix packets", "pipe"};

static void make(int kind, int out[2]) {
  switch (kind) {
    case TCP: tcp_pair(out); break;
    case UDP: udp_pair(out, 0); break;
    case UDP_INFO: udp_pair(out, 1); break;
    case UNIX_STREAM: check(socketpair(AF_UNIX, SOCK_STREAM, 0, out) == 0, "socketpair"); break;
    case UNIX_DGRAM: check(socketpair(AF_UNIX, SOCK_DGRAM, 0, out) == 0, "socketpair"); break;
    case UNIX_PACKETS: check(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, out) == 0, "socketpair"); break;
    case PIPE: check(pipe(out) == 0, "pipe"); break;
  }
}

enum { RECV, RECVFROM, RECVMSG, READV, POLL, SELECT, EPOLL, ACCEPT };
struct job {
  int how, fd, error, revents;
  ssize_t got;
  char data[64];
  double began, ended;
  volatile int started, done;
  pthread_t thread;
};

static void* blocked(void* arg) {
  struct job* j = arg;
  struct iovec v = {j->data, sizeof j->data};
  char control[256];
  struct sockaddr_in from;
  socklen_t fromlen = sizeof from;
  struct msghdr m;
  memset(&m, 0, sizeof m);
  m.msg_iov = &v;
  m.msg_iovlen = 1;
  m.msg_control = control;
  m.msg_controllen = sizeof control;
  j->began = now_ms();
  j->started = 1;
  errno = 0;
  switch (j->how) {
    case RECV: j->got = recv(j->fd, j->data, sizeof j->data, 0); break;
    case RECVFROM: j->got = recvfrom(j->fd, j->data, sizeof j->data, 0, (struct sockaddr*)&from, &fromlen); break;
    case RECVMSG: j->got = recvmsg(j->fd, &m, 0); break;
    case READV: j->got = readv(j->fd, &v, 1); break;
    case ACCEPT: j->got = accept(j->fd, NULL, NULL); break;
    case POLL: {
      struct pollfd p = {j->fd, POLLIN, 0};
      j->got = poll(&p, 1, -1);
      j->revents = p.revents;
      break;
    }
    case SELECT: {
      fd_set rd;
      FD_ZERO(&rd);
      FD_SET(j->fd, &rd);
      j->got = select(j->fd + 1, &rd, NULL, NULL, NULL);
      break;
    }
    case EPOLL: {
      int ep = epoll_create1(0);
      struct epoll_event e = {.events = EPOLLIN, .data = {.fd = j->fd}}, out[1];
      epoll_ctl(ep, EPOLL_CTL_ADD, j->fd, &e);
      j->got = epoll_wait(ep, out, 1, -1);
      j->revents = (int)out[0].events;
      close(ep);
      break;
    }
  }
  j->error = errno;
  j->ended = now_ms();
  j->done = 1;
  return NULL;
}

static void begin(struct job* j, int how, int fd) {
  memset(j, 0, sizeof *j);
  j->how = how;
  j->fd = fd;
  pthread_create(&j->thread, NULL, blocked, j);
  while (!j->started) usleep(1000);
}

static int ends_within(struct job* j, int ms) {
  const double until = now_ms() + ms;
  while (!j->done && now_ms() < until) usleep(500);
  if (j->done) pthread_join(j->thread, NULL);
  return j->done;
}

static void data_wakes(void) {
  static const char* const kHow[] = {"recv", "recvfrom", "recvmsg", "readv", "poll", "select", "epoll"};
  for (int kind = 0; kind < KINDS; kind++) {
    for (int how = RECV; how <= EPOLL; how++) {
      if (kind == PIPE && how <= RECVMSG) continue;
      int p[2];
      char what[120];
      struct job j;
      make(kind, p);
      begin(&j, how, p[0]);
      usleep(60000);
      snprintf(what, sizeof what, "%s on %s stays blocked without data", kHow[how], kKind[kind]);
      check(!j.done, what);
      check(write(p[1], "hello", 5) == 5, "write");
      snprintf(what, sizeof what, "%s on %s ends when data comes (got %zd)", kHow[how], kKind[kind], j.got);
      check(ends_within(&j, 2000) && (how >= POLL ? j.got == 1 : j.got == 5 && !memcmp(j.data, "hello", 5)), what);
      close(p[0]);
      close(p[1]);
    }
  }
}

static void shutdown_wakes(void) {
  static const char* const kHow[] = {"recv", "recvfrom", "recvmsg", "readv", "poll", "select", "epoll", "accept"};
  double longest = 0;
  for (int side = SHUT_RD; side <= SHUT_RDWR; side += SHUT_RDWR) {
    for (int kind = 0; kind < KINDS; kind++) {
      if (kind == PIPE || kind == UDP || kind == UDP_INFO) continue;
      for (int how = RECV; how <= EPOLL; how++) {
        int p[2];
        char what[160];
        struct job j;
        make(kind, p);
        begin(&j, how, p[0]);
        usleep(30000);
        const double at = now_ms();
        const int r = shutdown(p[0], side);
        snprintf(what, sizeof what, "shutdown(%d) of %s", side, kKind[kind]);
        check(r == 0, what);
        const int ended = ends_within(&j, 3000);
        snprintf(what, sizeof what, "%s on %s ends when its socket is shut down (%s, got %zd, errno %d, %.1f ms)", kHow[how], kKind[kind], ended ? "ended" : "still blocked", j.got,
                 j.error, j.ended - at);
        check(ended && (how >= POLL ? j.got == 1 : j.got == 0) && j.ended - at < 200, what);
        if (j.ended - at > longest) longest = j.ended - at;
        close(p[0]);
        close(p[1]);
      }
    }
    int p[2];
    struct job j;
    udp_pair(p, 0);
    begin(&j, RECV, p[1]);
    usleep(30000);
    shutdown(p[1], SHUT_RDWR);
    check(ends_within(&j, 3000) && j.got == 0, "recv on a connected udp socket ends when it is shut down");
    close(p[0]);
    close(p[1]);
    int l = listener();
    for (int how = POLL; how <= ACCEPT; how++) {
      begin(&j, how, l);
      usleep(30000);
      const double at = now_ms();
      check(shutdown(l, SHUT_RDWR) == 0, "shutdown of a listener");
      const int ended = ends_within(&j, 3000);
      char what[160];
      snprintf(what, sizeof what, "%s on a listener ends when it is shut down (%s, got %zd, errno %d)", kHow[how], ended ? "ended" : "still blocked", j.got, j.error);
      check(ended && (how == ACCEPT ? j.got == -1 && j.error == EINVAL : j.got == 1), what);
      if (j.ended - at > longest) longest = j.ended - at;
      close(l);
      l = listener();
    }
    close(l);
  }
  printf("     longest time from shutdown to the end of the blocked call: %.1f ms\n", longest);
}

static void time_limits(void) {
  static const char* const kHow[] = {"recv", "recvfrom", "recvmsg", "readv"};
  struct timeval tv = {0, 200000};
  for (int kind = 0; kind < PIPE; kind++) {
    for (int how = RECV; how <= READV; how++) {
      int p[2];
      char what[160];
      struct job j;
      make(kind, p);
      setsockopt(p[0], SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
      begin(&j, how, p[0]);
      const int ended = ends_within(&j, 3000);
      const double took = j.ended - j.began;
      snprintf(what, sizeof what, "%s on %s gives up after 200 ms (%.1f ms, got %zd, errno %d)", kHow[how], kKind[kind], took, j.got, j.error);
      check(ended && j.got == -1 && j.error == EAGAIN && took > 195 && took < 300, what);
      if (!ended) break;
      begin(&j, how, p[0]);
      usleep(50000);
      write(p[1], "late", 4);
      check(ends_within(&j, 3000) && j.got == 4, "and still gets data that comes in time");
      close(p[0]);
      close(p[1]);
    }
  }
  int l = listener();
  struct job j;
  char what[160];
  setsockopt(l, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  begin(&j, ACCEPT, l);
  const int ended = ends_within(&j, 3000);
  snprintf(what, sizeof what, "accept gives up after 200 ms (%.1f ms, got %zd, errno %d)", j.ended - j.began, j.got, j.error);
  check(ended && j.got == -1 && j.error == EAGAIN && j.ended - j.began > 195 && j.ended - j.began < 300, what);
  close(l);
  static char block[65536];
  for (int kind = TCP; kind <= UNIX_STREAM; kind += UNIX_STREAM) {
    int p[2];
    ssize_t r = 0;
    long sent = 0;
    make(kind, p);
    setsockopt(p[0], SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    double at = now_ms();
    for (int i = 0; i < 2000; i++) {
      at = now_ms();
      r = send(p[0], block, sizeof block, MSG_NOSIGNAL);
      if (r > 0) sent += r;
      if (r != (ssize_t)sizeof block) break;
    }
    const int error = errno;
    const double took = now_ms() - at;
    snprintf(what, sizeof what, "send on %s gives up after 200 ms when nobody reads (%.1f ms, %zd, errno %d, %ld bytes before)", kKind[kind], took, r, error, sent);
    check((r > 0 || (r == -1 && error == EAGAIN)) && r < (ssize_t)sizeof block && took > 195 && took < 320, what);
    close(p[0]);
    close(p[1]);
  }
}

struct flow {
  int fd, pieces, pause_us;
  size_t size;
  long total;
  unsigned long long sum;
};

static void* sends_pieces(void* arg) {
  struct flow* w = arg;
  char piece[100];
  for (int i = 0; i < w->pieces; i++) {
    memset(piece, 'a' + i, sizeof piece);
    usleep((useconds_t)w->pause_us);
    if (send(w->fd, piece, w->size, MSG_NOSIGNAL) > 0) w->total += (long)w->size;
  }
  return NULL;
}

static void wait_for_all(void) {
  for (int kind = TCP; kind <= UNIX_STREAM; kind += UNIX_STREAM) {
    int p[2];
    char got[400], what[160];
    pthread_t t;
    make(kind, p);
    struct flow w = {p[1], 5, 30000, 60, 0, 0};
    pthread_create(&t, NULL, sends_pieces, &w);
    ssize_t r = recv(p[0], got, 300, MSG_WAITALL);
    pthread_join(t, NULL);
    snprintf(what, sizeof what, "MSG_WAITALL on %s waits for all of it (%zd of 300)", kKind[kind], r);
    check(r == 300 && got[0] == 'a' && got[60] == 'b' && got[299] == 'e', what);
    struct flow two = {p[1], 2, 20000, 60, 0, 0};
    pthread_create(&t, NULL, sends_pieces, &two);
    struct iovec v[3] = {{got, 7}, {got + 7, 50}, {got + 57, 200}};
    struct msghdr m;
    memset(&m, 0, sizeof m);
    m.msg_iov = v;
    m.msg_iovlen = 3;
    struct timeval tv = {0, 150000};
    setsockopt(p[0], SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    r = recvmsg(p[0], &m, MSG_WAITALL);
    pthread_join(t, NULL);
    snprintf(what, sizeof what, "and gives what it has when the time is up (%zd of 257)", r);
    check(r == 120 && got[59] == 'a' && got[60] == 'b' && got[119] == 'b', what);
    pthread_create(&t, NULL, sends_pieces, &two);
    pthread_join(t, NULL);
    shutdown(p[1], SHUT_WR);
    r = recv(p[0], got, 300, MSG_WAITALL);
    snprintf(what, sizeof what, "or when the other side ends (%zd of 300)", r);
    check(r == 120, what);
    close(p[0]);
    close(p[1]);
  }
}

static unsigned long long mix(unsigned long long sum, const unsigned char* data, size_t len) {
  for (size_t i = 0; i < len; i++) sum = (sum ^ data[i]) * 1099511628211ull;
  return sum;
}

static void* reads_all(void* arg) {
  struct flow* r = arg;
  static __thread unsigned char buf[70000];
  unsigned seed = 7;
  r->sum = 14695981039346656037ull;
  for (;;) {
    seed = seed * 1664525 + 1013904223;
    if (r->pause_us && !(seed >> 28)) usleep((useconds_t)r->pause_us);
    ssize_t n = read(r->fd, buf, 1 + (seed >> 8) % sizeof buf);
    if (n <= 0) break;
    r->sum = mix(r->sum, buf, (size_t)n);
    r->total += n;
  }
  return NULL;
}

static void big_sends(void) {
  const size_t size = 12 << 20;
  unsigned char* data = malloc(size);
  unsigned seed = 1;
  for (size_t i = 0; i < size; i++) data[i] = (unsigned char)((seed = seed * 1664525 + 1013904223) >> 24);
  const unsigned long long sum = mix(14695981039346656037ull, data, size);
  for (int kind = 0; kind < KINDS; kind++) {
    if (kind != TCP && kind != UNIX_STREAM && kind != PIPE) continue;
    for (int way = 0; way < 2; way++) {
      int p[2];
      char what[160];
      pthread_t t;
      make(kind, p);
      struct flow r = {p[0], 0, 2000, 0, 0, 0};
      pthread_create(&t, NULL, reads_all, &r);
      ssize_t sent = 0;
      if (way == 0) {
        sent = write(p[1], data, size);
      } else {
        struct iovec v[40];
        size_t at = 0;
        for (int i = 0; i < 40; i++) {
          v[i].iov_base = data + at;
          v[i].iov_len = i == 39 ? size - at : (size_t)(i * i * 131 % 600000);
          at += v[i].iov_len;
        }
        sent = writev(p[1], v, 40);
      }
      close(p[1]);
      pthread_join(t, NULL);
      snprintf(what, sizeof what, "%s of 12 MB into %s sends all of it (%zd sent, %ld read)", way ? "writev" : "write", kKind[kind], sent, r.total);
      check(sent == (ssize_t)size && r.total == (long)size && r.sum == sum, what);
      close(p[0]);
    }
  }
  free(data);
}

static void nonblocking(void) {
  static char block[65536];
  for (int kind = 0; kind < PIPE; kind++) {
    int p[2], on = 1, off = 0;
    char b[64], what[160];
    make(kind, p);
    double at = now_ms();
    ssize_t r = recv(p[0], b, sizeof b, MSG_DONTWAIT);
    snprintf(what, sizeof what, "MSG_DONTWAIT on %s", kKind[kind]);
    check(r == -1 && errno == EAGAIN && now_ms() - at < 50, what);
    fcntl(p[0], F_SETFL, fcntl(p[0], F_GETFL) | O_NONBLOCK);
    at = now_ms();
    r = recv(p[0], b, sizeof b, 0);
    snprintf(what, sizeof what, "O_NONBLOCK on %s", kKind[kind]);
    check(r == -1 && errno == EAGAIN && now_ms() - at < 50, what);
    ioctl(p[0], FIONBIO, &off);
    check(!(fcntl(p[0], F_GETFL) & O_NONBLOCK), "FIONBIO 0 takes O_NONBLOCK away");
    struct job j;
    begin(&j, RECV, p[0]);
    usleep(50000);
    snprintf(what, sizeof what, "recv on %s blocks again after FIONBIO 0", kKind[kind]);
    check(!j.done, what);
    write(p[1], "x", 1);
    check(ends_within(&j, 2000) && j.got == 1, what);
    ioctl(p[0], FIONBIO, &on);
    check(fcntl(p[0], F_GETFL) & O_NONBLOCK, "FIONBIO 1 sets O_NONBLOCK");
    if (kind == TCP || kind == UNIX_STREAM) {
      long sent = 0;
      int i = 0;
      for (; i < 2000; i++) {
        r = send(p[1], block, sizeof block, MSG_DONTWAIT | MSG_NOSIGNAL);
        if (r <= 0) break;
        sent += r;
      }
      snprintf(what, sizeof what, "send with MSG_DONTWAIT stops when %s is full (%ld bytes, errno %d)", kKind[kind], sent, errno);
      check(r == -1 && errno == EAGAIN && i > 0 && i < 2000, what);
    }
    close(p[0]);
    close(p[1]);
  }
  int l = listener(), c = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0), e = -1;
  socklen_t n = sizeof e;
  struct sockaddr_in a = loopback(port_of(l));
  int r = connect(c, (struct sockaddr*)&a, sizeof a);
  check(r == 0 || (r == -1 && errno == EINPROGRESS), "a connect that may not block says EINPROGRESS");
  struct pollfd p = {c, POLLOUT, 0};
  check(poll(&p, 1, 2000) == 1 && (p.revents & POLLOUT) && !getsockopt(c, SOL_SOCKET, SO_ERROR, &e, &n) && e == 0, "and is writable when it is there");
  fcntl(l, F_SETFL, O_NONBLOCK);
  p = (struct pollfd){l, POLLIN, 0};
  check(poll(&p, 1, 2000) == 1, "the listener sees it");
  int s = accept(l, NULL, NULL);
  check(s >= 0 && !(fcntl(s, F_GETFL) & O_NONBLOCK), "an accepted socket may block although its listener may not");
  struct job j;
  begin(&j, RECV, s);
  usleep(50000);
  check(!j.done, "and it does");
  close(c);
  check(ends_within(&j, 2000) && j.got == 0, "until the other side ends");
  close(s);
  check(accept(l, NULL, NULL) == -1 && errno == EAGAIN, "accept on a listener that may not block");
  const int port = port_of(l);
  close(l);
  a = loopback(port);
  c = socket(AF_INET, SOCK_STREAM, 0);
  check(connect(c, (struct sockaddr*)&a, sizeof a) == -1 && errno == ECONNREFUSED, "a connect to a closed port is refused");
  close(c);
  c = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
  r = connect(c, (struct sockaddr*)&a, sizeof a);
  check(r == -1 && errno == EINPROGRESS, "the same without blocking: EINPROGRESS");
  p = (struct pollfd){c, POLLOUT, 0};
  n = sizeof e;
  check(poll(&p, 1, 5000) == 1 && !getsockopt(c, SOL_SOCKET, SO_ERROR, &e, &n) && e == ECONNREFUSED, "then the error");
  close(c);
}

#define CROWD 24
static void only_the_right_one(void) {
  int p[CROWD][2];
  struct job j[CROWD];
  char what[160];
  for (int i = 0; i < CROWD; i++) {
    make(i % PIPE == UDP_INFO ? TCP : i % PIPE, p[i]);
    begin(&j[i], i % EPOLL, p[i][0]);
  }
  usleep(100000);
  const double cpu = cpu_ms(), at = now_ms();
  usleep(1000000);
  const double used = cpu_ms() - cpu, wall = now_ms() - at;
  snprintf(what, sizeof what, "%d blocked calls cost no processor time (%.1f ms in %.0f ms)", CROWD, used, wall);
  check(used < 60, what);
  for (int i = 0; i < CROWD; i += 3) {
    if (i % PIPE == UDP) continue;
    shutdown(p[i][0], SHUT_RDWR);
    snprintf(what, sizeof what, "the call on socket %d (%s) ends", i, kKind[i % PIPE]);
    check(ends_within(&j[i], 2000), what);
  }
  usleep(100000);
  for (int i = 0; i < CROWD; i++) {
    if (i % 3 == 0 && i % PIPE != UDP) continue;
    snprintf(what, sizeof what, "the call on socket %d (%s) goes on (got %zd)", i, kKind[i % PIPE], j[i].got);
    check(!j[i].done, what);
    write(p[i][1], "z", 1);
    snprintf(what, sizeof what, "and gets its data (%d, %s)", i, kKind[i % PIPE]);
    check(ends_within(&j[i], 2000) && j[i].got == 1, what);
  }
  for (int i = 0; i < CROWD; i++) {
    close(p[i][0]);
    close(p[i][1]);
  }
}

static void many_shutdowns(int rounds) {
  double longest = 0, all = 0;
  int bad = 0;
  char what[160];
  unsigned seed = 99;
  struct job other[4];
  int busy[4][2];
  for (int i = 0; i < 4; i++) {
    make(i ? UNIX_STREAM : TCP, busy[i]);
    begin(&other[i], i == 3 ? RECV : POLL + i, busy[i][0]);
  }
  for (int i = 0; i < rounds; i++) {
    int p[2];
    struct job j;
    seed = seed * 1664525 + 1013904223;
    make(i & 1 ? UNIX_STREAM : TCP, p);
    begin(&j, (int)(seed >> 28) % ACCEPT, p[0]);
    if (seed & 0x10000) usleep((seed >> 8) % 3000);
    const double at = now_ms();
    shutdown(p[0], seed & 0x20000 ? SHUT_RD : SHUT_RDWR);
    if (!ends_within(&j, 3000)) {
      bad++;
      break;
    }
    const double took = j.ended - at;
    all += took > 0 ? took : 0;
    if (took > longest) longest = took;
    close(p[0]);
    close(p[1]);
  }
  snprintf(what, sizeof what, "%d shutdowns under blocked calls: %d never ended", rounds, bad);
  check(!bad, what);
  printf("     %d shutdowns under a blocked call: %.2f ms on average, %.1f ms at most\n", rounds, all / rounds, longest);
  for (int i = 0; i < 4; i++) {
    check(!other[i].done, "the other blocked calls weren't disturbed");
    write(busy[i][1], "q", 1);
    check(ends_within(&other[i], 2000) && other[i].got == 1, "and get their data");
    close(busy[i][0]);
    close(busy[i][1]);
  }
}

static void many_objects(int rounds) {
  char what[160];
  int i;
  for (i = 0; i < rounds; i++) {
    int e = eventfd(0, 0), t = timerfd_create(CLOCK_MONOTONIC, 0), p = epoll_create1(0);
    const int bad = e < 0 || t < 0 || p < 0;
    if (e >= 0) close(e);
    if (t >= 0) close(t);
    if (p >= 0) close(p);
    if (bad) break;
  }
  snprintf(what, sizeof what, "%d times an eventfd, a timerfd and an epoll (stopped at %d)", rounds, i);
  check(i == rounds, what);
  for (i = 0; i < rounds; i++) {
    int p[2];
    char b;
    if (i & 1 ? pipe(p) : socketpair(AF_UNIX, SOCK_STREAM, 0, p)) break;
    if (write(p[1], "k", 1) != 1 || read(p[0], &b, 1) != 1) break;
    close(p[i >> 1 & 1]);
    close(p[!(i >> 1 & 1)]);
  }
  snprintf(what, sizeof what, "%d pipes and socket pairs one after the other (stopped at %d)", rounds, i);
  check(i == rounds, what);
}

int main(int argc, char** argv) {
  const int rounds = argc > 1 ? atoi(argv[1]) : 200, objects = argc > 2 ? atoi(argv[2]) : 2500;
  static const struct { const char* name; void (*run)(void); } parts[] = {
      {"data wakes blocked calls", data_wakes}, {"shutdown wakes blocked calls", shutdown_wakes}, {"time limits", time_limits}, {"MSG_WAITALL", wait_for_all},
      {"big sends", big_sends}, {"without blocking", nonblocking}, {"only the right one", only_the_right_one},
  };
  setvbuf(stdout, NULL, _IOLBF, 0);
  for (size_t i = 0; i < sizeof parts / sizeof parts[0]; i++) {
    const double at = now_ms();
    const int failed = g_failed;
    parts[i].run();
    printf("%s %s (%.0f ms)\n", g_failed == failed ? "ok  " : "BAD ", parts[i].name, now_ms() - at);
  }
  many_shutdowns(rounds);
  double at = now_ms();
  many_objects(objects);
  printf("     %d rounds of objects in %.0f ms\n", objects, now_ms() - at);
  printf("%d checks, %d failed\n%s\n", g_checks, g_failed, g_failed ? "FAILED" : "PASSED");
  return g_failed != 0;
}
