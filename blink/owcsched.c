#include "blink/owcsched.h"

#if defined(OWC_WASM) || defined(OWC_COOP_TEST)
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "blink/assert.h"
#include "blink/atomic.h"
#include "blink/bus.h"
#include "blink/endian.h"
#include "blink/errno.h"
#include "blink/jit.h"
#include "blink/linux.h"
#include "blink/log.h"
#include "blink/machine.h"
#include "blink/stats.h"
#include "blink/timespec.h"
#include "blink/x86.h"

#ifdef HAVE_SCHED_H
#include <sched.h>
#endif

#define kOwcSchedYield     10001
#define kOwcSchedBlock     10002
#define kOwcSchedExit      10003
#define kOwcSchedExitGroup 10004

#ifndef OWC_SCHED_QUANTUM
#define OWC_SCHED_QUANTUM 4096
#endif

enum OwcTaskState {
  kOwcTaskRunnable,
  kOwcTaskRunning,
  kOwcTaskFutex,
  kOwcTaskEpoll,
  kOwcTaskEventfdRead,
  kOwcTaskSleep,
  kOwcTaskExited,
};

struct OwcTask {
  struct Machine *machine;
  enum OwcTaskState state;
  i64 futex_addr;
  u32 futex_bitset;
  int epfd;
  i64 epoll_eventsaddr;
  i32 epoll_maxevents;
  bool restore_sigmask;
  u64 old_sigmask;
  int eventfd;
  i64 eventfd_readaddr;
  u64 eventfd_readsize;
  bool has_deadline;
  int clock;
  int wake_rc;
  int exitcode;
  struct timespec deadline;
  struct OwcTask *next;
};

struct OwcScheduler {
  bool active;
  bool exiting_group;
  int exitcode;
  int live;
  struct System *system;
  struct OwcTask *tasks;
  struct OwcTask *current;
  struct OwcTask *cursor;
};

static struct OwcScheduler g_owc_sched;

static struct timespec OwcSchedNow(int clock) {
  if (clock == CLOCK_MONOTONIC_LINUX) return GetMonotonic();
  return GetTime();
}

static struct OwcTask *OwcSchedFind(struct Machine *m) {
  struct OwcTask *t;
  for (t = g_owc_sched.tasks; t; t = t->next) {
    if (t->machine == m) return t;
  }
  return 0;
}

static void OwcSchedResetTasks(void) {
  struct OwcTask *t, *next;
  for (t = g_owc_sched.tasks; t; t = next) {
    next = t->next;
    free(t);
  }
  memset(&g_owc_sched, 0, sizeof(g_owc_sched));
}

bool OwcSchedIsActive(void) {
  return g_owc_sched.active;
}

int OwcSchedAddMachine(struct Machine *m) {
  struct OwcTask *t;
  if (!g_owc_sched.active || m->system != g_owc_sched.system) return einval();
  if (OwcSchedFind(m)) return 0;
  if (!(t = (struct OwcTask *)calloc(1, sizeof(*t)))) return enomem();
  t->machine = m;
  t->state = kOwcTaskRunnable;
  t->futex_bitset = FUTEX_BITSET_MATCH_ANY_LINUX;
  t->next = g_owc_sched.tasks;
  g_owc_sched.tasks = t;
  ++g_owc_sched.live;
  return 0;
}

static void OwcSchedMakeRunnable(struct OwcTask *t, int rc) {
  if (t->restore_sigmask) {
    t->machine->sigmask = t->old_sigmask;
  }
  t->state = kOwcTaskRunnable;
  t->has_deadline = false;
  t->futex_addr = 0;
  t->futex_bitset = FUTEX_BITSET_MATCH_ANY_LINUX;
  t->epfd = -1;
  t->epoll_eventsaddr = 0;
  t->epoll_maxevents = 0;
  t->restore_sigmask = false;
  t->old_sigmask = 0;
  t->eventfd = -1;
  t->eventfd_readaddr = 0;
  t->eventfd_readsize = 0;
  Put64(t->machine->ax, rc);
}

