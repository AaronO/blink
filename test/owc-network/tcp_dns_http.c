#include <errno.h>
#include <netdb.h>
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
  char buf[4096];
  const char req[] =
      "GET / HTTP/1.0\r\n"
      "Host: example.com\r\n"
      "Connection: close\r\n"
      "\r\n";
  memset(&hints, 0, sizeof(hints));
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_family = AF_UNSPEC;
  rc = getaddrinfo("example.com", "80", &hints, &ai);
  if (rc) {
    fprintf(stderr, "getaddrinfo: %s\n", gai_strerror(rc));
    return 2;
  }
  for (p = ai; p; p = p->ai_next) {
    fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
    if (fd == -1) continue;
    if (connect(fd, p->ai_addr, p->ai_addrlen) == 0) break;
    close(fd);
    fd = -1;
  }
  freeaddrinfo(ai);
  if (fd == -1) {
    perror("connect");
    return 3;
  }
  if (write(fd, req, sizeof(req) - 1) != (ssize_t)sizeof(req) - 1) {
    perror("write");
    close(fd);
    return 4;
  }
  rc = read(fd, buf, sizeof(buf) - 1);
  if (rc <= 0) {
    perror("read");
    close(fd);
    return 5;
  }
  buf[rc] = 0;
  close(fd);
  if (!strstr(buf, "HTTP/1.") || !strstr(buf, "Example Domain")) {
    fprintf(stderr, "unexpected response: %.120s\n", buf);
    return 6;
  }
  printf("tcp_dns_http ok bytes=%d\n", rc);
  return 0;
}
