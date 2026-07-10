// musl forkpty() sequence test: unlike pty_basic (slave opened by the
// CHILD after setsid), musl's openpty/forkpty opens the slave in the
// PARENT, forks (fd table share), the child does setsid + TIOCSCTTY +
// dup2(slave -> 0/1/2) + closes the originals, and the PARENT closes its
// slave fd. The slave endpoint must stay open while ANY process holds ANY
// fd referencing it: after the parent's close, a master read must BLOCK
// (the child is alive, reading stdin forever), not return EIO.
//
// This is the exact sequence havoc drives; regression: master read
// returned EIO in a loop ("could not read from pty: I/O error").
//
// Build: zig cc -target x86_64-linux-musl -static -Os pty_forkpty.c
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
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

static int ChildMain(void) {
  char c;
  ssize_t n;
  if (write(1, "child-up\n", 9) != 9) _exit(104);
  // cat-stdin: block on stdin forever; report EOF/error distinctly
  for (;;) {
    n = read(0, &c, 1);
    if (n == 1) continue;
    if (n == 0) {
      write(1, "child-eof\n", 10);
      _exit(105);
    }
    write(1, "child-err\n", 10);
    _exit(106);
  }
}

int main(int argc, char **argv) {
  int mfd, sfd, unlock = 0, unit = -1, wstatus;
  char slavepath[64], acc[4096];
  struct pollfd pfd;
  pid_t pid;
  int do_exec = argc > 1 && !strcmp(argv[1], "--exec");

  if (argc > 1 && !strcmp(argv[1], "--child")) return ChildMain(), 0;

  // openpty(), exactly as musl does it: everything in the parent
  if ((mfd = open("/dev/ptmx", O_RDWR | O_NOCTTY)) == -1) {
    return fail_errno("open(/dev/ptmx)");
  }
  if (ioctl(mfd, TIOCSPTLCK, &unlock)) return fail_errno("TIOCSPTLCK");
  if (ioctl(mfd, TIOCGPTN, &unit)) return fail_errno("TIOCGPTN");
  snprintf(slavepath, sizeof(slavepath), "/dev/pts/%d", unit);
  if ((sfd = open(slavepath, O_RDWR | O_NOCTTY)) == -1) {
    return fail_errno("open(slave) in parent");
  }

  // forkpty() child half: login_tty(sfd)
  if ((pid = fork()) == -1) return fail_errno("fork");
  if (!pid) {
    close(mfd);
    if (setsid() == -1) _exit(101);
    if (ioctl(sfd, TIOCSCTTY, 0)) _exit(102);
    if (dup2(sfd, 0) != 0 || dup2(sfd, 1) != 1 || dup2(sfd, 2) != 2) {
      _exit(103);
    }
    if (sfd > 2) close(sfd);
    if (do_exec) {
      // havoc-style: exec a fresh program image with the pty on 0/1/2;
      // the endpoint must survive OwcExecveCoop's fd-table move.
      char *child_argv[3];
      child_argv[0] = argv[0];
      child_argv[1] = (char *)"--child";
      child_argv[2] = 0;
      execv(argv[0], child_argv);
      _exit(107);
    }
    ChildMain();
  }

  // forkpty() parent half: drop the slave fd
  close(sfd);

  acc[0] = 0;
  if (read_until(mfd, "child-up\r\n", acc, sizeof(acc))) {
    fprintf(stderr, "FAIL: child never came up: %.200s\n", acc);
    return 1;
  }

  // the child is alive and blocked reading the slave: the master must have
  // NOTHING readable (no POLLHUP/POLLERR), and reads must not fail EIO
  pfd.fd = mfd;
  pfd.events = POLLIN;
  pfd.revents = 0;
  switch (poll(&pfd, 1, 500)) {
    case 0:
      break;  // timed out: correct, nothing to read
    case 1:
      fprintf(stderr, "FAIL: unexpected master readiness revents=%#x\n",
              pfd.revents);
      if (read(mfd, acc, sizeof(acc) - 1) == -1) {
        fprintf(stderr, "      master read errno=%d %s\n", errno,
                strerror(errno));
      }
      return 1;
    default:
      return fail_errno("poll(master)");
  }
  if (kill(pid, 0)) return fail_errno("kill(child, 0): child died");

  // type at the child: default termios echoes it back through the master,
  // proving the slave endpoint is still fully wired
  if (write(mfd, "x", 1) != 1) return fail_errno("write(master)");
  if (read_until(mfd, "x", acc, sizeof(acc))) {
    fprintf(stderr, "FAIL: echo lost after parent slave close\n");
    return 1;
  }

  if (kill(pid, SIGKILL)) return fail_errno("kill(child, SIGKILL)");
  if (waitpid(pid, &wstatus, 0) != pid) return fail_errno("waitpid");
  if (!WIFSIGNALED(wstatus) || WTERMSIG(wstatus) != SIGKILL) {
    fprintf(stderr, "FAIL: child status %#x (expected SIGKILL death)\n",
            wstatus);
    return 1;
  }
  close(mfd);
  printf("OK pty_forkpty\n");
  return 0;
}
