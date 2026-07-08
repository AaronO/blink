#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <time.h>
#include <unistd.h>

static int efd = -1;
static volatile int spin_done;
static volatile unsigned long spin_count;

static void die(const char *what) {
  fprintf(stderr, "%s: %s\n", what, strerror(errno));
  _Exit(1);
}

static void *eventfd_writer(void *arg) {
  uint64_t value = (uintptr_t)arg;
  struct timespec ts = {0, 10 * 1000 * 1000};
  nanosleep(&ts, 0);
  if (write(efd, &value, sizeof(value)) != (ssize_t)sizeof(value)) {
    die("eventfd write");
  }
  return 0;
}

static void *spinner(void *arg) {
  (void)arg;
  while (!spin_done) {
    ++spin_count;
  }
  return 0;
}

int main(void) {
  int epfd;
  uint64_t value;
  pthread_t th;
  struct epoll_event ev;
  struct epoll_event out;

  epfd = epoll_create1(EPOLL_CLOEXEC);
  if (epfd < 0) die("epoll_create1");

  efd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  if (efd < 0) die("eventfd");

  memset(&ev, 0, sizeof(ev));
  ev.events = EPOLLIN;
  ev.data.u64 = 0x123456789abcdef0ull;
  if (epoll_ctl(epfd, EPOLL_CTL_ADD, efd, &ev)) die("epoll_ctl add");
  if (epoll_ctl(epfd, EPOLL_CTL_ADD, efd, &ev) != -1 || errno != EEXIST) {
    fprintf(stderr, "epoll_ctl duplicate add did not return EEXIST\n");
    return 2;
  }
  ev.data.u64 = 0x0fedcba987654321ull;
  if (epoll_ctl(epfd, EPOLL_CTL_MOD, efd, &ev)) die("epoll_ctl mod");

  if (read(efd, &value, sizeof(value)) != -1 || errno != EAGAIN) {
    fprintf(stderr, "empty nonblocking eventfd read did not return EAGAIN\n");
    return 2;
  }

  if (epoll_wait(epfd, &out, 1, 0) != 0) {
    fprintf(stderr, "epoll_wait immediate unexpectedly ready\n");
    return 2;
  }

  if (pthread_create(&th, 0, eventfd_writer, (void *)(uintptr_t)7)) {
    die("pthread_create writer");
  }
  memset(&out, 0, sizeof(out));
  if (epoll_wait(epfd, &out, 1, 1000) != 1) die("epoll_wait eventfd");
  if (!(out.events & EPOLLIN) || out.data.u64 != 0x0fedcba987654321ull) {
    fprintf(stderr, "bad epoll event events=%#x data=%#llx\n", out.events,
            (unsigned long long)out.data.u64);
    return 3;
  }
  if (read(efd, &value, sizeof(value)) != (ssize_t)sizeof(value)) {
    die("eventfd read");
  }
  if (value != 7) {
    fprintf(stderr, "bad eventfd value=%llu\n", (unsigned long long)value);
    return 4;
  }
  if (pthread_join(th, 0)) die("pthread_join writer");

  spin_done = 0;
  spin_count = 0;
  if (pthread_create(&th, 0, spinner, 0)) die("pthread_create spinner");
  if (epoll_wait(epfd, &out, 1, 50) != 0) {
    fprintf(stderr, "epoll_wait timeout unexpectedly ready\n");
    return 5;
  }
  spin_done = 1;
  if (pthread_join(th, 0)) die("pthread_join spinner");
  if (!spin_count) {
    fprintf(stderr, "spinner did not run during epoll timeout\n");
    return 6;
  }

  if (epoll_ctl(epfd, EPOLL_CTL_DEL, efd, 0)) die("epoll_ctl del");
  if (epoll_ctl(epfd, EPOLL_CTL_DEL, efd, 0) != -1 || errno != ENOENT) {
    fprintf(stderr, "epoll_ctl second del did not return ENOENT\n");
    return 7;
  }
  close(efd);
  close(epfd);
  printf("epoll_eventfd ok spin=%lu\n", spin_count);
  return 0;
}
