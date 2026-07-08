#include <pthread.h>
#include <stdio.h>

enum {
  kThreads = 6,
  kIters = 8000,
};

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static long counter;

static void *worker(void *arg) {
  (void)arg;
  for (int i = 0; i < kIters; ++i) {
    if (pthread_mutex_lock(&mu)) return (void *)1;
    ++counter;
    if (pthread_mutex_unlock(&mu)) return (void *)2;
  }
  return 0;
}

int main(void) {
  pthread_t th[kThreads];
  long expected = kThreads * kIters;
  for (int i = 0; i < kThreads; ++i) {
    if (pthread_create(&th[i], 0, worker, 0)) return 10;
  }
  for (int i = 0; i < kThreads; ++i) {
    void *ret = 0;
    if (pthread_join(th[i], &ret)) return 11;
    if (ret) return 12;
  }
  printf("mutex_contention counter=%ld expected=%ld\n", counter, expected);
  return counter == expected ? 0 : 1;
}
