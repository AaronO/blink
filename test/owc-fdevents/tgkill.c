// tests tgkill() thread-directed signals under the OWC cooperative
// scheduler. bun raises thread-directed signals at its own threads
// (e.g. to suspend them); before the coop-sched fix blink returned
// ESRCH for any tid != pid, which bun escalated into SIGABRT.
//
//   1. tgkill(pid, own tid, sig) must run the handler
//   2. tgkill(pid, bogus tid, 0) must fail with ESRCH
//   3. tgkill(pid, tid of a thread blocked in nanosleep) must wake it
//      early (EINTR) and run the handler in a timely fashion
//   4. tgkill(pid, tid of a thread blocked on a futex/condvar) must run
//      the handler while the thread stays logically blocked
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t got_usr1;
static volatile sig_atomic_t got_usr2;
static volatile sig_atomic_t got_hup;
static volatile pid_t sleeper_tid;
static volatile pid_t waiter_tid;
static volatile int waiter_release;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;

static void OnUsr1(int sig) {
  (void)sig;
  got_usr1 = 1;
}

static void OnUsr2(int sig) {
  (void)sig;
  got_usr2 = 1;
}

static void OnHup(int sig) {
  (void)sig;
  got_hup = 1;
}

static void *SleeperMain(void *arg) {
  struct timespec ts = {10, 0};
  (void)arg;
  sleeper_tid = (pid_t)syscall(SYS_gettid);
  while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {
    if (got_usr2) return (void *)1;
  }
  return (void *)(long)(got_usr2 ? 1 : 0);
}

static void *WaiterMain(void *arg) {
  (void)arg;
  pthread_mutex_lock(&mu);
  waiter_tid = (pid_t)syscall(SYS_gettid);
  while (!waiter_release) pthread_cond_wait(&cv, &mu);
  pthread_mutex_unlock(&mu);
  return (void *)(long)(got_hup ? 1 : 0);
}

static double Elapsed(const struct timespec *a, const struct timespec *b) {
  return (b->tv_sec - a->tv_sec) + (b->tv_nsec - a->tv_nsec) / 1e9;
}

int main(void) {
  int rc;
  void *ret;
  pid_t pid;
  pthread_t sleeper, waiter;
  struct timespec t0, t1, tick = {0, 1000000};
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = OnUsr1;
  sigaction(SIGUSR1, &sa, 0);
  sa.sa_handler = OnUsr2;
  sigaction(SIGUSR2, &sa, 0);
  sa.sa_handler = OnHup;
  sigaction(SIGHUP, &sa, 0);
  pid = getpid();

  // 1. self-directed tgkill runs the handler
  rc = (int)syscall(SYS_tgkill, pid, (pid_t)syscall(SYS_gettid), SIGUSR1);
  if (rc) {
    fprintf(stderr, "self tgkill failed: %s\n", strerror(errno));
    return 1;
  }
  if (!got_usr1) {
    fprintf(stderr, "self tgkill did not run handler\n");
    return 2;
  }

  // 2. bogus tid yields ESRCH
  rc = (int)syscall(SYS_tgkill, pid, 999999, 0);
  if (rc != -1 || errno != ESRCH) {
    fprintf(stderr, "bogus tgkill: rc=%d errno=%s\n", rc, strerror(errno));
    return 3;
  }

  // 3. thread blocked in nanosleep gets woken with EINTR + handler
  if (pthread_create(&sleeper, 0, SleeperMain, 0)) return 4;
  while (!sleeper_tid) nanosleep(&tick, 0);
  clock_gettime(CLOCK_MONOTONIC, &t0);
  rc = (int)syscall(SYS_tgkill, pid, sleeper_tid, SIGUSR2);
  if (rc) {
    fprintf(stderr, "sleeper tgkill failed: %s\n", strerror(errno));
    return 5;
  }
  pthread_join(sleeper, &ret);
  clock_gettime(CLOCK_MONOTONIC, &t1);
  if (!ret || !got_usr2) {
    fprintf(stderr, "sleeper did not observe signal\n");
    return 6;
  }
  if (Elapsed(&t0, &t1) > 5.0) {
    fprintf(stderr, "sleeper was not interrupted (took %.1fs)\n",
            Elapsed(&t0, &t1));
    return 7;
  }

  // 4. thread blocked on a futex (condvar) runs the handler while blocked
  if (pthread_create(&waiter, 0, WaiterMain, 0)) return 8;
  while (!waiter_tid) nanosleep(&tick, 0);
  rc = (int)syscall(SYS_tgkill, pid, waiter_tid, SIGHUP);
  if (rc) {
    fprintf(stderr, "waiter tgkill failed: %s\n", strerror(errno));
    return 9;
  }
  clock_gettime(CLOCK_MONOTONIC, &t0);
  while (!got_hup) {
    clock_gettime(CLOCK_MONOTONIC, &t1);
    if (Elapsed(&t0, &t1) > 5.0) {
      fprintf(stderr, "waiter never ran handler\n");
      return 10;
    }
    nanosleep(&tick, 0);
  }
  pthread_mutex_lock(&mu);
  waiter_release = 1;
  pthread_cond_broadcast(&cv);
  pthread_mutex_unlock(&mu);
  pthread_join(waiter, &ret);
  if (!ret) {
    fprintf(stderr, "waiter did not observe signal\n");
    return 11;
  }

  printf("tgkill ok\n");
  return 0;
}
