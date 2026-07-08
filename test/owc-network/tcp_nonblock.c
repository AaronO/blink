#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int main(void) {
  struct addrinfo hints;
  struct addrinfo *ai = 0;
  struct addrinfo *p;
  int fd = -1;
  int rc;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  rc = getaddrinfo("example.com", "80", &hints, &ai);
  if (rc) {
    fprintf(stderr, "getaddrinfo: %s\n", gai_strerror(rc));
    return 1;
  }
  for (p = ai; p; p = p->ai_next) {
    fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
    if (fd == -1) continue;
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags == -1 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) == -1) {
      perror("fcntl nonblock");
      return 2;
    }
    rc = connect(fd, p->ai_addr, p->ai_addrlen);
    if (rc == -1 && errno == EINPROGRESS) break;
    if (rc == 0) break;
    close(fd);
    fd = -1;
  }
  freeaddrinfo(ai);
  if (fd == -1) {
    perror("connect");
    return 3;
  }
  struct pollfd pfd = {.fd = fd, .events = POLLOUT};
  if (poll(&pfd, 1, 5000) != 1 || !(pfd.revents & POLLOUT)) {
    perror("poll connect");
    return 4;
  }
  int soerr = -1;
  socklen_t soerrlen = sizeof(soerr);
  if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &soerrlen) == -1 ||
      soerr != 0) {
    fprintf(stderr, "SO_ERROR=%d errno=%d\n", soerr, errno);
    return 5;
  }
  char byte;
  if (recv(fd, &byte, 1, 0) != -1 || errno != EAGAIN) {
    fprintf(stderr, "empty recv errno=%d\n", errno);
    return 6;
  }
  close(fd);
  puts("tcp_nonblock ok");
  return 0;
}
