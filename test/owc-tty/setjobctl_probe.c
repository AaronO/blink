#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <termios.h>
#include <unistd.h>

static int failures;

static void reset_errno(void) {
  errno = 0;
}

static void report_long(const char *label, long rc) {
  int e = errno;
  printf("%s -> %ld errno=%d (%s)\n", label, rc, e, strerror(e));
}

static void expect_ok(long rc, const char *label) {
  if (rc == -1) {
    fprintf(stderr, "FAIL: %s returned -1 errno=%d (%s)\n", label, errno,
            strerror(errno));
    ++failures;
  }
}

static int logged_isatty(int fd, const char *label) {
  int rc;
  char buf[128];
  snprintf(buf, sizeof(buf), "%s: isatty(%d)", label, fd);
  reset_errno();
  rc = isatty(fd);
  report_long(buf, rc);
  return rc;
}

static int open_tty_with_ash_fallback(const char *label) {
  int fd;
  int ofd;

  reset_errno();
  ofd = fd = open("/dev/tty", O_RDWR);
  report_long("/dev/tty: open(\"/dev/tty\", O_RDWR)", fd);
  expect_ok(fd, "open(\"/dev/tty\", O_RDWR)");
  if (fd < 0) {
    fd = 2;
    while (!logged_isatty(fd, label)) {
      if (--fd < 0) {
        fprintf(stderr, "FAIL: %s fallback found no tty fd\n", label);
        ++failures;
        return -1;
      }
    }
  }
  printf("%s: ofd=%d selected fd=%d\n", label, ofd, fd);
  return fd;
}

static void run_setjobctl_sequence(const char *label, int start_fd,
                                   int close_start_fd) {
  int fd = start_fd;
  int dupfd;
  pid_t pgrp;
  pid_t self_pgrp;
  pid_t rootpid;
  int rc;
  char step[160];

  printf("== %s ==\n", label);

  snprintf(step, sizeof(step), "%s: fcntl(%d, F_DUPFD, 10)", label, fd);
  reset_errno();
  dupfd = fcntl(fd, F_DUPFD, 10);
  report_long(step, dupfd);
  expect_ok(dupfd, step);
  if (dupfd < 0) goto out;
  fd = dupfd;
  printf("%s: duplicated fd=%d\n", label, fd);

  snprintf(step, sizeof(step), "%s: tcgetpgrp(%d)", label, fd);
  reset_errno();
  pgrp = tcgetpgrp(fd);
  report_long(step, pgrp);
  expect_ok(pgrp, step);

  reset_errno();
  self_pgrp = getpgrp();
  report_long("getpgrp()", self_pgrp);
  expect_ok(self_pgrp, "getpgrp()");
  if (pgrp != -1 && self_pgrp != -1 && pgrp != self_pgrp) {
    fprintf(stderr, "FAIL: %s tcgetpgrp=%ld getpgrp=%ld\n", label,
            (long)pgrp, (long)self_pgrp);
    ++failures;
  }

  reset_errno();
  rootpid = getpid();
  report_long("getpid()", rootpid);
  expect_ok(rootpid, "getpid()");

  reset_errno();
  rc = setpgid(0, rootpid);
  report_long("setpgid(0, getpid())", rc);
  expect_ok(rc, "setpgid(0, getpid())");

  snprintf(step, sizeof(step), "%s: tcsetpgrp(%d, getpid())", label, fd);
  reset_errno();
  rc = tcsetpgrp(fd, rootpid);
  report_long(step, rc);
  expect_ok(rc, step);

  snprintf(step, sizeof(step), "%s: tcgetpgrp(%d) after tcsetpgrp", label,
           fd);
  reset_errno();
  pgrp = tcgetpgrp(fd);
  report_long(step, pgrp);
  expect_ok(pgrp, step);

  reset_errno();
  self_pgrp = getpgrp();
  report_long("getpgrp() after tcsetpgrp", self_pgrp);
  expect_ok(self_pgrp, "getpgrp() after tcsetpgrp");
  if (pgrp != -1 && self_pgrp != -1 && pgrp != self_pgrp) {
    fprintf(stderr, "FAIL: %s after tcsetpgrp tcgetpgrp=%ld getpgrp=%ld\n",
            label, (long)pgrp, (long)self_pgrp);
    ++failures;
  }

out:
  if (fd >= 0 && fd != start_fd) {
    reset_errno();
    rc = close(fd);
    snprintf(step, sizeof(step), "%s: close(%d)", label, fd);
    report_long(step, rc);
  }
  if (close_start_fd && start_fd >= 0) {
    reset_errno();
    rc = close(start_fd);
    snprintf(step, sizeof(step), "%s: close(%d)", label, start_fd);
    report_long(step, rc);
  }
}

int main(void) {
  int ttyfd;

  ttyfd = open_tty_with_ash_fallback("/dev/tty");
  if (ttyfd >= 0) run_setjobctl_sequence("/dev/tty", ttyfd, ttyfd > 2);

  run_setjobctl_sequence("fd 0", 0, 0);

  if (failures) {
    fprintf(stderr, "setjobctl_probe failed with %d failure(s)\n", failures);
    return 1;
  }
  puts("setjobctl_probe ok");
  return 0;
}
