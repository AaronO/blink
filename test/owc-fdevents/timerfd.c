#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

static void die(const char *msg) {
  fprintf(stderr, "%s: %s\n", msg, strerror(errno));
  _exit(1);
}

int main(void) {
  int fd;
  int rc;
  uint64_t count;
  struct pollfd pfd;
  struct itimerspec its;

  fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC);
  if (fd < 0) die("timerfd_create");

  memset(&its, 0, sizeof(its));
  its.it_value.tv_nsec = 50 * 1000 * 1000;
  if (timerfd_settime(fd, 0, &its, 0)) die("timerfd_settime");

  pfd.fd = fd;
  pfd.events = POLLIN;
  pfd.revents = 0;
  rc = poll(&pfd, 1, 1000);
  if (rc != 1) {
    fprintf(stderr, "poll returned %d revents=%#x errno=%d\n", rc,
            pfd.revents, errno);
    return 1;
  }

  if (read(fd, &count, sizeof(count)) != sizeof(count)) die("read");
  if (count < 1) {
    fprintf(stderr, "bad expiration count %llu\n",
            (unsigned long long)count);
    return 1;
  }

  memset(&its, 0xcc, sizeof(its));
  if (timerfd_gettime(fd, &its)) die("timerfd_gettime");
  if (its.it_value.tv_sec || its.it_value.tv_nsec) {
    fprintf(stderr, "one-shot timer still armed: %ld.%09ld\n",
            (long)its.it_value.tv_sec, its.it_value.tv_nsec);
    return 1;
  }

  printf("timerfd ok count=%llu\n", (unsigned long long)count);
  return 0;
}
