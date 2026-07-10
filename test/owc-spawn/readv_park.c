// Blocking readv must park in the coop scheduler like read does.
//
// musl stdio reads via readv; before the SysPreadv2 park fix a blocking
// readv on an empty pipe leaked EAGAIN to the guest, musl set F_ERR, and
// fgets-based REPLs went dead. Mirrors vfork_exec_slow's slow-writer
// pattern with readv on the reading side.
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

int main(void) {
  int p[2];
  char a[4], b[16];
  struct iovec iov[2] = {{a, sizeof(a)}, {b, sizeof(b)}};
  if (pipe(p)) return 2;
  pid_t pid = fork();
  if (pid < 0) return 3;
  if (pid == 0) {
    struct timespec ts = {0, 300 * 1000 * 1000};
    close(p[0]);
    nanosleep(&ts, 0);
    write(p[1], "late\n", 5);
    close(p[1]);
    _exit(0);
  }
  close(p[1]);
  ssize_t rc = readv(p[0], iov, 2);
  if (rc < 0) {
    fprintf(stderr, "FAIL: readv rc=%zd errno=%d (EAGAIN leak)\n", rc, errno);
    return 1;
  }
  if (rc < 4 || memcmp(a, "late", 4) != 0) {
    fprintf(stderr, "FAIL: readv rc=%zd content mismatch\n", rc);
    return 1;
  }
  waitpid(pid, 0, 0);
  printf("readv_park ok\n");
  return 0;
}
