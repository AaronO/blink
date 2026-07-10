// pty ISIG test: a ^C byte written to the master must deliver SIGINT to
// the slave's foreground process group and kill the (spinning) child.
//
// Build: zig cc -target x86_64-linux-musl -static -Os pty_isig.c -o pty_isig
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

static int fail_errno(const char *what) {
  fprintf(stderr, "FAIL: %s errno=%d %s\n", what, errno, strerror(errno));
  return 1;
}

static int read_until(int fd, const char *want, char *acc, size_t cap) {
  size_t len = strlen(acc);
  while (!strstr(acc, want)) {
    ssize_t n;
    if (len + 1 >= cap) return -1;
    n = read(fd, acc + len, cap - len - 1);
    if (n <= 0) return -1;
    len += n;
    acc[len] = 0;
  }
  return 0;
}

int main(void) {
  int mfd, sfd, unit = -1, wstatus;
  char slavepath[64], acc[1024];
  pid_t pid;

  if ((mfd = posix_openpt(O_RDWR | O_NOCTTY)) == -1) {
    return fail_errno("posix_openpt");
  }
  if (grantpt(mfd) || unlockpt(mfd)) return fail_errno("grantpt/unlockpt");
  if (ioctl(mfd, TIOCGPTN, &unit)) return fail_errno("ioctl(TIOCGPTN)");
  snprintf(slavepath, sizeof(slavepath), "/dev/pts/%d", unit);

  if ((pid = fork()) == -1) return fail_errno("fork");
  if (!pid) {
    volatile unsigned spin = 0;
    if (setsid() == -1) _exit(101);
    if ((sfd = open(slavepath, O_RDWR)) == -1) _exit(102);
    if (ioctl(sfd, TIOCSCTTY, 0)) _exit(103);
    if (dup2(sfd, 0) != 0 || dup2(sfd, 1) != 1 || dup2(sfd, 2) != 2) {
      _exit(104);
    }
    if (sfd > 2) close(sfd);
    close(mfd);
    signal(SIGINT, SIG_DFL);
    if (write(1, "ready\n", 6) != 6) _exit(105);
    for (;;) ++spin;  // pure computation: no syscalls until the signal
  }

  acc[0] = 0;
  if (read_until(mfd, "ready\r\n", acc, sizeof(acc))) {
    fprintf(stderr, "FAIL: child never became ready\n");
    return 1;
  }
  if (write(mfd, "\x03", 1) != 1) return fail_errno("write(^C)");
  if (waitpid(pid, &wstatus, 0) != pid) return fail_errno("waitpid");
  if (!WIFSIGNALED(wstatus) || WTERMSIG(wstatus) != SIGINT) {
    fprintf(stderr, "FAIL: child status %#x (signaled=%d sig=%d)\n", wstatus,
            WIFSIGNALED(wstatus), WIFSIGNALED(wstatus) ? WTERMSIG(wstatus) : 0);
    return 1;
  }
  close(mfd);
  printf("OK pty_isig\n");
  return 0;
}
