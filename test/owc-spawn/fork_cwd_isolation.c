// Repro for the "global g_cwdinfo" bug: blink/vfs.c keeps a single
// process-wide `struct VfsInfo *g_cwdinfo`, not one per `struct System`.
// Under OWC's cooperative scheduler multiple guest processes (each its
// own struct System, via OwcRealFork) coexist in one wasm instance, so
// a chdir() in a CHILD process (e.g. Go's internal helper processes,
// or posix_spawn-style Dir handling) clobbers the PARENT's cwd too.
//
// This matches user-observed failure: after `cd /workspace`, a forked
// child (go's compile/link tool invocations chdir to a private WORK
// tmp dir before exec) corrupts the parent shell's notion of cwd, so
// later relative opens from the parent fail with ENOENT even though
// the parent itself never called chdir().
#include <stdio.h>
#include <errno.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

int main(void) {
  if (mkdir("/cwd_a", 0755) == -1 && errno != EEXIST) {
    fprintf(stderr, "mkdir /cwd_a failed: %s\n", strerror(errno));
    return 10;
  }
  if (mkdir("/cwd_b", 0755) == -1 && errno != EEXIST) {
    fprintf(stderr, "mkdir /cwd_b failed: %s\n", strerror(errno));
    return 11;
  }
  FILE *fa = fopen("/cwd_a/marker", "w");
  if (!fa) {
    fprintf(stderr, "create marker failed: %s\n", strerror(errno));
    return 12;
  }
  fclose(fa);

  // Parent process establishes its own cwd.
  if (chdir("/cwd_a") == -1) {
    fprintf(stderr, "parent chdir failed: %s\n", strerror(errno));
    return 1;
  }

  pid_t pid = fork();
  if (pid == -1) {
    fprintf(stderr, "fork failed: %s\n", strerror(errno));
    return 2;
  }
  if (pid == 0) {
    // Child changes ITS OWN cwd, like a posix_spawn-style helper does
    // before execve (Go's fork+chdir+exec for cmd.Dir, or the "go tool
    // compile" work-dir setup). This must NOT affect the parent.
    if (chdir("/cwd_b") == -1) {
      fprintf(stderr, "child chdir failed: %s\n", strerror(errno));
      _exit(3);
    }
    struct stat st;
    if (stat("marker", &st) == 0) {
      fprintf(stderr, "child unexpectedly sees parent's marker\n");
      _exit(4);
    }
    _exit(0);
  }

  int status;
  if (waitpid(pid, &status, 0) != pid) {
    fprintf(stderr, "waitpid failed: %s\n", strerror(errno));
    return 5;
  }
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    fprintf(stderr, "child failed: status=%#x\n", status);
    return 6;
  }

  // Parent's cwd must still be /cwd_a: relative "marker" must
  // resolve there, independent of what the (already-exited) child did.
  struct stat st;
  if (stat("marker", &st) == -1) {
    fprintf(stderr,
            "BUG: parent lost its cwd after child chdir()'d: %s\n",
            strerror(errno));
    return 7;
  }
  printf("ok: parent cwd unaffected by child chdir\n");
  return 0;
}
