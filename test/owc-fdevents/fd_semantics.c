#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/resource.h>
#include <unistd.h>

static void fail(const char* what) {
  fprintf(stderr, "%s: %s\n", what, strerror(errno));
  exit(1);
}

static void check(int ok, const char* what) {
  if (!ok) {
    fprintf(stderr, "check failed: %s (errno=%d %s)\n", what, errno,
            strerror(errno));
    exit(1);
  }
}

static void write_eventfd(int fd, uint64_t value) {
  if (write(fd, &value, sizeof(value)) != sizeof(value)) fail("eventfd write");
}

static uint64_t read_eventfd(int fd) {
  uint64_t value;
  if (read(fd, &value, sizeof(value)) != sizeof(value)) fail("eventfd read");
  return value;
}

static void test_open_file_description_flags(void) {
  int fd = eventfd(0, 0);
  if (fd < 0) fail("eventfd flags");
  int alias = dup(fd);
  if (alias < 0) fail("dup flags");
  check(fcntl(alias, F_SETFL, O_NONBLOCK) == 0, "F_SETFL alias");
  check(fcntl(fd, F_GETFL) & O_NONBLOCK, "status flags shared by dup");
  check(fcntl(alias, F_SETFD, FD_CLOEXEC) == 0, "F_SETFD alias");
  check(!(fcntl(fd, F_GETFD) & FD_CLOEXEC), "FD_CLOEXEC descriptor local");
  errno = 0;
  uint64_t value;
  check(read(fd, &value, sizeof(value)) == -1 && errno == EAGAIN,
        "shared O_NONBLOCK takes effect");
  close(alias);
  close(fd);
}

static void test_eventfd_boundaries(void) {
  int fd = eventfd(2, EFD_SEMAPHORE | EFD_NONBLOCK);
  if (fd < 0) fail("eventfd semaphore");
  check(read_eventfd(fd) == 1, "semaphore first read");
  check(read_eventfd(fd) == 1, "semaphore second read");
  errno = 0;
  uint64_t value;
  check(read(fd, &value, sizeof(value)) == -1 && errno == EAGAIN,
        "semaphore empty EAGAIN");
  close(fd);

  fd = eventfd(0, EFD_NONBLOCK);
  if (fd < 0) fail("eventfd overflow");
  value = UINT64_MAX - 1;
  write_eventfd(fd, value);
  value = 1;
  errno = 0;
  check(write(fd, &value, sizeof(value)) == -1 && errno == EAGAIN,
        "overflow EAGAIN");
  check(read_eventfd(fd) == UINT64_MAX - 1, "full 64-bit counter");
  close(fd);
}

static void test_epoll_edges_and_oneshot(void) {
  int ep = epoll_create1(EPOLL_CLOEXEC);
  int fd = eventfd(0, EFD_NONBLOCK);
  if (ep < 0 || fd < 0) fail("epoll edge setup");
  struct epoll_event ev = {.events = EPOLLIN | EPOLLET, .data.u64 = 0x11};
  struct epoll_event out[4];
  if (epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev)) fail("epoll edge add");
  write_eventfd(fd, 1);
  check(epoll_wait(ep, out, 4, 0) == 1, "first ET delivery");
  check(epoll_wait(ep, out, 4, 0) == 0, "ET not repeated while ready");
  check(read_eventfd(fd) == 1, "drain ET source");
  write_eventfd(fd, 1);
  check(epoll_wait(ep, out, 4, 0) == 1,
        "new ET edge after drain without intermediate wait");
  check(read_eventfd(fd) == 1, "drain second edge");

  ev.events = EPOLLIN | EPOLLONESHOT;
  ev.data.u64 = 0x22;
  if (epoll_ctl(ep, EPOLL_CTL_MOD, fd, &ev)) fail("oneshot mod");
  write_eventfd(fd, 1);
  check(epoll_wait(ep, out, 4, 0) == 1 && out[0].data.u64 == 0x22,
        "oneshot first delivery");
  check(epoll_wait(ep, out, 4, 0) == 0, "oneshot disabled");
  ev.data.u64 = 0x23;
  if (epoll_ctl(ep, EPOLL_CTL_MOD, fd, &ev)) fail("oneshot rearm");
  check(epoll_wait(ep, out, 4, 0) == 1 && out[0].data.u64 == 0x23,
        "oneshot MOD rearm while ready");
  close(fd);
  close(ep);
}

