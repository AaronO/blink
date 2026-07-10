// pty poll test: poll(master, POLLIN, -1) must PARK in the cooperative
// scheduler (not starve the child), wake when the slave writes, and report
// POLLHUP once every slave fd is closed.
//
// Build: zig cc -target x86_64-linux-musl -static -Os pty_poll.c -o pty_poll
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

static int fail_errno(const char *what) {
  fprintf(stderr, "FAIL: %s errno=%d %s\n", what, errno, strerror(errno));
  return 1;
}

int main(void) {
  int mfd, sfd, unit = -1, wstatus;
  char slavepath[64], buf[256];
  struct pollfd pfd;
  struct timespec ts = {0, 100 * 1000 * 1000};
  pid_t pid;
  ssize_t n;

  if ((mfd = posix_openpt(O_RDWR | O_NOCTTY)) == -1) {
    return fail_errno("posix_openpt");
  }
  if (grantpt(mfd) || unlockpt(mfd)) return fail_errno("grantpt/unlockpt");
  if (ioctl(mfd, TIOCGPTN, &unit)) return fail_errno("ioctl(TIOCGPTN)");
  snprintf(slavepath, sizeof(slavepath), "/dev/pts/%d", unit);

  if ((pid = fork()) == -1) return fail_errno("fork");
  if (!pid) {
    if (setsid() == -1) _exit(101);
    if ((sfd = open(slavepath, O_RDWR)) == -1) _exit(102);
    nanosleep(&ts, 0);  // make the parent actually block in poll()
    if (write(sfd, "late\n", 5) != 5) _exit(103);
    close(sfd);
    _exit(0);
  }

  pfd.fd = mfd;
  pfd.events = POLLIN;
  pfd.revents = 0;
  if (poll(&pfd, 1, -1) != 1) return fail_errno("poll(master)");
  if (!(pfd.revents & POLLIN)) {
    fprintf(stderr, "FAIL: poll revents %#x lacks POLLIN\n", pfd.revents);
    return 1;
  }
  if ((n = read(mfd, buf, sizeof(buf) - 1)) <= 0) {
    return fail_errno("read(master)");
  }
  buf[n] = 0;
  if (strcmp(buf, "late\r\n")) {
    fprintf(stderr, "FAIL: got %zd bytes %.32s\n", n, buf);
    return 1;
  }
  if (waitpid(pid, &wstatus, 0) != pid) return fail_errno("waitpid");

  // every slave fd is gone: POLLHUP, then EIO on read
  pfd.revents = 0;
  if (poll(&pfd, 1, 1000) != 1 || !(pfd.revents & POLLHUP)) {
    fprintf(stderr, "FAIL: no POLLHUP after slave close (revents %#x)\n",
            pfd.revents);
    return 1;
  }
  if (read(mfd, buf, sizeof(buf)) != -1 || errno != EIO) {
    fprintf(stderr, "FAIL: master read after hangup should be EIO\n");
    return 1;
  }
  close(mfd);
  printf("OK pty_poll\n");
  return 0;
}
