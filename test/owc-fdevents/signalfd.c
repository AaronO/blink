#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/signalfd.h>
#include <unistd.h>

static void die(const char *msg) {
  fprintf(stderr, "%s: %s\n", msg, strerror(errno));
  _exit(1);
}

int main(void) {
  int fd;
  int rc;
  sigset_t mask;
  struct pollfd pfd;
  struct signalfd_siginfo si;

  sigemptyset(&mask);
  sigaddset(&mask, SIGUSR1);
  if (sigprocmask(SIG_BLOCK, &mask, 0)) die("sigprocmask");

  fd = signalfd(-1, &mask, SFD_CLOEXEC);
  if (fd < 0) die("signalfd");

  if (raise(SIGUSR1)) die("raise");

  pfd.fd = fd;
  pfd.events = POLLIN;
  pfd.revents = 0;
  rc = poll(&pfd, 1, 1000);
  if (rc != 1) {
    fprintf(stderr, "poll returned %d revents=%#x errno=%d\n", rc,
            pfd.revents, errno);
    return 1;
  }

  memset(&si, 0, sizeof(si));
  if (read(fd, &si, sizeof(si)) != sizeof(si)) die("read");
  if (si.ssi_signo != SIGUSR1) {
    fprintf(stderr, "bad signo %u\n", si.ssi_signo);
    return 1;
  }

  printf("signalfd ok signo=%u\n", si.ssi_signo);
  return 0;
}
