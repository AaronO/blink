// Repro: mimic Go runtime's forkAndExecInChild, which (a) has already
// started extra OS threads (Go's runtime always is multithreaded) and
// (b) forks via a raw clone(2) syscall with CLONE_VFORK|CLONE_VM|SIGCHLD
// (posix_spawn-style vfork), not plain fork(). See
// go/src/syscall/exec_linux.go forkAndExecInChild1: flags |= CLONE_VFORK|CLONE_VM.
#define _GNU_SOURCE
#include <errno.h>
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
    puts("child says hi");
    return 37;
  }

  // Start a background thread first, just like the Go runtime always
  // has more than one OS thread (sysmon etc) alive by the time user
  // code calls exec.Command().Run().
  pthread_t bg;
  if (pthread_create(&bg, 0, Idle, 0) != 0) {
    fprintf(stderr, "pthread_create failed: %s\n", strerror(errno));
    return 10;
  }

  long flags = CLONE_VFORK | CLONE_VM | SIGCHLD;
  long pid = syscall(SYS_clone, flags, 0, 0, 0, 0);
  if (pid == -1) {
    fprintf(stderr, "clone(CLONE_VFORK|CLONE_VM) failed: %s (errno=%d)\n",
            strerror(errno), errno);
    return 1;
  }
  if (pid == 0) {
    char *args[] = {argv[0], "child", 0};
    extern char **environ;
    syscall(SYS_execve, argv[0], args, environ);
    // execve only returns on failure. under real vfork semantics the
    // calling (parent) thread is suspended until this happens, so it's
    // safe to write here.
    fprintf(stderr, "execve failed in child: %s\n", strerror(errno));
    _exit(111);
  }

  int status;
  if (waitpid(pid, &status, 0) != pid) {
    fprintf(stderr, "waitpid failed: %s\n", strerror(errno));
    return 2;
  }
  if (!WIFEXITED(status)) {
    fprintf(stderr, "child did not exit normally: %#x\n", status);
    return 3;
  }
  if (WEXITSTATUS(status) != 37) {
    fprintf(stderr, "wrong child exit status: %d\n", WEXITSTATUS(status));
    return 4;
  }
  printf("parent saw %d\n", WEXITSTATUS(status));
  return 0;
}
