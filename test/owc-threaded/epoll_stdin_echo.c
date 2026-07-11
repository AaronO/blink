// Interactive-stdin liveness probe mirroring Bun/JSC's parking pattern:
// register fd 0 in an epoll set, block in epoll_wait(-1) (NO timeout — the
// host must wake us on input; a poll-timeout loop would mask wake bugs),
// then read the readiness via preadv2(RWF_NOWAIT) exactly like Bun's stdin
// reader (blink used to EINVAL on any preadv2 flags). Echo each chunk back
// as GOT:<bytes>, exit on a leading 'q'.
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>

#ifndef RWF_NOWAIT
#define RWF_NOWAIT 0x00000008
#endif

static ssize_t read_nowait(int fd, void *buf, size_t len) {
  struct iovec iov = {buf, len};
  return syscall(SYS_preadv2, fd, &iov, 1, (long)-1, (long)-1, RWF_NOWAIT);
}

int main(void) {
  setvbuf(stdout, 0, _IONBF, 0);
  int ep = epoll_create1(0);
  if (ep < 0) return 1;
  struct epoll_event ev = {0};
  ev.events = EPOLLIN;
  ev.data.fd = 0;
  if (epoll_ctl(ep, EPOLL_CTL_ADD, 0, &ev) != 0) return 2;
  printf("READY\n");
  for (;;) {
    struct epoll_event out;
    int n = epoll_wait(ep, &out, 1, -1);
    if (n < 0) return 3;
    if (n == 0) continue;
    char buf[256];
    ssize_t got = read_nowait(0, buf, sizeof(buf) - 1);
    if (got < 0 && errno == EAGAIN) continue;  // spurious readiness
    if (got < 0) {
      printf("READERR:%d\n", errno);
      return 4;
    }
    if (got == 0) {
      printf("EOF\n");
      return 0;
    }
    buf[got] = 0;
    printf("GOT:%s\n", buf);
    if (buf[0] == 'q') return 0;
  }
}
