#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(void) {
  char ch = 0;
  int dupfd;
  int flags;
  int fds[2];
  if (pipe2(fds, O_CLOEXEC) == -1) {
    fprintf(stderr, "pipe2 failed errno=%d %s\n", errno, strerror(errno));
    return 1;
  }
  if ((flags = fcntl(fds[0], F_GETFD)) == -1 || !(flags & FD_CLOEXEC)) {
    fprintf(stderr, "read end cloexec missing flags=%d errno=%d\n", flags,
            errno);
    return 2;
  }
  if ((flags = fcntl(fds[1], F_GETFD)) == -1 || !(flags & FD_CLOEXEC)) {
    fprintf(stderr, "write end cloexec missing flags=%d errno=%d\n", flags,
            errno);
    return 3;
  }
  if (write(fds[1], "x", 1) != 1) {
    fprintf(stderr, "pipe write failed errno=%d %s\n", errno, strerror(errno));
    return 4;
  }
  if (read(fds[0], &ch, 1) != 1 || ch != 'x') {
    fprintf(stderr, "pipe read failed ch=%d errno=%d %s\n", ch, errno,
            strerror(errno));
    return 5;
  }
  if ((dupfd = fcntl(fds[0], F_DUPFD_CLOEXEC, 10)) == -1) {
    fprintf(stderr, "pipe dup failed errno=%d %s\n", errno, strerror(errno));
    return 6;
  }
  close(dupfd);
  close(fds[0]);
  close(fds[1]);
  puts("pipe2_probe ok");
  return 0;
}
