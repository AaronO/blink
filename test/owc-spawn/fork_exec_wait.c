#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

int main(int argc, char *argv[]) {
  if (argc > 1 && !strcmp(argv[1], "child")) {
    puts("child says hi");
    return 37;
  }

  pid_t pid = fork();
  if (pid == -1) {
    fprintf(stderr, "fork failed: %s\n", strerror(errno));
    return 1;
  }

  if (!pid) {
    char *args[] = {argv[0], "child", 0};
    execv(argv[0], args);
    fprintf(stderr, "execv failed: %s\n", strerror(errno));
    _exit(111);
  }

  int status;
  if (waitpid(pid, &status, 0) != pid) {
    fprintf(stderr, "waitpid failed: %s\n", strerror(errno));
    return 2;
  }
  if (!WIFEXITED(status)) {
    fprintf(stderr, "child did not exit normally: %#x\n", status);
    return 3;
  }
  if (WEXITSTATUS(status) != 37) {
    fprintf(stderr, "wrong child exit status: %d\n", WEXITSTATUS(status));
    return 4;
  }
  printf("parent saw %d\n", WEXITSTATUS(status));
  return 0;
}
