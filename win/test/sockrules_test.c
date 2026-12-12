#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static int g_failed;

static void check(int ok, const char* what) {
  printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) g_failed = 1;
}

static double ms_of(clockid_t clock) {
  struct timespec t;
  clock_gettime(clock, &t);
  return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static double now_ms(void) { return ms_of(CLOCK_MONOTONIC); }
static double cpu_ms(void) { return ms_of(CLOCK_THREAD_CPUTIME_ID); }

static struct sockaddr_in loopback(void) {
  struct sockaddr_in a = {0};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  return a;
}

static int listener(struct sockaddr_in* at) {
  const int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  socklen_t len = sizeof *at;
  *at = loopback();
  bind(fd, (struct sockaddr*)at, sizeof *at);
  getsockname(fd, (struct sockaddr*)at, &len);
  listen(fd, 4);
  return fd;
}

static void tcp_pair(int* a, int* b) {
  struct sockaddr_in at;
  const int l = listener(&at);
  *a = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  connect(*a, (struct sockaddr*)&at, sizeof at);
  *b = accept4(l, NULL, NULL, SOCK_CLOEXEC);
  close(l);
}

static int udp_bound(struct sockaddr_in* at) {
  const int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
  socklen_t len = sizeof *at;
  *at = loopback();
  bind(fd, (struct sockaddr*)at, sizeof *at);
  getsockname(fd, (struct sockaddr*)at, &len);
  return fd;
}

static void epoll_follows_the_file(void) {
  struct epoll_event out[4], ev = {EPOLLIN, {.u64 = 111}};
  struct sockaddr_in first, second;
  int ep = epoll_create1(EPOLL_CLOEXEC);
  int fd = udp_bound(&first);
  epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev);
  close(fd);
  const int again = udp_bound(&second);
  ev.data.u64 = 222;
  check(again == fd && epoll_ctl(ep, EPOLL_CTL_ADD, again, &ev) == 0, "a closed descriptor's number can be added again");
  const int sender = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
  sendto(sender, "x", 1, 0, (struct sockaddr*)&second, sizeof second);
  check(epoll_wait(ep, out, 4, 2000) == 1 && out[0].data.u64 == 222, "and reports the new data");
  check(epoll_ctl(ep, EPOLL_CTL_ADD, again, &ev) != 0 && errno == EEXIST, "adding it twice is EEXIST");
  close(again);
  const int counter = eventfd(1, EFD_CLOEXEC | EFD_NONBLOCK);
  check(counter == again && epoll_wait(ep, out, 4, 200) == 0, "another file that gets the number is not watched");
  check(epoll_ctl(ep, EPOLL_CTL_MOD, counter, &ev) != 0 && errno == ENOENT, "and cannot be changed (ENOENT)");
  close(counter);
  close(sender);
  close(ep);
}

static void waits_do_not_spin(void) {
  int a, b;
  tcp_pair(&a, &b);
  send(b, "data", 4, 0);
  usleep(50000);
  struct pollfd p = {a, POLLPRI, 0};
  double cpu = cpu_ms(), start = now_ms();
  int r = poll(&p, 1, 500);
  printf("     POLLPRI with data queued: %d after %.0f ms, %.0f ms of cpu\n", r, now_ms() - start, cpu_ms() - cpu);
  check(r == 0 && now_ms() - start > 450 && cpu_ms() - cpu < 100, "a wait for urgent data sleeps while other data is queued");
  p.events = POLLRDHUP;
  cpu = cpu_ms();
  start = now_ms();
  r = poll(&p, 1, 500);
  printf("     POLLRDHUP with data queued: %d after %.0f ms, %.0f ms of cpu\n", r, now_ms() - start, cpu_ms() - cpu);
  check(r == 0 && cpu_ms() - cpu < 100, "so does a wait for the other side to close");
  char text[8];
  check(recv(a, text, sizeof text, 0) == 4, "the data is still there");
  close(b);
  check(poll(&p, 1, 2000) == 1 && (p.revents & POLLRDHUP), "and the close is reported");
  close(a);
}

struct Late {
  int fd;
  const char* text;
  int after_ms;
};

static void* send_late(void* arg) {
  const struct Late* late = arg;
  usleep((useconds_t)late->after_ms * 1000);
  send(late->fd, late->text, strlen(late->text), 0);
  return NULL;
}

