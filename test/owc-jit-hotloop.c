#include <stdint.h>
#include <stdio.h>

int main(void) {
  volatile uint64_t sink = 0;
  for (uint64_t i = 0; i < 10000000; ++i) {
    sink += (i * 1103515245u + 12345u) >> 16;
  }
  printf("hotloop=%llu\n", (unsigned long long)sink);
  return sink == 0;
}
