#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int main(void) {
  int one = 1;
  int srv = socket(AF_INET, SOCK_STREAM, 0);
  if (srv == -1) {
    perror("socket");
    return 1;
  }
  setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  struct sockaddr_in addr;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_port = htons(31081);
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) == -1) {
    perror("bind");
    return 2;
  }
  if (listen(srv, 4) == -1) {
    perror("listen");
    return 3;
  }
  puts("listening 127.0.0.1:31081");
  fflush(stdout);
  int acc = accept(srv, NULL, NULL);
  if (acc == -1) {
    perror("accept");
    return 4;
  }
  char buf[8];
  ssize_t got = read(acc, buf, sizeof(buf));
  if (got != 4 || memcmp(buf, "ping", 4)) {
    fprintf(stderr, "unexpected read: %zd\n", got);
    return 5;
  }
  if (write(acc, "pong", 4) != 4) {
    perror("write");
    return 6;
  }
  close(acc);
  close(srv);
  puts("tcp_listen_once ok");
  return 0;
}