static void test_dup_close_and_fd_reuse(void) {
  int ep = epoll_create1(0);
  int oldfd = eventfd(0, EFD_NONBLOCK);
  if (ep < 0 || oldfd < 0) fail("reuse setup");
  int alias = dup(oldfd);
  if (alias < 0) fail("reuse dup");
  struct epoll_event ev = {.events = EPOLLIN, .data.u64 = 0xaaaa};
  if (epoll_ctl(ep, EPOLL_CTL_ADD, oldfd, &ev)) fail("reuse old add");
  close(oldfd);
  int replacement = eventfd(0, EFD_NONBLOCK);
  if (replacement < 0) fail("reuse replacement");
  check(replacement == oldfd, "forced numeric fd reuse");
  ev.data.u64 = 0xbbbb;
  if (epoll_ctl(ep, EPOLL_CTL_ADD, replacement, &ev)) fail("reuse new add");
  write_eventfd(alias, 1);
  write_eventfd(replacement, 1);
  struct epoll_event out[4];
  int n = epoll_wait(ep, out, 4, 0);
  check(n == 2, "old OFD and reused numeric fd registered separately");
  unsigned seen = 0;
  for (int i = 0; i < n; ++i) {
    if (out[i].data.u64 == 0xaaaa) seen |= 1;
    if (out[i].data.u64 == 0xbbbb) seen |= 2;
  }
  check(seen == 3, "fd reuse did not retarget registration");
  close(replacement);
  close(alias);
  close(ep);
}

static void test_nested_epoll(void) {
  int inner = epoll_create1(0);
  int outer = epoll_create1(0);
  int fd = eventfd(0, EFD_NONBLOCK);
  if (inner < 0 || outer < 0 || fd < 0) fail("nested setup");
  struct epoll_event ev = {.events = EPOLLIN, .data.u64 = 1};
  if (epoll_ctl(inner, EPOLL_CTL_ADD, fd, &ev)) fail("nested source add");
  ev.data.u64 = 2;
  if (epoll_ctl(outer, EPOLL_CTL_ADD, inner, &ev)) fail("nested epoll add");
  write_eventfd(fd, 1);
  struct epoll_event out;
  check(epoll_wait(outer, &out, 1, 0) == 1 && out.data.u64 == 2,
        "nested epoll is pollable");
  errno = 0;
  check(epoll_ctl(inner, EPOLL_CTL_ADD, inner, &ev) == -1 && errno == EINVAL,
        "self registration rejected");
  int inner_alias = fcntl(inner, F_DUPFD_CLOEXEC, 100);
  if (inner_alias == -1) fail("duplicate epoll descriptor");
  errno = 0;
  check(epoll_ctl(inner, EPOLL_CTL_ADD, inner_alias, &ev) == -1 &&
            errno == EINVAL,
        "aliased self registration rejected");
  close(inner_alias);
  errno = 0;
  check(epoll_ctl(inner, EPOLL_CTL_ADD, outer, &ev) == -1 && errno == ELOOP,
        "epoll cycle rejected");
  close(fd);
  close(outer);
  close(inner);
}

static void test_regular_file_eperm(void) {
  int ep = epoll_create1(0);
  int fd = open("/epoll-regular", O_CREAT | O_RDWR | O_TRUNC, 0600);
  if (ep < 0 || fd < 0) fail("regular setup");
  struct epoll_event ev = {.events = EPOLLIN};
  errno = 0;
  check(epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev) == -1 && errno == EPERM,
        "regular file rejected with EPERM");
  close(fd);
  unlink("/epoll-regular");
  close(ep);
}

static void test_epoll_ctl_missing_fd_sets_ebadf(void) {
  int ep = epoll_create1(0);
  struct epoll_event ev = {.events = EPOLLIN};
  if (ep < 0) fail("missing fd setup");

  // Prime errno with the value that previously leaked out of SysEpollCtl.
  errno = EINVAL;
  check(epoll_ctl(ep, EPOLL_CTL_DEL, 123456, &ev) == -1 && errno == EBADF,
        "epoll_ctl missing target returns EBADF, not stale errno");
  close(ep);
}

