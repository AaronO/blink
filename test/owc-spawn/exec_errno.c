// Repro for go-run's "fork/exec .../asm: invalid argument": execve
// failures inside the coop scheduler reported a STALE host errno
// (EINVAL/EBADF/whatever the host last set) instead of the real reason,
// because CanEmulateExecutable() restored the pre-call errno even on
// failure. Go surfaces the child's execve errno verbatim through its
// status pipe, so users saw "invalid argument" for what was really a
// permissions problem (e.g. tar-extracted toolchains losing +x bits).
//
// This test is self-contained: it fabricates its targets in /tmp and
// checks that execve (via vfork-style clone like Go's os/exec, matching
// vfork_pipe_capture.c) reports the errno real Linux would:
//   - mode 0644 regular file            -> EACCES
//   - mode 0755 non-executable garbage  -> ENOEXEC
//   - missing path                      -> ENOENT
//   - shebang pointing at missing interp -> ENOENT
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <sys/stat.h>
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

extern char **environ;

static char child_stack[256 * 1024];

struct ctx {
  const char *target;
  int statuswr;
};

static int childfn(void *arg) {
  struct ctx *c = (struct ctx *)arg;
  char *args[] = {(char *)c->target, 0};
  execve(c->target, args, environ);
  int e = errno;
  ssize_t n = write(c->statuswr, &e, sizeof(e));
  (void)n;
  _exit(127);
}

// polluting errno before the spawn mimics go's child, which runs dup2 and
// fcntl calls (and in the wild whatever stale value the HOST last set);
// the old code leaked exactly this value to the caller
static int spawn_get_execve_errno(const char *target) {
  int status[2];
  if (pipe(status)) return -1;
  errno = EINVAL;
  struct ctx c = {target, status[1]};
  int pid = clone(childfn, child_stack + sizeof(child_stack),
                  CLONE_VM | CLONE_VFORK | SIGCHLD, &c);
  if (pid == -1) return -1;
  close(status[1]);
  int execerr = 0;
  ssize_t sn = read(status[0], &execerr, sizeof(execerr));
  close(status[0]);
  waitpid(pid, 0, 0);
  return sn == sizeof(execerr) ? execerr : 0;
}

static int write_file(const char *path, const char *data, size_t len,
                      int mode) {
  int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, mode);
  if (fd == -1) return -1;
  if (write(fd, data, len) != (ssize_t)len) return -1;
  if (fchmod(fd, mode) == -1) return -1;  // ignore umask
  return close(fd);
}

static int failures = 0;

static void expect_errno(const char *what, const char *target, int want) {
  int got = spawn_get_execve_errno(target);
  if (got == want) {
    printf("ok: %s -> errno=%d (%s)\n", what, got, strerror(got));
  } else {
    printf("FAIL: %s -> errno=%d (%s), want %d (%s)\n", what, got,
           strerror(got), want, strerror(want));
    ++failures;
  }
}

int main(void) {
  mkdir("/tmp", 0777);  // sandbox roots may lack it; EEXIST is fine
  unlink("/tmp/exec_errno_noexec");
  unlink("/tmp/exec_errno_garbage");
  unlink("/tmp/exec_errno_shebang");
  // regular file without +x (what tar-without-mode-preservation produces)
  if (write_file("/tmp/exec_errno_noexec", "\177ELFjunk", 8, 0644)) {
    perror("write /tmp/exec_errno_noexec");
    return 2;
  }
  // executable file that isn't a supported binary format
  if (write_file("/tmp/exec_errno_garbage", "\000NOTELF\000", 8, 0755)) {
    perror("write /tmp/exec_errno_garbage");
    return 2;
  }
  // shebang pointing at a missing interpreter
  if (write_file("/tmp/exec_errno_shebang", "#!/no/such/interp\n", 18, 0755)) {
    perror("write /tmp/exec_errno_shebang");
    return 2;
  }

  expect_errno("exec 0644 file", "/tmp/exec_errno_noexec", EACCES);
  expect_errno("exec non-ELF 0755 file", "/tmp/exec_errno_garbage", ENOEXEC);
  expect_errno("exec missing path", "/tmp/exec_errno_missing", ENOENT);
  expect_errno("exec shebang w/ missing interp", "/tmp/exec_errno_shebang",
               ENOENT);

  if (failures) {
    printf("%d failures\n", failures);
    return 1;
  }
  printf("all exec errno checks passed\n");
  return 0;
}
