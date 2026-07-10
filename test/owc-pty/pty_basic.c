// Unix98 pty acceptance test for the OWC build.
//
// Exercises the exact sequence a terminal emulator (foot/havoc) performs:
//   open /dev/ptmx -> grantpt/unlockpt/ptsname (TIOCSPTLCK/TIOCGPTN) ->
//   TIOCSWINSZ -> fork -> child: setsid + open slave + TIOCSCTTY +
//   dup2(0/1/2) -> talk both ways through the line discipline.
//
// Checks: locked-slave EIO, ONLCR (\n -> \r\n) on output, ICRNL + canonical
// input with ECHO, winsize propagation, waitpid, and EIO on the master once
// every slave fd is gone.
//
// Build: zig cc -target x86_64-linux-musl -static -Os pty_basic.c -o pty_basic
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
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

static int fail_msg(const char *what) {
  fprintf(stderr, "FAIL: %s\n", what);
  return 1;
}

// reads from fd until `want` appears in the accumulated buffer.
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
  int mfd, sfd, unit = -1, locked = 1;
  char slavepath[64], acc[4096];
  struct winsize ws, gws;
  pid_t pid;
  int wstatus;

  if ((mfd = posix_openpt(O_RDWR | O_NOCTTY)) == -1) {
    return fail_errno("posix_openpt");
  }
  if (grantpt(mfd)) return fail_errno("grantpt");
  if (ioctl(mfd, TIOCGPTN, &unit)) return fail_errno("ioctl(TIOCGPTN)");
  snprintf(slavepath, sizeof(slavepath), "/dev/pts/%d", unit);
  fprintf(stderr, "pts unit %d -> %s\n", unit, slavepath);

  // slave must be locked until unlockpt (Linux: EIO)
  if ((sfd = open(slavepath, O_RDWR | O_NOCTTY)) != -1 || errno != EIO) {
    return fail_msg("locked slave open should fail with EIO");
  }
  if (unlockpt(mfd)) return fail_errno("unlockpt");
  locked = 0;
  (void)locked;

  memset(&ws, 0, sizeof(ws));
  ws.ws_row = 25;
  ws.ws_col = 100;
  if (ioctl(mfd, TIOCSWINSZ, &ws)) return fail_errno("ioctl(TIOCSWINSZ)");

  if ((pid = fork()) == -1) return fail_errno("fork");
  if (!pid) {
    // child: become a session leader with the slave as controlling tty
    char line[128];
    ssize_t n;
    if (setsid() == -1) _exit(101);
    if ((sfd = open(slavepath, O_RDWR)) == -1) _exit(102);
    if (ioctl(sfd, TIOCSCTTY, 0)) _exit(103);
    if (dup2(sfd, 0) != 0 || dup2(sfd, 1) != 1 || dup2(sfd, 2) != 2) {
      _exit(104);
    }
    if (sfd > 2) close(sfd);
    close(mfd);
    if (!isatty(1)) _exit(105);
    memset(&gws, 0, sizeof(gws));
    if (ioctl(1, TIOCGWINSZ, &gws)) _exit(106);
    if (gws.ws_row != 25 || gws.ws_col != 100) _exit(107);
    if (write(1, "hello-from-pty\n", 15) != 15) _exit(108);
    // canonical read: parent types "ping\r"; ICRNL turns it into "ping\n"
    n = read(0, line, sizeof(line));
    if (n != 5 || memcmp(line, "ping\n", 5)) _exit(109);
    if (write(1, "got:ping\n", 9) != 9) _exit(110);
    _exit(0);
  }

  // parent: expect ONLCR-processed output
  acc[0] = 0;
  if (read_until(mfd, "hello-from-pty\r\n", acc, sizeof(acc))) {
    return fail_msg("did not receive hello-from-pty\\r\\n on master");
  }
  // type a line; expect the ECHO first, then the child's reply
  if (write(mfd, "ping\r", 5) != 5) return fail_errno("write(master)");
  if (read_until(mfd, "ping\r\n", acc, sizeof(acc))) {
    return fail_msg("echo of typed line not seen on master");
  }
  if (read_until(mfd, "got:ping\r\n", acc, sizeof(acc))) {
    return fail_msg("child reply not seen on master");
  }
  if (waitpid(pid, &wstatus, 0) != pid) return fail_errno("waitpid");
  if (!WIFEXITED(wstatus) || WEXITSTATUS(wstatus)) {
    fprintf(stderr, "FAIL: child status %#x (exit %d)\n", wstatus,
            WIFEXITED(wstatus) ? WEXITSTATUS(wstatus) : -1);
    return 1;
  }

  // all slave fds are gone now: master must drain then report EIO
  for (;;) {
    char buf[256];
    ssize_t n = read(mfd, buf, sizeof(buf));
    if (n > 0) continue;
    if (n == -1 && errno == EIO) break;
    return fail_msg("master read after slave close should be EIO");
  }
  close(mfd);
  printf("OK pty_basic\n");
  return 0;
}
