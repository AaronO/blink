// Repro matching go/src/syscall/exec_linux.go's forkAndExecInChild1
// more closely than vfork_threaded.c: after clone(CLONE_VFORK|CLONE_VM),
// the child dup3()s a pipe write-end onto fd 1 (stdout) with O_CLOEXEC,
// closes the original pipe fd, then execve()s a program that writes to
// stdout. The parent reads the pipe to capture that output. This is
// exactly os/exec's Output()/CombinedOutput() path, which `go run`
// uses internally to run `go tool compile -V=full` and capture its
// stdout. See also vfork_threaded.c for the simpler inherited-stdio
// case, which passes; if this one fails but that one doesn't, the bug
// is specifically in fd-table handling across the vfork-style clone
// (dup3/close in the child not being visible where the parent reads).
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef CLONE_VM
#define CLONE_VM 0x00000100
#endif
#ifndef CLONE_VFORK
#define CLONE_VFORK 0x00004000
#endif

static void *Idle(void *arg) {
  (void)arg;
  for (;;) pause();
  return 0;
}

int main(int argc, char *argv[]) {
  if (argc > 1 && !strcmp(argv[1], "child")) {
    const char msg[] = "hello from child stdout\n";
    long wrc = syscall(SYS_write, 1, msg, sizeof(msg) - 1);
    char dbg[64];
    int n = snprintf(dbg, sizeof(dbg), "child: write(1,...) -> %ld errno=%d\n",
                      wrc, wrc < 0 ? errno : 0);
    syscall(SYS_write, 2, dbg, n);
    return 0;
  }

  pthread_t bg;
  if (pthread_create(&bg, 0, Idle, 0) != 0) {
    fprintf(stderr, "pthread_create failed: %s\n", strerror(errno));
    return 10;
  }

  int pfd[2];
  if (pipe(pfd) == -1) {
    fprintf(stderr, "pipe failed: %s\n", strerror(errno));
    return 11;
  }

  long flags = CLONE_VFORK | CLONE_VM | SIGCHLD;
  long pid = syscall(SYS_clone, flags, 0, 0, 0, 0);
  if (pid == -1) {
    fprintf(stderr, "clone failed: %s (errno=%d)\n", strerror(errno), errno);
    return 1;
  }
  if (pid == 0) {
    // child: dup3 the pipe write end onto fd 1 (no CLOEXEC: must survive
    // exec), then close the now-unneeded original pipe fds.
    if (syscall(SYS_dup3, pfd[1], 1, 0) == -1) {
      char msg[64];
      int n = snprintf(msg, sizeof(msg), "child dup3 failed: %d\n", errno);
      syscall(SYS_write, 2, msg, n);
      syscall(SYS_exit, 111);
    }
    syscall(SYS_close, pfd[0]);
    syscall(SYS_close, pfd[1]);
    char *args[] = {argv[0], "child", 0};
    extern char **environ;
    syscall(SYS_execve, argv[0], args, environ);
    char msg[64];
    int n = snprintf(msg, sizeof(msg), "child execve failed: %d\n", errno);
    syscall(SYS_write, 2, msg, n);
    syscall(SYS_exit, 112);
  }

  close(pfd[1]);
  char buf[256];
  ssize_t n = read(pfd[0], buf, sizeof(buf) - 1);
  int read_errno = n < 0 ? errno : 0;
  close(pfd[0]);

  int status;
  if (waitpid(pid, &status, 0) != pid) {
    fprintf(stderr, "waitpid failed: %s\n", strerror(errno));
    return 2;
  }
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    fprintf(stderr, "child failed: status=%#x\n", status);
    return 3;
  }
  if (n <= 0) {
    fprintf(stderr,
            "BUG: read %zd bytes from capture pipe (errno=%d: %s)\n", n,
            read_errno, read_errno ? strerror(read_errno) : "none");
    return 4;
  }
  buf[n] = 0;
  printf("parent captured: %s", buf);
  return 0;
}
