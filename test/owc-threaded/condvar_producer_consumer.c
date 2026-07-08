#include <pthread.h>
#include <stdio.h>

enum {
  kItems = 2000,
  kCapacity = 8,
};

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t not_empty = PTHREAD_COND_INITIALIZER;
static pthread_cond_t not_full = PTHREAD_COND_INITIALIZER;
static int queue[kCapacity];
static int head;
static int tail;
static int count;
static long consumed_sum;

static void *producer(void *arg) {
  (void)arg;
  for (int i = 1; i <= kItems; ++i) {
    pthread_mutex_lock(&mu);
    while (count == kCapacity) {
      pthread_cond_wait(&not_full, &mu);
    }
    queue[tail] = i;
    tail = (tail + 1) % kCapacity;
    ++count;
    pthread_cond_signal(&not_empty);
    pthread_mutex_unlock(&mu);
  }
  return 0;
}

static void *consumer(void *arg) {
  (void)arg;
  for (int i = 0; i < kItems; ++i) {
    int item;
    pthread_mutex_lock(&mu);
    while (!count) {
      pthread_cond_wait(&not_empty, &mu);
    }
    item = queue[head];
    head = (head + 1) % kCapacity;
    --count;
    consumed_sum += item;
    pthread_cond_signal(&not_full);
    pthread_mutex_unlock(&mu);
  }
  return 0;
}

int main(void) {
  pthread_t prod;
  pthread_t cons;
  long expected = (long)kItems * (kItems + 1) / 2;
  if (pthread_create(&prod, 0, producer, 0)) return 10;
  if (pthread_create(&cons, 0, consumer, 0)) return 11;
  if (pthread_join(prod, 0)) return 12;
  if (pthread_join(cons, 0)) return 13;
  printf("condvar sum=%ld expected=%ld\n", consumed_sum, expected);
  return consumed_sum == expected ? 0 : 1;
}
