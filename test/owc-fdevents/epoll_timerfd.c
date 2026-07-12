#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

static void die(const char *msg) {
  fprintf(stderr, "%s: %s\n", msg, strerror(errno));
  _exit(1);
}

int main(void) {
  int fd;
  int epfd;
  uint64_t count;
  struct epoll_event ev;
  struct epoll_event out;
  struct itimerspec its;

  epfd = epoll_create1(EPOLL_CLOEXEC);
  if (epfd < 0) die("epoll_create1");

  fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
  if (fd < 0) die("timerfd_create");

  memset(&ev, 0, sizeof(ev));
  ev.events = EPOLLIN;
  ev.data.u64 = 0x54494d4552464431ull;
  if (epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev)) die("epoll_ctl add");

  memset(&out, 0, sizeof(out));
  if (epoll_wait(epfd, &out, 1, 0) != 0) {
    fprintf(stderr, "epoll_wait immediate unexpectedly ready\n");
    return 1;
  }

  memset(&its, 0, sizeof(its));
  its.it_value.tv_nsec = 50 * 1000 * 1000;
  if (timerfd_settime(fd, 0, &its, 0)) die("timerfd_settime");

  memset(&out, 0, sizeof(out));
  // The timerfd deadline itself must wake an otherwise-infinite epoll wait.
  // A finite epoll timeout masks scheduler bugs by providing an unrelated
  // host wakeup deadline.
  if (epoll_wait(epfd, &out, 1, -1) != 1) die("epoll_wait timerfd");
  if (!(out.events & EPOLLIN) || out.data.u64 != 0x54494d4552464431ull) {
    fprintf(stderr, "bad epoll event events=%#x data=%#llx\n", out.events,
            (unsigned long long)out.data.u64);
    return 1;
  }

  if (read(fd, &count, sizeof(count)) != sizeof(count)) die("read");
  if (count < 1) {
    fprintf(stderr, "bad expiration count %llu\n",
            (unsigned long long)count);
    return 1;
  }

  if (epoll_wait(epfd, &out, 1, 0) != 0) {
    fprintf(stderr, "epoll_wait ready after drain\n");
    return 1;
  }

  close(fd);
  close(epfd);
  printf("epoll_timerfd ok count=%llu\n", (unsigned long long)count);
  return 0;
}
