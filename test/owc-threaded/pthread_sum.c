#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

enum {
  kThreads = 4,
  kIters = 25000,
};

static long results[kThreads];

static void *worker(void *arg) {
  long id = (long)(intptr_t)arg;
  long sum = 0;
  for (long i = 0; i < kIters; ++i) {
    sum += id + i;
  }
  results[id] = sum;
  return (void *)(intptr_t)sum;
}

int main(void) {
  pthread_t th[kThreads];
  long total = 0;
  long expected = 0;
  for (long i = 0; i < kThreads; ++i) {
    if (pthread_create(&th[i], 0, worker, (void *)(intptr_t)i)) return 10;
  }
  for (long i = 0; i < kThreads; ++i) {
    void *ret = 0;
    if (pthread_join(th[i], &ret)) return 11;
    if ((long)(intptr_t)ret != results[i]) return 12;
    total += results[i];
  }
  for (long id = 0; id < kThreads; ++id) {
    for (long i = 0; i < kIters; ++i) {
      expected += id + i;
    }
  }
  printf("pthread_sum total=%ld expected=%ld\n", total, expected);
  return total == expected ? 0 : 1;
}