static void OwcSchedWakeExpired(void) {
  int rc;
  struct OwcTask *t;
  for (t = g_owc_sched.tasks; t; t = t->next) {
    if (t->state == kOwcTaskEpoll) {
      rc = OwcEpollFinishWait(t->machine, t->epfd, t->epoll_eventsaddr,
                              t->epoll_maxevents);
      if (rc) {
        OwcSchedMakeRunnable(t, rc);
      } else if (t->has_deadline &&
                 CompareTime(OwcSchedNow(t->clock), t->deadline) >= 0) {
        OwcSchedMakeRunnable(t, 0);
      }
    } else if (t->state == kOwcTaskEventfdRead) {
      rc = OwcEventfdFinishRead(t->machine, t->eventfd,
                                t->eventfd_readaddr, t->eventfd_readsize);
      if (rc) OwcSchedMakeRunnable(t, rc);
    } else if ((t->state == kOwcTaskFutex || t->state == kOwcTaskSleep) &&
        t->has_deadline &&
        CompareTime(OwcSchedNow(t->clock), t->deadline) >= 0) {
      OwcSchedMakeRunnable(t, t->wake_rc);
    }
  }
}

static bool OwcSchedHasOtherRunnable(struct OwcTask *self) {
  struct OwcTask *t;
  OwcSchedWakeExpired();
  for (t = g_owc_sched.tasks; t; t = t->next) {
    if (t != self && t->state == kOwcTaskRunnable) return true;
  }
  return false;
}

static struct OwcTask *OwcSchedPick(void) {
  struct OwcTask *start, *t;
  OwcSchedWakeExpired();
  if (!(start = g_owc_sched.cursor)) start = g_owc_sched.tasks;
  if (!start) return 0;
  for (t = start; t; t = t->next) {
    if (t->state == kOwcTaskRunnable) {
      g_owc_sched.cursor = t->next ? t->next : g_owc_sched.tasks;
      return t;
    }
  }
  for (t = g_owc_sched.tasks; t && t != start; t = t->next) {
    if (t->state == kOwcTaskRunnable) {
      g_owc_sched.cursor = t->next ? t->next : g_owc_sched.tasks;
      return t;
    }
  }
  return 0;
}

static void OwcSchedHostYield(void) {
#ifdef OWC_WASM
  OwcImportSchedYield();
#elif defined(HAVE_SCHED_YIELD) && defined(HAVE_SCHED_H)
  sched_yield();
#else
  struct timespec ts = {0, 1000000};
  nanosleep(&ts, 0);
#endif
}

static void OwcSchedCleanupJump(struct Machine *m, int rc) {
  m->sysdepth = 0;
  m->sigdepth = 0;
  m->canhalt = false;
  m->nofault = false;
  m->insyscall = false;
  if (m->stashaddr) {
    CommitStash(m);
  }
  m->oplen = 0;
  m->reserving = false;
  CollectPageLocks(m);
  CollectGarbage(m, 0);
  if (IsMakingPath(m)) {
    AbandonPath(m);
  }
  if (rc == kMachineFatalSystemSignal) {
    HandleFatalSystemSignal(m, &g_siginfo);
  }
}

static void OwcSchedRemoveCurrent(void) {
  struct OwcTask **p;
  struct OwcTask *t = g_owc_sched.current;
  if (!t) return;
  for (p = &g_owc_sched.tasks; *p; p = &(*p)->next) {
    if (*p == t) {
      *p = t->next;
      break;
    }
  }
  if (g_owc_sched.cursor == t) {
    g_owc_sched.cursor = t->next ? t->next : g_owc_sched.tasks;
  }
  if (g_owc_sched.live > 0) --g_owc_sched.live;
  FreeMachine(t->machine);
  free(t);
  g_owc_sched.current = 0;
}

static _Noreturn void OwcSchedFinish(int rc) {
  OwcSchedResetTasks();
  exit(rc);
}

void OwcSchedAfterSyscall(struct Machine *m) {
  struct OwcTask *t;
  if (!g_owc_sched.active || !(t = g_owc_sched.current) ||
      t->machine != m || t->state != kOwcTaskRunning) {
    return;
  }
  if (!OwcSchedHasOtherRunnable(t)) return;
  t->state = kOwcTaskRunnable;
  siglongjmp(m->onhalt, kOwcSchedYield);
}

