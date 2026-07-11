#define _GNU_SOURCE
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <time.h>
#include <unistd.h>

static int efd;
static uint64_t values[2];

static void fail(const char* what) {
  perror(what);
  exit(1);
}

static void* reader(void* arg) {
  uintptr_t index = (uintptr_t)arg;
  if (read(efd, &values[index], sizeof(values[index])) !=
      sizeof(values[index])) {
    fail("blocking eventfd read");
  }
  return 0;
}

static void* overflow_writer(void* unused) {
  (void)unused;
  uint64_t one = 1;
  if (write(efd, &one, sizeof(one)) != sizeof(one)) fail("overflow writer");
  return 0;
}

static void nap(void) {
  struct timespec delay = {.tv_nsec = 10 * 1000 * 1000};
  nanosleep(&delay, 0);
}

int main(void) {
  efd = eventfd(0, 0);
  if (efd < 0) fail("eventfd readers");
  pthread_t readers[2];
  if (pthread_create(&readers[0], 0, reader, (void*)0) ||
      pthread_create(&readers[1], 0, reader, (void*)1)) {
    fail("pthread_create readers");
  }
  nap();
  uint64_t value = 3;
  if (write(efd, &value, sizeof(value)) != sizeof(value)) fail("wake reader 1");
  nap();
  value = 4;
  if (write(efd, &value, sizeof(value)) != sizeof(value)) fail("wake reader 2");
  pthread_join(readers[0], 0);
  pthread_join(readers[1], 0);
  if (values[0] + values[1] != 7) {
    fprintf(stderr, "reader values %llu + %llu\n",
            (unsigned long long)values[0], (unsigned long long)values[1]);
    return 1;
  }
  close(efd);

  efd = eventfd(0, 0);
  if (efd < 0) fail("eventfd writer");
  value = UINT64_MAX - 1;
  if (write(efd, &value, sizeof(value)) != sizeof(value)) fail("fill eventfd");
  pthread_t writer;
  if (pthread_create(&writer, 0, overflow_writer, 0))
    fail("pthread_create writer");
  nap();
  uint64_t drained;
  if (read(efd, &drained, sizeof(drained)) != sizeof(drained) ||
      drained != UINT64_MAX - 1) {
    fail("drain full eventfd");
  }
  pthread_join(writer, 0);
  if (read(efd, &drained, sizeof(drained)) != sizeof(drained) || drained != 1) {
    fail("read unblocked writer value");
  }
  close(efd);
  puts("eventfd_blocking ok");
  return 0;
}