static void wait_for_all(void) {
  int a, b;
  char text[16];
  pthread_t thread;
  tcp_pair(&a, &b);
  send(b, "half", 4, 0);
  struct Late late = {b, "full", 100};
  pthread_create(&thread, NULL, send_late, &late);
  check(recv(a, text, 8, MSG_WAITALL) == 8 && memcmp(text, "halffull", 8) == 0, "MSG_WAITALL waits for all of it");
  pthread_join(thread, NULL);
  send(b, "some", 4, 0);
  usleep(50000);
  fcntl(a, F_SETFL, O_NONBLOCK);
  check(recv(a, text, 8, MSG_WAITALL) == 4, "on a non-blocking socket it takes what is there");
  check(recv(a, text, 8, MSG_WAITALL) < 0 && errno == EAGAIN, "or says EAGAIN");
  close(a);
  close(b);
  struct sockaddr_in at;
  const int udp = udp_bound(&at), sender = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
  sendto(sender, "abc", 3, 0, (struct sockaddr*)&at, sizeof at);
  usleep(50000);
  check(recv(udp, text, 8, MSG_WAITALL | MSG_DONTWAIT) == 3, "a datagram comes as it is");
  close(udp);
  close(sender);
}

static void eventfd_limit(void) {
  const int fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  uint64_t v = UINT64_MAX - 1;
  check(write(fd, &v, 8) == 8, "an eventfd takes its largest value");
  v = 1;
  check(write(fd, &v, 8) < 0 && errno == EAGAIN, "one more is EAGAIN");
  check(read(fd, &v, 8) == 8 && v == UINT64_MAX - 1 && write(fd, &v, 8) == 8, "and fits again after a read");
  close(fd);
}

enum { RECV, RECVMSG, POLL, EPOLL, SELECT, ACCEPT, SEND };
static const char* const kWays[] = {"recv", "recvmsg", "poll", "epoll_wait", "select", "accept", "send"};

struct Blocked {
  int fd, way, ep;
  volatile int done;
  long result;
  int error;
  unsigned events;
  double ms;
};

static void* block(void* arg) {
  struct Blocked* b = arg;
  static char big[1 << 20];
  char text[16];
  const double start = now_ms();
  errno = 0;
  switch (b->way) {
    case RECV: b->result = recv(b->fd, text, sizeof text, 0); break;
    case RECVMSG: {
      struct iovec v = {text, sizeof text};
      struct msghdr m = {0};
      m.msg_iov = &v;
      m.msg_iovlen = 1;
      b->result = recvmsg(b->fd, &m, 0);
      break;
    }
    case POLL: {
      struct pollfd p = {b->fd, POLLIN | POLLRDHUP, 0};
      b->result = poll(&p, 1, 6000);
      b->events = (unsigned)p.revents;
      break;
    }
    case EPOLL: {
      struct epoll_event e = {0};
      b->result = epoll_wait(b->ep, &e, 1, 6000);
      b->events = b->result > 0 ? e.events : 0;
      break;
    }
    case SELECT: {
      fd_set set;
      struct timeval tv = {6, 0};
      FD_ZERO(&set);
      FD_SET(b->fd, &set);
      b->result = select(b->fd + 1, &set, NULL, NULL, &tv);
      b->events = b->result > 0 && FD_ISSET(b->fd, &set) ? POLLIN : 0;
      break;
    }
    case ACCEPT: b->result = accept(b->fd, NULL, NULL); break;
    case SEND:
      while ((b->result = send(b->fd, big, sizeof big, MSG_NOSIGNAL)) > 0) {
      }
      break;
  }
  b->error = b->result < 0 ? errno : 0;
  b->ms = now_ms() - start;
  __atomic_store_n(&b->done, 1, __ATOMIC_RELEASE);
  return NULL;
}

