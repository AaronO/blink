#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

static void die(const char *what) {
  fprintf(stderr, "%s: %s\n", what, strerror(errno));
  exit(1);
}

static void check(int cond, const char *what) {
  if (!cond) {
    fprintf(stderr, "check failed: %s\n", what);
    exit(1);
  }
}

static void die_fd(const char *call, const char *name) {
  fprintf(stderr, "%s on %s: %s\n", call, name, strerror(errno));
  exit(1);
}

static void check_fd(int fd, const char *name) {
  pid_t pgrp;
  pid_t sid;
  struct termios tio;

  pgrp = tcgetpgrp(fd);
  if (pgrp == -1) die_fd("tcgetpgrp", name);
  check(pgrp > 0, "foreground pgrp is positive");

  if (tcgetattr(fd, &tio) == -1) die_fd("tcgetattr", name);

  sid = tcgetsid(fd);
  if (sid == -1) die_fd("tcgetsid", name);
  check(sid > 0, "session id is positive");
}

int main(void) {
  int fd;
  int i;
  pid_t pgrp;
  pid_t self_pgrp;
  const char *stdio_name[3] = {"fd 0", "fd 1", "fd 2"};
  struct termios tio;
  struct termios raw;
  struct termios got;

  for (i = 0; i < 3; ++i) {
    check_fd(i, stdio_name[i]);
  }

  fd = open("/dev/tty", O_RDWR | O_NOCTTY);
  if (fd == -1) die("open /dev/tty");
  check_fd(fd, "/dev/tty");

  pgrp = tcgetpgrp(fd);
  if (pgrp == -1) die("tcgetpgrp");
  check(pgrp > 0, "foreground pgrp is positive");

  self_pgrp = getpgrp();
  if (self_pgrp == -1) die("getpgrp");
  check(self_pgrp > 0, "process pgrp is positive");

  if (tcsetpgrp(fd, self_pgrp) == -1) die("tcsetpgrp");
  pgrp = tcgetpgrp(fd);
  if (pgrp == -1) die("tcgetpgrp after tcsetpgrp");
  check(pgrp == self_pgrp, "foreground pgrp follows tcsetpgrp");

  if (tcgetattr(fd, &tio) == -1) die("tcgetattr");
  check(tio.c_iflag & ICRNL, "default ICRNL");
  check(tio.c_iflag & IXON, "default IXON");
  check(tio.c_oflag & OPOST, "default OPOST");
#ifdef ONLCR
  check(tio.c_oflag & ONLCR, "default ONLCR");
#endif
  check(tio.c_lflag & ICANON, "default ICANON");
  check(tio.c_lflag & ECHO, "default ECHO");
  check(tio.c_lflag & ISIG, "default ISIG");
  check(tio.c_lflag & IEXTEN, "default IEXTEN");
  check(tio.c_cc[VINTR] == 3, "VINTR default");
  check(tio.c_cc[VEOF] == 4, "VEOF default");
  check(tio.c_cc[VERASE] == 0x7f, "VERASE default");
  check(cfgetospeed(&tio) == B38400, "default speed");

  raw = tio;
  cfmakeraw(&raw);
  if (tcsetattr(fd, TCSANOW, &raw) == -1) die("tcsetattr raw");
  if (tcgetattr(fd, &got) == -1) die("tcgetattr raw");
  check(!(got.c_lflag & ICANON), "raw ICANON cleared");
  check(!(got.c_lflag & ECHO), "raw ECHO cleared");
  check(!(got.c_lflag & ISIG), "raw ISIG cleared");
  check(got.c_cc[VMIN] == 1, "raw VMIN persisted");
  check(got.c_cc[VTIME] == 0, "raw VTIME persisted");

  if (tcsetattr(fd, TCSANOW, &tio) == -1) die("tcsetattr restore");
  puts("tty_job_control_ioctl ok");
  return 0;
}