int OwcSchedFutexWait(struct Machine *m, i64 uaddr, u32 expect,
                      const struct timespec *deadline, int clock,
                      u32 bitset) {
  u8 *mem;
  struct OwcTask *t;
  if (!g_owc_sched.active || !(t = g_owc_sched.current) ||
      t->machine != m || t->state != kOwcTaskRunning) {
    return enosys();
  }
  if (!(mem = LookupAddress(m, uaddr))) return -1;
  if (Load32(mem) != expect) return eagain();
  t->state = kOwcTaskFutex;
  t->futex_addr = uaddr;
  t->futex_bitset = bitset;
  t->clock = clock;
  t->wake_rc = -ETIMEDOUT_LINUX;
  if (deadline) {
    t->has_deadline = true;
    t->deadline = *deadline;
    if (CompareTime(OwcSchedNow(clock), *deadline) >= 0) {
      OwcSchedMakeRunnable(t, -ETIMEDOUT_LINUX);
      return 0;
    }
  } else {
    t->has_deadline = false;
  }
  Put64(m->ax, 0);
  siglongjmp(m->onhalt, kOwcSchedBlock);
}

int OwcSchedFutexWake(struct Machine *m, i64 uaddr, u32 count, u32 bitset) {
  int rc = 0;
  struct OwcTask *t;
  (void)m;
  if (!count) return 0;
  for (t = g_owc_sched.tasks; t; t = t->next) {
    if (t->state == kOwcTaskFutex && t->futex_addr == uaddr &&
        (t->futex_bitset & bitset)) {
      OwcSchedMakeRunnable(t, 0);
      ++rc;
      if ((u32)rc == count) break;
    }
  }
  return rc;
}

int OwcSchedFutexRequeue(struct Machine *m, i64 uaddr, u32 wake_count,
                         u32 requeue_count, i64 uaddr2, u32 cmpval,
                         bool compare) {
  int rc = 0;
  u8 *mem;
  struct OwcTask *t;
  (void)m;
  if (compare) {
    if (!(mem = LookupAddress(m, uaddr))) return -1;
    if (Load32(mem) != cmpval) return eagain();
  }
  for (t = g_owc_sched.tasks; t && wake_count; t = t->next) {
    if (t->state == kOwcTaskFutex && t->futex_addr == uaddr) {
      OwcSchedMakeRunnable(t, 0);
      --wake_count;
      ++rc;
    }
  }
  for (t = g_owc_sched.tasks; t && requeue_count; t = t->next) {
    if (t->state == kOwcTaskFutex && t->futex_addr == uaddr) {
      t->futex_addr = uaddr2;
      --requeue_count;
      ++rc;
    }
  }
  return rc;
}

int OwcSchedEpollWait(struct Machine *m, int epfd, i64 eventsaddr,
                      i32 maxevents, const struct timespec *deadline, int clock,
                      bool restore_sigmask, u64 old_sigmask) {
  struct OwcTask *t;
  if (!g_owc_sched.active || !(t = g_owc_sched.current) ||
      t->machine != m || t->state != kOwcTaskRunning) {
    return enosys();
  }
  t->state = kOwcTaskEpoll;
  t->epfd = epfd;
  t->epoll_eventsaddr = eventsaddr;
  t->epoll_maxevents = maxevents;
  t->clock = clock;
  t->wake_rc = 0;
  t->restore_sigmask = restore_sigmask;
  t->old_sigmask = old_sigmask;
  if (deadline) {
    if (CompareTime(OwcSchedNow(clock), *deadline) >= 0) {
      t->state = kOwcTaskRunning;
      t->restore_sigmask = false;
      return 0;
    }
    t->has_deadline = true;
    t->deadline = *deadline;
  } else {
    t->has_deadline = false;
  }
  Put64(m->ax, 0);
  siglongjmp(m->onhalt, kOwcSchedBlock);
}

