#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/signalfd.h>
#include <sys/syscall.h>
#include <unistd.h>

static int signal_fd = -1;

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

static void* creator(void* unused) {
  (void)unused;
  sigset_t mask;
  sigemptyset(&mask);
  sigaddset(&mask, SIGUSR1);
  sigaddset(&mask, SIGRTMIN);
  signal_fd = signalfd(-1, &mask, SFD_CLOEXEC | SFD_NONBLOCK);
  return 0;
}

int main(void) {
  sigset_t mask;
  sigemptyset(&mask);
  sigaddset(&mask, SIGUSR1);
  sigaddset(&mask, SIGRTMIN);
  if (pthread_sigmask(SIG_BLOCK, &mask, 0)) fail("pthread_sigmask");

  pthread_t thread;
  if (pthread_create(&thread, 0, creator, 0)) fail("pthread_create");
  if (pthread_join(thread, 0)) fail("pthread_join");
  check(signal_fd >= 0, "signalfd survives creating-thread exit");

  pid_t pid = getpid();
  pid_t tid = (pid_t)syscall(SYS_gettid);
  if (syscall(SYS_tgkill, pid, tid, SIGRTMIN)) fail("tgkill rt 1");
  if (syscall(SYS_tgkill, pid, tid, SIGRTMIN)) fail("tgkill rt 2");
  struct signalfd_siginfo info[2];
  ssize_t got = read(signal_fd, info, sizeof(info));
  check(got == (ssize_t)sizeof(info), "realtime signals queue FIFO records");
  for (int i = 0; i < 2; i++) {
    check(info[i].ssi_signo == SIGRTMIN, "realtime signo");
    check(info[i].ssi_code == SI_TKILL, "thread-directed SI_TKILL metadata");
    check(info[i].ssi_pid == (uint32_t)pid, "thread-directed sender pid");
  }

  if (kill(pid, SIGUSR1)) fail("kill standard 1");
  if (kill(pid, SIGUSR1)) fail("kill standard 2");
  got = read(signal_fd, info, sizeof(info));
  check(got == (ssize_t)sizeof(info[0]), "standard signals coalesce");
  check(info[0].ssi_signo == SIGUSR1, "standard signo");
  check(info[0].ssi_code == SI_USER, "process-directed SI_USER metadata");
  check(info[0].ssi_pid == (uint32_t)pid, "process-directed sender pid");
  errno = 0;
  check(read(signal_fd, info, sizeof(info)) == -1 && errno == EAGAIN,
        "queue drained");

  sigemptyset(&mask);
  sigaddset(&mask, SIGUSR2);
  check(signalfd(signal_fd, &mask, 0) == signal_fd, "mask replacement");
  close(signal_fd);
  puts("signalfd_records ok");
  return 0;
}