static volatile sig_atomic_t saw_usr2;

static void on_usr2(int sig) {
  saw_usr2 = sig == SIGUSR2;
}

static void test_epoll_pwait_mask_restore(void) {
  struct sigaction action;
  memset(&action, 0, sizeof(action));
  action.sa_handler = on_usr2;
  sigemptyset(&action.sa_mask);
  if (sigaction(SIGUSR2, &action, 0)) fail("sigaction pwait");
  sigset_t blocked, empty, current;
  sigemptyset(&blocked);
  sigaddset(&blocked, SIGUSR2);
  sigemptyset(&empty);
  if (sigprocmask(SIG_BLOCK, &blocked, 0)) fail("block pwait signal");
  if (kill(getpid(), SIGUSR2)) fail("queue pwait signal");
  int ep = epoll_create1(0);
  if (ep < 0) fail("epoll pwait setup");
  struct epoll_event event;
  errno = 0;
  check(epoll_pwait(ep, &event, 1, 1000, &empty) == -1 && errno == EINTR,
        "epoll_pwait interrupted by temporary mask");
  check(saw_usr2, "pwait handler ran");
  if (sigprocmask(SIG_SETMASK, 0, &current)) fail("query restored mask");
  check(sigismember(&current, SIGUSR2) == 1, "epoll_pwait restored mask once");
  sigprocmask(SIG_UNBLOCK, &blocked, 0);
  close(ep);
}

static void test_epoll_4096_registrations(void) {
  enum { COUNT = 4096, BATCH = 257 };
  struct rlimit limit;
  if (getrlimit(RLIMIT_NOFILE, &limit)) fail("getrlimit nofile");
  if (limit.rlim_cur < COUNT + 32) {
    limit.rlim_cur = limit.rlim_max < COUNT + 32 ? limit.rlim_max : COUNT + 32;
    if (setrlimit(RLIMIT_NOFILE, &limit)) fail("setrlimit nofile");
  }
  check(limit.rlim_cur >= COUNT + 32, "nofile supports stress fixture");
  int ep = epoll_create1(0);
  int* fds = calloc(COUNT, sizeof(*fds));
  unsigned char* seen = calloc(COUNT, 1);
  if (ep < 0 || !fds || !seen) fail("epoll stress allocation");
  for (int i = 0; i < COUNT; i++) {
    fds[i] = eventfd(0, EFD_NONBLOCK);
    if (fds[i] < 0) fail("epoll stress eventfd");
    struct epoll_event ev = {
        .events = EPOLLIN | EPOLLONESHOT,
        .data.u64 = (uint64_t)i,
    };
    if (epoll_ctl(ep, EPOLL_CTL_ADD, fds[i], &ev)) fail("epoll stress add");
    write_eventfd(fds[i], 1);
  }
  int delivered = 0;
  while (delivered < COUNT) {
    struct epoll_event events[BATCH];
    int n = epoll_wait(ep, events, BATCH, 0);
    check(n > 0, "epoll stress made progress");
    for (int i = 0; i < n; i++) {
      check(events[i].data.u64 < COUNT, "epoll stress data in range");
      check(!seen[events[i].data.u64],
            "fair batching avoids duplicate delivery");
      seen[events[i].data.u64] = 1;
      delivered++;
    }
  }
  for (int i = 0; i < COUNT; i++) close(fds[i]);
  close(ep);
  free(seen);
  free(fds);
}

int main(int argc, char** argv) {
  test_open_file_description_flags();
  test_eventfd_boundaries();
  test_epoll_edges_and_oneshot();
  test_dup_close_and_fd_reuse();
  test_nested_epoll();
  test_regular_file_eperm();
  test_epoll_ctl_missing_fd_sets_ebadf();
  test_epoll_pwait_mask_restore();
  if (argc > 1 && !strcmp(argv[1], "--stress")) {
    test_epoll_4096_registrations();
  }
  puts("fd_semantics ok");
  return 0;
}