int OwcSchedEventfdRead(struct Machine *m, int fildes, i64 addr, u64 size) {
  struct OwcTask *t;
  if (!g_owc_sched.active || !(t = g_owc_sched.current) ||
      t->machine != m || t->state != kOwcTaskRunning) {
    return enosys();
  }
  t->state = kOwcTaskEventfdRead;
  t->eventfd = fildes;
  t->eventfd_readaddr = addr;
  t->eventfd_readsize = size;
  t->has_deadline = false;
  t->wake_rc = 0;
  Put64(m->ax, 0);
  siglongjmp(m->onhalt, kOwcSchedBlock);
}

_Noreturn void OwcSchedSleep(struct Machine *m, const struct timespec *deadline,
                             int clock) {
  struct OwcTask *t;
  if (!g_owc_sched.active || !(t = g_owc_sched.current) ||
      t->machine != m || t->state != kOwcTaskRunning) {
    exit(1);
  }
  if (CompareTime(OwcSchedNow(clock), *deadline) >= 0) {
    Put64(m->ax, 0);
    t->state = kOwcTaskRunnable;
    siglongjmp(m->onhalt, kOwcSchedYield);
  }
  t->state = kOwcTaskSleep;
  t->clock = clock;
  t->has_deadline = true;
  t->deadline = *deadline;
  t->wake_rc = 0;
  Put64(m->ax, 0);
  siglongjmp(m->onhalt, kOwcSchedBlock);
}

_Noreturn void OwcSchedThreadExit(struct Machine *m, int rc) {
  struct OwcTask *t;
  if (!g_owc_sched.active || !(t = g_owc_sched.current) ||
      t->machine != m) {
    exit(rc);
  }
  t->state = kOwcTaskExited;
  t->exitcode = rc;
  siglongjmp(m->onhalt, kOwcSchedExit);
}

_Noreturn void OwcSchedExitGroup(struct Machine *m, int rc) {
  (void)m;
  if (!g_owc_sched.active) exit(rc);
  g_owc_sched.exiting_group = true;
  g_owc_sched.exitcode = rc;
  siglongjmp(g_owc_sched.current->machine->onhalt, kOwcSchedExitGroup);
}

_Noreturn void OwcSchedStart(struct Machine *m) {
  int rc;
  long ops;
  struct OwcTask *t;
  OwcSchedResetTasks();
  g_owc_sched.active = true;
  g_owc_sched.system = m->system;
  if (OwcSchedAddMachine(m) == -1) exit(127);
  for (;;) {
    if (g_owc_sched.exiting_group) {
      OwcSchedFinish(g_owc_sched.exitcode);
    }
    if (!(t = OwcSchedPick())) {
      if (!g_owc_sched.live) {
        OwcSchedFinish(g_owc_sched.exitcode);
      }
      OwcSchedHostYield();
      continue;
    }
    g_owc_sched.current = t;
    t->state = kOwcTaskRunning;
    g_machine = t->machine;
    if (!(rc = sigsetjmp(t->machine->onhalt, 1))) {
      t->machine->canhalt = true;
      for (ops = 0;; ++ops) {
        STATISTIC(++interps);
        if (!atomic_load_explicit(&t->machine->attention,
                                  memory_order_acquire)) {
          ExecuteInstruction(t->machine);
        } else {
          CheckForSignals(t->machine);
        }
        if (ops >= OWC_SCHED_QUANTUM) {
          if (OwcSchedHasOtherRunnable(t)) {
            t->state = kOwcTaskRunnable;
            siglongjmp(t->machine->onhalt, kOwcSchedYield);
          }
          ops = 0;
        }
      }
    }
    OwcSchedCleanupJump(t->machine, rc);
    switch (rc) {
      case kOwcSchedYield:
        if (t->state == kOwcTaskRunning) t->state = kOwcTaskRunnable;
        break;
      case kOwcSchedBlock:
        break;
      case kOwcSchedExit:
        g_owc_sched.exitcode = t->exitcode;
        OwcSchedRemoveCurrent();
        if (!g_owc_sched.live) OwcSchedFinish(g_owc_sched.exitcode);
        break;
      case kOwcSchedExitGroup:
        OwcSchedFinish(g_owc_sched.exitcode);
      default:
        if (t->state == kOwcTaskRunning) t->state = kOwcTaskRunnable;
        break;
    }
  }
}

#endif /* OWC_WASM || OWC_COOP_TEST */
