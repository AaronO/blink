#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/signalfd.h>
#include <sys/wait.h>
#include <unistd.h>

static void fail(const char* what) {
  fprintf(stderr, "%s: %s\n", what, strerror(errno));
  exit(1);
}

int main(void) {
  sigset_t mask;
  sigemptyset(&mask);
  sigaddset(&mask, SIGUSR1);
  sigaddset(&mask, SIGUSR2);
  if (sigprocmask(SIG_BLOCK, &mask, 0)) fail("sigprocmask");
  int fd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);
  if (fd < 0) fail("signalfd");

  // Pending signals are not inherited across fork.
  if (kill(getpid(), SIGUSR2)) fail("queue parent signal");
  pid_t child = fork();
  if (child < 0) fail("fork");
  if (!child) {
    struct signalfd_siginfo info;
    errno = 0;
    if (read(fd, &info, sizeof(info)) != -1 || errno != EAGAIN) _exit(10);
    if (kill(getpid(), SIGUSR1)) _exit(11);
    if (read(fd, &info, sizeof(info)) != sizeof(info)) _exit(12);
    if (info.ssi_signo != SIGUSR1 || info.ssi_pid != (uint32_t)getpid())
      _exit(13);
    _exit(0);
  }
  int status;
  if (waitpid(child, &status, 0) != child) fail("waitpid");
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    fprintf(stderr, "child status=%d\n", status);
    return 1;
  }
  struct signalfd_siginfo info;
  if (read(fd, &info, sizeof(info)) != sizeof(info))
    fail("parent inherited fd read");
  if (info.ssi_signo != SIGUSR2 || info.ssi_pid != (uint32_t)getpid()) return 2;
  close(fd);
  puts("signalfd_fork ok");
  return 0;
}
