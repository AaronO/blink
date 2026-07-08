#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static char global_buf[64] = "parent-initial";

int main(void) {
  char stack_buf[64] = "stack-parent";
  pid_t pid = fork();
  if (pid == -1) {
    fprintf(stderr, "fork failed: %s\n", strerror(errno));
    return 1;
  }
  if (!pid) {
    strcpy(global_buf, "child-global");
    strcpy(stack_buf, "child-stack");
    printf("child sees %s %s\n", global_buf, stack_buf);
    _exit(!strcmp(global_buf, "child-global") &&
                  !strcmp(stack_buf, "child-stack")
              ? 17
              : 18);
  }
  strcpy(global_buf, "parent-global");
  strcpy(stack_buf, "parent-stack");
  int status;
  if (waitpid(pid, &status, 0) != pid) {
    fprintf(stderr, "waitpid failed: %s\n", strerror(errno));
    return 2;
  }
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 17) {
    fprintf(stderr, "bad child status: %#x\n", status);
    return 3;
  }
  if (strcmp(global_buf, "parent-global") || strcmp(stack_buf, "parent-stack")) {
    fprintf(stderr, "parent memory corrupted: %s %s\n", global_buf, stack_buf);
    return 4;
  }
  printf("parent sees %s %s\n", global_buf, stack_buf);
  return 0;
}