static void wakes(const char* kind, int fd, int way, int how, long result, int error, unsigned events) {
  char what[160];
  struct Blocked* b = calloc(1, sizeof *b);
  b->fd = fd;
  b->way = way;
  b->ep = -1;
  b->result = -99;
  if (way == EPOLL) {
    struct epoll_event e = {EPOLLIN | EPOLLRDHUP, {.u64 = 1}};
    b->ep = epoll_create1(EPOLL_CLOEXEC);
    epoll_ctl(b->ep, EPOLL_CTL_ADD, fd, &e);
  }
  pthread_t thread;
  pthread_create(&thread, NULL, block, b);
  usleep(150000);
  const double start = now_ms();
  shutdown(fd, how);
  const double call = now_ms() - start;
  while (!__atomic_load_n(&b->done, __ATOMIC_ACQUIRE) && now_ms() - start < 1500) usleep(1000);
  const double took = now_ms() - start;
  const int woken = __atomic_load_n(&b->done, __ATOMIC_ACQUIRE);
  snprintf(what, sizeof what, "shutdown(%s) ends a blocked %s on a %s", how == SHUT_RD ? "SHUT_RD" : "SHUT_RDWR", kWays[way], kind);
  const int right = woken && b->result == result && b->error == error && (b->events & events) == events;
  check(right && took < 500 && call < 500, what);
  if (!right || took >= 500 || call >= 500)
    printf("     %s after %.0f ms, shutdown took %.0f ms: %ld errno %d events 0x%x\n", woken ? "woken" : "STILL BLOCKED", took, call,
           b->result, b->error, b->events);
  if (b->ep >= 0) close(b->ep);
  if (woken) {
    pthread_join(thread, NULL);
    free(b);
  } else {
    pthread_detach(thread);
  }
}

static void shutdown_wakes(void) {
  static const int kHow[] = {SHUT_RD, SHUT_RDWR};
  for (int h = 0; h < 2; h++) {
    const unsigned hup = kHow[h] == SHUT_RDWR ? POLLHUP : 0;
    for (int way = RECV; way <= SELECT; way++) {
      int a, b;
      tcp_pair(&a, &b);
      const int is_poll = way == POLL || way == EPOLL;
      wakes("tcp socket", a, way, kHow[h], way >= POLL ? 1 : 0, 0, is_poll ? POLLIN | POLLRDHUP | hup : way == SELECT ? POLLIN : 0);
      close(a);
      close(b);
    }
  }
  struct sockaddr_in at;
  int udp = udp_bound(&at);
  wakes("udp socket", udp, RECV, SHUT_RDWR, 0, 0, 0);
  close(udp);
  udp = udp_bound(&at);
  wakes("udp socket", udp, EPOLL, SHUT_RDWR, 1, 0, POLLIN | POLLRDHUP | POLLHUP);
  close(udp);
  struct sockaddr_in self;
  udp = udp_bound(&self);
  connect(udp, (struct sockaddr*)&self, sizeof self);
  wakes("connected udp socket", udp, RECVMSG, SHUT_RDWR, 0, 0, 0);
  close(udp);
  int l = listener(&at);
  wakes("listener", l, ACCEPT, SHUT_RDWR, -1, EINVAL, 0);
  close(l);
  l = listener(&at);
  wakes("listener", l, POLL, SHUT_RDWR, 1, 0, POLLIN | POLLHUP);
  close(l);
  int a, b;
  tcp_pair(&a, &b);
  wakes("tcp socket", a, SEND, SHUT_RDWR, -1, EPIPE, 0);
  close(a);
  close(b);
}

static void after_shutdown(void) {
  int a, b;
  char text[8] = "";
  tcp_pair(&a, &b);
  send(b, "abc", 3, 0);
  usleep(50000);
  check(shutdown(a, SHUT_RD) == 0, "shutdown(SHUT_RD) works");
  check(recv(a, text, sizeof text, 0) == 3 && memcmp(text, "abc", 3) == 0, "data that was queued is still read");
  check(recv(a, text, sizeof text, 0) == 0, "then comes the end, not an error");
  struct pollfd p = {a, POLLIN | POLLOUT | POLLRDHUP, 0};
  check(poll(&p, 1, 0) == 1 && p.revents == (POLLIN | POLLOUT | POLLRDHUP), "poll says readable, writable and closed for reading");
  check(send(a, "out", 3, MSG_NOSIGNAL) == 3 && recv(b, text, sizeof text, 0) == 3, "the other direction still works");
  check(shutdown(a, SHUT_WR) == 0 && send(a, "x", 1, MSG_NOSIGNAL) < 0 && errno == EPIPE, "sending after SHUT_WR is EPIPE");
  check(poll(&p, 1, 0) == 1 && (p.revents & POLLHUP), "with both shut poll adds POLLHUP");
  check(recv(b, text, sizeof text, 0) == 0, "the peer reads the end");
  close(a);
  close(b);
  struct sockaddr_in at;
  const int udp = udp_bound(&at);
  check(shutdown(udp, SHUT_RDWR) < 0 && errno == ENOTCONN, "an unconnected udp socket says ENOTCONN");
  check(recv(udp, text, sizeof text, 0) == 0, "but is shut for reading");
  close(udp);
}

