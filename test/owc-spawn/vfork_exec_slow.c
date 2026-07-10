// Slow-writer variant of vfork_pipe_capture.c: after vfork+exec, the
// child sleeps before writing so the parent's pipe read runs FIRST.
// This distinguishes real pipe EOF semantics (EAGAIN/park while writers
// remain, EOF only after the last write end closes) from
// write-before-read luck. Go binaries hit exactly this: the runtime
// takes ~100ms of emulated startup before main() writes, and a host
// whose pipes lack writer refcounts hands the parent a false EOF
// (go run's buildID capture returned empty on the node harness).
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef CLONE_VM
#define CLONE_VM 0x00000100
#endif
#ifndef CLONE_VFORK
#define CLONE_VFORK 0x00004000
#endif

extern char **environ;

static char child_stack[256 * 1024];

struct ctx {
  const char *self;
  int wr;
};

static int childfn(void *arg) {
  struct ctx *c = (struct ctx *)arg;
  if (dup2(c->wr, 1) == -1) _exit(125);
  close(c->wr);
  char *args[] = {(char *)c->self, "child", 0};
  execve(c->self, args, environ);
  _exit(127);
}

int main(int argc, char *argv[]) {
  if (argc > 1 && !strcmp(argv[1], "child")) {
    // exec'd image: give the parent time to reach its read first
    struct timespec ts = {0, 300 * 1000 * 1000};
    nanosleep(&ts, 0);
    ssize_t n = write(1, "late hello through pipe\n", 24);
    return n == 24 ? 0 : 1;
  }
  int out[2];
  if (pipe(out)) return 2;
  struct ctx c = {argv[0], out[1]};
  int pid = clone(childfn, child_stack + sizeof(child_stack),
                  CLONE_VM | CLONE_VFORK | SIGCHLD, &c);
  if (pid == -1) {
    perror("clone");
    return 2;
  }
  close(out[1]);
  char buf[256];
  ssize_t n, total = 0;
  while ((n = read(out[0], buf, sizeof(buf) - 1)) > 0) {
    buf[n] = 0;
    fputs(buf, stdout);
    total += n;
  }
  int ws = 0;
  waitpid(pid, &ws, 0);
  if (total != 24) {
    printf("FAIL: captured %zd bytes (want 24), child status=%d\n", total, ws);
    return 1;
  }
  printf("ok: slow writer captured through pipe\n");
  return 0;
}
