#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

int main(void) {
  pid_t pid = fork();
  if (pid == -1) {
    fprintf(stderr, "fork failed: %s\n", strerror(errno));
    return 1;
  }
  if (!pid) {
    puts("child did work");
    _exit(23);
  }
  int status;
  if (waitpid(pid, &status, 0) != pid) {
    fprintf(stderr, "waitpid failed: %s\n", strerror(errno));
    return 2;
  }
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 23) {
    fprintf(stderr, "bad child status: %#x\n", status);
    return 3;
  }
  puts("parent saw 23");
  return 0;
}