static void* poll_quietly(void* arg) {
  struct Blocked* b = arg;
  struct pollfd p = {b->fd, POLLIN, 0};
  const double start = now_ms();
  b->result = poll(&p, 1, 900);
  b->error = b->result < 0 ? errno : 0;
  b->ms = now_ms() - start;
  return NULL;
}

static void others_are_left_alone(void) {
  struct sockaddr_in at, heard;
  struct Blocked quiet = {udp_bound(&at), POLL, -1, 0, -99, 0, 0, 0}, hearing = {udp_bound(&heard), RECV, -1, 0, -99, 0, 0, 0};
  pthread_t poller, reader;
  pthread_create(&poller, NULL, poll_quietly, &quiet);
  pthread_create(&reader, NULL, block, &hearing);
  for (int i = 0; i < 6; i++) {
    int a, b;
    tcp_pair(&a, &b);
    struct Blocked one = {a, POLL, -1, 0, -99, 0, 0, 0};
    pthread_t thread;
    pthread_create(&thread, NULL, block, &one);
    usleep(50000);
    shutdown(a, SHUT_RDWR);
    pthread_join(thread, NULL);
    close(a);
    close(b);
  }
  pthread_join(poller, NULL);
  check(quiet.result == 0 && quiet.ms > 850 && quiet.ms < 1500, "a poll on another socket keeps its full timeout");
  check(!__atomic_load_n(&hearing.done, __ATOMIC_ACQUIRE), "a recv on another socket stays blocked");
  const int sender = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
  sendto(sender, "hi", 2, 0, (struct sockaddr*)&heard, sizeof heard);
  pthread_join(reader, NULL);
  check(hearing.result == 2, "and still gets its data");
  close(sender);
  close(quiet.fd);
  close(hearing.fd);
}

static void closed_while_watched(void) {
  int a, b;
  char c;
  tcp_pair(&a, &b);
  struct epoll_event e = {EPOLLIN, {.u64 = 1}};
  struct Blocked w = {a, EPOLL, epoll_create1(EPOLL_CLOEXEC), 0, -99, 0, 0, 0};
  const int other = eventfd(0, EFD_CLOEXEC);
  epoll_ctl(w.ep, EPOLL_CTL_ADD, a, &e);
  epoll_ctl(w.ep, EPOLL_CTL_ADD, other, &e);
  pthread_t thread;
  pthread_create(&thread, NULL, block, &w);
  usleep(100000);
  close(a);
  struct pollfd p = {b, POLLIN, 0};
  check(poll(&p, 1, 1000) == 1 && recv(b, &c, 1, 0) == 0, "closing a socket another thread watches closes the connection at once");
  check(!__atomic_load_n(&w.done, __ATOMIC_ACQUIRE), "the watching thread goes on waiting for the rest");
  const uint64_t one = 1;
  if (write(other, &one, 8) != 8) g_failed = 1;
  pthread_join(thread, NULL);
  check(w.result == 1, "and wakes for it");
  close(other);
  close(w.ep);
  close(b);
}

static void* watch(void* arg) {
  const int* fds = arg;
  struct epoll_event out[4];
  for (;;) {
    const int n = epoll_wait(fds[0], out, 4, -1);
    for (int i = 0; i < n; i++)
      if (out[i].data.u64 == 2) return NULL;
  }
}

static void closed_at_any_moment(void) {
  int fds[2] = {epoll_create1(EPOLL_CLOEXEC), eventfd(0, EFD_CLOEXEC)}, late = 0;
  struct epoll_event e = {EPOLLIN, {.u64 = 2}};
  epoll_ctl(fds[0], EPOLL_CTL_ADD, fds[1], &e);
  e.data.u64 = 1;
  pthread_t thread;
  pthread_create(&thread, NULL, watch, fds);
  for (int i = 0; i < 400; i++) {
    int a, b;
    char c;
    tcp_pair(&a, &b);
    epoll_ctl(fds[0], EPOLL_CTL_ADD, a, &e);
    for (volatile int spin = 0; spin < i * 40; spin++) {
    }
    close(a);
    struct pollfd p = {b, POLLIN, 0};
    late += poll(&p, 1, 300) != 1 || recv(b, &c, 1, 0) != 0;
    close(b);
  }
  printf("     %d of 400 connections stayed open\n", late);
  check(late == 0, "whatever the moment of the close");
  const uint64_t one = 1;
  if (write(fds[1], &one, 8) != 8) g_failed = 1;
  pthread_join(thread, NULL);
  close(fds[0]);
  close(fds[1]);
}

