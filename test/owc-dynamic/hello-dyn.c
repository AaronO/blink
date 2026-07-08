#include <stdio.h>

int main(int argc, char **argv) {
  printf("hello from dynamic musl argc=%d\n", argc);
  if (argv[0]) printf("argv0=%s\n", argv[0]);
  return 0;
}
