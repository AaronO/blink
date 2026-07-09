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
  struct timespec ts;
  struct itimerspec its;
  struct epoll_event ev;
  struct epoll_event out;

  if (clock_gettime(CLOCK_BOOTTIME, &ts)) die("clock_gettime boottime");
  if (ts.tv_sec < 0 || ts.tv_nsec < 0 || ts.tv_nsec >= 1000000000) {
    fprintf(stderr, "bad boottime %lld.%09ld\n", (long long)ts.tv_sec,
            ts.tv_nsec);
    return 1;
  }

  epfd = epoll_create1(EPOLL_CLOEXEC);
  if (epfd < 0) die("epoll_create1");

  fd = timerfd_create(CLOCK_BOOTTIME, TFD_CLOEXEC | TFD_NONBLOCK);
  if (fd < 0) die("timerfd_create boottime");

  memset(&ev, 0, sizeof(ev));
  ev.events = EPOLLIN;
  ev.data.u64 = 0x424f4f5454494d45ull;
  if (epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev)) die("epoll_ctl add");

  memset(&its, 0, sizeof(its));
  its.it_value.tv_nsec = 50 * 1000 * 1000;
  if (timerfd_settime(fd, 0, &its, 0)) die("timerfd_settime");

  memset(&out, 0, sizeof(out));
  if (epoll_wait(epfd, &out, 1, 1000) != 1) die("epoll_wait boottime");
  if (!(out.events & EPOLLIN) || out.data.u64 != 0x424f4f5454494d45ull) {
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

  close(fd);
  close(epfd);
  printf("boottime ok count=%llu\n", (unsigned long long)count);
  return 0;
}