struct Big {
  int fd;
  size_t size;
};

static void* send_big(void* arg) {
  const struct Big* big = arg;
  char* p = malloc(big->size);
  for (size_t i = 0; i < big->size; i++) p[i] = (char)(i * 31);
  send(big->fd, p, big->size, MSG_NOSIGNAL);
  free(p);
  return NULL;
}

static void packets(void) {
  int pair[2];
  char text[16];
  socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair);
  const struct timeval tv = {0, 300000};
  setsockopt(pair[0], SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  const double start = now_ms();
  check(recv(pair[0], text, sizeof text, 0) < 0 && errno == EAGAIN && now_ms() - start < 1500, "SO_RCVTIMEO works on a seqpacket socket");
  struct Big big = {pair[1], 212960};
  pthread_t thread;
  pthread_create(&thread, NULL, send_big, &big);
  char* got = malloc(big.size + 1);
  const struct timeval longer = {5, 0};
  setsockopt(pair[0], SOL_SOCKET, SO_RCVTIMEO, &longer, sizeof longer);
  const double cpu = cpu_ms();
  const ssize_t n = recv(pair[0], got, big.size, 0);
  int same = n == (ssize_t)big.size;
  for (size_t i = 0; same && i < big.size; i++) same = got[i] == (char)(i * 31);
  check(same && cpu_ms() - cpu < 500, "a 212960 byte packet arrives whole");
  if (!same) printf("     got %zd, errno %d\n", n, errno);
  if (same) {
    pthread_join(thread, NULL);
    check(send(pair[1], got, big.size + 1, MSG_NOSIGNAL) < 0 && errno == EMSGSIZE, "a bigger one is EMSGSIZE");
    const struct timeval none = {0, 0};
    setsockopt(pair[0], SOL_SOCKET, SO_RCVTIMEO, &none, sizeof none);
    wakes("packet socket", pair[0], RECV, SHUT_RDWR, 0, 0, 0);
  } else {
    pthread_detach(thread);
  }
  free(got);
  close(pair[0]);
  close(pair[1]);
}

static void* echo(void* arg) {
  const int fd = *(int*)arg;
  char c;
  struct pollfd p = {fd, POLLIN, 0};
  while (poll(&p, 1, -1) == 1 && recv(fd, &c, 1, 0) == 1) send(fd, &c, 1, MSG_NOSIGNAL);
  return NULL;
}

static void speed(void) {
  enum { kRounds = 20000 };
  int a, b;
  char c = 'x';
  pthread_t thread;
  tcp_pair(&a, &b);
  const int ep = epoll_create1(EPOLL_CLOEXEC);
  struct epoll_event e = {EPOLLIN, {.u64 = 1}}, out;
  epoll_ctl(ep, EPOLL_CTL_ADD, a, &e);
  pthread_create(&thread, NULL, echo, &b);
  for (int pass = 0; pass < 3; pass++) {
    const double start = now_ms(), cpu = cpu_ms();
    for (int i = 0; i < kRounds; i++) {
      send(a, &c, 1, 0);
      epoll_wait(ep, &out, 1, -1);
      recv(a, &c, 1, 0);
    }
    printf("speed: %.2f us per round trip through poll and epoll, %.2f us of cpu\n", (now_ms() - start) * 1e3 / kRounds,
           (cpu_ms() - cpu) * 1e3 / kRounds);
  }
  const double start = now_ms();
  struct pollfd p = {a, POLLIN, 0};
  for (int i = 0; i < kRounds * 5; i++) poll(&p, 1, 0);
  printf("speed: %.2f us per poll with no timeout\n", (now_ms() - start) * 1e3 / (kRounds * 5));
  shutdown(a, SHUT_RDWR);
  pthread_join(thread, NULL);
  close(a);
  close(b);
  close(ep);
}

int main(int argc, char** argv) {
  setvbuf(stdout, NULL, _IONBF, 0);
  if (argc > 1 && strcmp(argv[1], "speed") == 0) {
    speed();
    return 0;
  }
  epoll_follows_the_file();
  waits_do_not_spin();
  wait_for_all();
  eventfd_limit();
  shutdown_wakes();
  after_shutdown();
  others_are_left_alone();
  closed_while_watched();
  closed_at_any_moment();
  packets();
  printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
