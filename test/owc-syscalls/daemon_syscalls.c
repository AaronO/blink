#define _GNU_SOURCE
#include <errno.h>
#include <grp.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

static int fail_errno(const char *what) {
  fprintf(stderr, "%s failed errno=%d %s\n", what, errno, strerror(errno));
  return 1;
}

static int fail_msg(const char *what) {
  fprintf(stderr, "%s\n", what);
  return 1;
}

static int check_rc(const char *what, int rc) {
  if (rc == -1) return fail_errno(what);
  return 0;
}

static int check_int_sockopt(int fd, int level, int optname, int value,
                             const char *name) {
  int got = -1;
  socklen_t gotlen = sizeof(got);
  if (setsockopt(fd, level, optname, &value, sizeof(value)) == -1) {
    return fail_errno(name);
  }
  errno = 0;
  if (getsockopt(fd, level, optname, &got, &gotlen) == -1) {
    return fail_errno(name);
  }
  if (gotlen > sizeof(got)) return fail_msg(name);
  return 0;
}

int main(void) {
  int fd;
  struct linger linger;
  socklen_t lingerlen;

  errno = 0;
  if (check_rc("setgroups", setgroups(0, NULL))) return 1;
  if (check_rc("setgid", setgid(0))) return 1;
  if (check_rc("setuid", setuid(0))) return 1;
  if (getuid() != 0 || geteuid() != 0 || getgid() != 0 || getegid() != 0) {
    return fail_msg("root identity not reported");
  }

  fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd == -1) return fail_errno("socket");
  if (check_int_sockopt(fd, SOL_SOCKET, SO_KEEPALIVE, 1, "SO_KEEPALIVE")) {
    return 1;
  }
  if (check_int_sockopt(fd, SOL_SOCKET, SO_REUSEADDR, 1, "SO_REUSEADDR")) {
    return 1;
  }
#ifdef SO_REUSEPORT
  if (check_int_sockopt(fd, SOL_SOCKET, SO_REUSEPORT, 1, "SO_REUSEPORT")) {
    return 1;
  }
#endif
  if (check_int_sockopt(fd, SOL_SOCKET, SO_RCVBUF, 65536, "SO_RCVBUF")) {
    return 1;
  }
  if (check_int_sockopt(fd, SOL_SOCKET, SO_SNDBUF, 65536, "SO_SNDBUF")) {
    return 1;
  }
  if (check_int_sockopt(fd, SOL_SOCKET, SO_BROADCAST, 1, "SO_BROADCAST")) {
    return 1;
  }
  if (check_int_sockopt(fd, IPPROTO_TCP, TCP_NODELAY, 1, "TCP_NODELAY")) {
    return 1;
  }
#ifdef TCP_KEEPIDLE
  if (check_int_sockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, 30, "TCP_KEEPIDLE")) {
    return 1;
  }
#endif
#ifdef TCP_KEEPINTVL
  if (check_int_sockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, 10, "TCP_KEEPINTVL")) {
    return 1;
  }
#endif
#ifdef TCP_KEEPCNT
  if (check_int_sockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, 3, "TCP_KEEPCNT")) {
    return 1;
  }
#endif

  memset(&linger, 0, sizeof(linger));
  linger.l_onoff = 1;
  linger.l_linger = 1;
  if (setsockopt(fd, SOL_SOCKET, SO_LINGER, &linger, sizeof(linger)) == -1) {
    return fail_errno("SO_LINGER");
  }
  memset(&linger, 0xff, sizeof(linger));
  lingerlen = sizeof(linger);
  if (getsockopt(fd, SOL_SOCKET, SO_LINGER, &linger, &lingerlen) == -1) {
    return fail_errno("SO_LINGER");
  }

#ifdef IPV6_V6ONLY
  close(fd);
  fd = socket(AF_INET6, SOCK_STREAM, 0);
  if (fd == -1) return fail_errno("socket6");
  if (check_int_sockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, 1, "IPV6_V6ONLY")) {
    return 1;
  }
#endif

  close(fd);
  puts("daemon syscall probe ok");
  return 0;
}
