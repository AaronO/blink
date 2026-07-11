#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

static void fail(const char* what) {
  fprintf(stderr, "%s: %s\n", what, strerror(errno));
  exit(1);
}

static void check(int condition, const char* what) {
  if (!condition) {
    fprintf(stderr, "check failed: %s (errno=%d)\n", what, errno);
    exit(1);
  }
}

int main(void) {
  struct itimerspec timer = {0};
  struct timespec sleep_for = {.tv_nsec = 65 * 1000 * 1000};
  uint64_t expirations;
  int fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
  if (fd < 0) fail("timerfd_create periodic");
  timer.it_value.tv_nsec = 10 * 1000 * 1000;
  timer.it_interval.tv_nsec = 10 * 1000 * 1000;
  if (timerfd_settime(fd, 0, &timer, 0)) fail("arm periodic");
  if (nanosleep(&sleep_for, 0)) fail("nanosleep periodic");
  if (read(fd, &expirations, sizeof(expirations)) != sizeof(expirations)) {
    fail("read periodic");
  }
  check(expirations >= 5, "periodic overrun accumulation");

  memset(&timer, 0, sizeof(timer));
  if (timerfd_settime(fd, 0, &timer, 0)) fail("disarm");
  if (timerfd_gettime(fd, &timer)) fail("gettime disarmed");
  check(timer.it_value.tv_sec == 0 && timer.it_value.tv_nsec == 0,
        "disarmed gettime is zero");
  errno = 0;
  check(read(fd, &expirations, sizeof(expirations)) == -1 && errno == EAGAIN,
        "disarmed nonblocking read");
  close(fd);

  fd = timerfd_create(CLOCK_REALTIME, TFD_CLOEXEC);
  if (fd < 0) fail("timerfd_create realtime");
  memset(&timer, 0, sizeof(timer));
  if (clock_gettime(CLOCK_REALTIME, &timer.it_value)) fail("clock realtime");
  timer.it_value.tv_nsec += 30 * 1000 * 1000;
  if (timer.it_value.tv_nsec >= 1000000000) {
    timer.it_value.tv_sec++;
    timer.it_value.tv_nsec -= 1000000000;
  }
  if (timerfd_settime(fd, TFD_TIMER_ABSTIME, &timer, 0))
    fail("absolute realtime arm");
  if (read(fd, &expirations, sizeof(expirations)) != sizeof(expirations)) {
    fail("absolute realtime read");
  }
  check(expirations == 1, "absolute realtime expiration");
  close(fd);

#ifdef CLOCK_REALTIME_ALARM
  errno = 0;
  check(timerfd_create(CLOCK_REALTIME_ALARM, 0) == -1 && errno == EPERM,
        "alarm clock requires privilege");
#endif
  fd = timerfd_create(CLOCK_MONOTONIC, 0);
  if (fd < 0) fail("timerfd cancel setup");
  memset(&timer, 0, sizeof(timer));
  timer.it_value.tv_sec = 1;
  errno = 0;
  check(timerfd_settime(fd, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &timer,
                        0) == -1 &&
            errno == EINVAL,
        "cancel-on-set explicitly unsupported");
  close(fd);
  puts("timerfd_semantics ok");
  return 0;
}
