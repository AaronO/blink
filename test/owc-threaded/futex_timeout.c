// Regression test for the cooperative-scheduler futex livelock (Bun/JSC
// parking-lot hang): a FUTEX_WAIT whose deadline is already expired must
// return ETIMEDOUT without demoting the running task to Runnable. Before
// the fix, the current task was left in a non-Running state, so every
// later blocking syscall bailed with ENOSYS and timed waits degraded to
// clock-polling busy spins.
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define FUTEX_WAIT_OP 0
#define FUTEX_WAKE_OP 1
#define FUTEX_WAIT_BITSET_OP 9
#define FUTEX_PRIVATE 128
#define FUTEX_MATCH_ANY 0xffffffffu

static uint32_t g_word = 1;
static volatile int g_peer_ran = 0;

static long futex(uint32_t *uaddr, int op, uint32_t val,
                  const struct timespec *ts, uint32_t bitset) {
  return syscall(SYS_futex, uaddr, op, val, ts, (uint32_t *)0, bitset);
}

static void die(const char *what, long rc) {
  fprintf(stderr, "FAIL %s: rc=%ld errno=%d (%s)\n", what, rc, errno,
          strerror(errno));
  exit(1);
}

static void *waker(void *arg) {
  struct timespec ts = {0, 50 * 1000 * 1000};
  (void)arg;
  nanosleep(&ts, 0);
  __atomic_store_n(&g_word, 2, __ATOMIC_SEQ_CST);
  futex(&g_word, FUTEX_WAKE_OP | FUTEX_PRIVATE, 1, 0, 0);
  return 0;
}

static void *peer(void *arg) {
  (void)arg;
  g_peer_ran = 1;
  return 0;
}

int main(void) {
  long rc;
  pthread_t th;
  struct timespec zero = {0, 0};
  struct timespec past = {1, 0};  // absolute CLOCK_MONOTONIC, long expired
  struct timespec fifty_ms = {0, 50 * 1000 * 1000};

  // 1. relative timeout of zero: expired before the wait begins
  errno = 0;
  rc = futex(&g_word, FUTEX_WAIT_OP | FUTEX_PRIVATE, 1, &zero, 0);
  if (rc != -1 || errno != ETIMEDOUT) die("expired relative wait", rc);
  puts("ok 1 expired relative FUTEX_WAIT -> ETIMEDOUT");

  // 2. absolute deadline in the past (FUTEX_WAIT_BITSET semantics)
  errno = 0;
  rc = futex(&g_word, FUTEX_WAIT_BITSET_OP | FUTEX_PRIVATE, 1, &past,
             FUTEX_MATCH_ANY);
  if (rc != -1 || errno != ETIMEDOUT) die("expired absolute wait", rc);
  puts("ok 2 expired absolute FUTEX_WAIT_BITSET -> ETIMEDOUT");

  // 3. the task must still be schedulable: a timed wait that genuinely
  //    blocks must expire with ETIMEDOUT (not ENOSYS, not instantly)
  errno = 0;
  rc = futex(&g_word, FUTEX_WAIT_OP | FUTEX_PRIVATE, 1, &fifty_ms, 0);
  if (rc != -1 || errno != ETIMEDOUT) die("blocking timed wait", rc);
  puts("ok 3 post-expiry timed FUTEX_WAIT still blocks and times out");

  // 4. an untimed wait must still block and be woken by a peer thread
  if (pthread_create(&th, 0, waker, 0)) die("pthread_create", -1);
  errno = 0;
  rc = futex(&g_word, FUTEX_WAIT_OP | FUTEX_PRIVATE, 1, 0, 0);
  if (rc != 0 && !(rc == -1 && errno == EAGAIN)) die("untimed wait", rc);
  if (__atomic_load_n(&g_word, __ATOMIC_SEQ_CST) != 2) die("wake value", rc);
  pthread_join(th, 0);
  puts("ok 4 untimed FUTEX_WAIT woken by peer");

  // 5. sched_yield must hand the CPU to a runnable peer promptly
  if (pthread_create(&th, 0, peer, 0)) die("pthread_create peer", -1);
  for (int i = 0; i < 1000 && !g_peer_ran; ++i) sched_yield();
  if (!g_peer_ran) die("sched_yield handoff", 0);
  pthread_join(th, 0);
  puts("ok 5 sched_yield hands off to runnable peer");

  puts("futex_timeout: all ok");
  return 0;
}
