/* Regression for daemon-style double fork under OWC's cooperative scheduler.
 * Fork children must not reserve a full direct-map window merely to perform
 * the short pre-exec/daemonization sequence. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

int main(void) {
  int pipefd[2];
  int status;
  pid_t first;
  char byte = 0;
  if (pipe(pipefd) == -1) {
    perror("pipe");
    return 1;
  }
  first = fork();
  if (first == -1) {
    perror("first fork");
    return 2;
  }
  if (!first) {
    pid_t second = fork();
    if (second == -1) {
      perror("second fork");
      _exit(3);
    }
    if (!second) {
      char *shared = mmap(0, 128u << 20, PROT_READ | PROT_WRITE,
                          MAP_SHARED | MAP_ANONYMOUS, -1, 0);
      if (shared == MAP_FAILED) _exit(7);
      shared[0] = 1;
      shared[(128u << 20) - 1] = 2;
      close(pipefd[0]);
      byte = 'D';
      if (write(pipefd[1], &byte, 1) != 1) _exit(4);
      _exit(0);
    }
    _exit(0);
  }
  close(pipefd[1]);
  if (waitpid(first, &status, 0) != first || !WIFEXITED(status) ||
      WEXITSTATUS(status)) {
    fprintf(stderr, "first child failed\n");
    return 5;
  }
  if (read(pipefd[0], &byte, 1) != 1 || byte != 'D') {
    fprintf(stderr, "grandchild did not run\n");
    return 6;
  }
  puts("double-fork ok");
  return 0;
}
