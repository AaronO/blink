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
#include "blink/signal.h"
#include "blink/stats.h"
#include "blink/timespec.h"
#include "blink/x86.h"
#include "blink/xlat.h"

#ifdef HAVE_SCHED_H
#include <sched.h>
#endif

#ifdef OWC_WASM
#include "blink/owc.h"
#endif

// The readiness epoch wakes external waits without periodic probes. Finite
// deadlines are still clamped below; infinite waits normally wake through
// Atomics.notify and use INT_MAX only as a defensive host timeout.
#define kOwcIdleMaxParkMs 0x7fffffff

#define kOwcSchedYield     10001
#define kOwcSchedBlock     10002
#define kOwcSchedExit      10003
#define kOwcSchedExitGroup 10004
#define kOwcSchedExec      10005

#ifndef OWC_SCHED_QUANTUM
#define OWC_SCHED_QUANTUM 4096
#endif

#define OWC_WAIT_NOHANG 1

enum OwcTaskState {
  kOwcTaskRunnable,
  kOwcTaskRunning,
  kOwcTaskFutex,
  kOwcTaskEpoll,
  kOwcTaskEventfdRead,
  kOwcTaskTimerfdRead,
#ifdef OWC_WASM
  kOwcTaskRead,
  kOwcTaskWrite,  // blocked pty write (reuses the read_* park fields)
  kOwcTaskRecvmsg,
  kOwcTaskPoll,   // blocked poll()/ppoll(); re-probed by OwcPollFinishWait
#endif
  kOwcTaskSleep,
  kOwcTaskWait,
  kOwcTaskVfork,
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
  bool yield_after_syscall;
  u64 old_sigmask;
  int eventfd;
  i64 eventfd_readaddr;
  u64 eventfd_readsize;
#ifdef OWC_WASM
  int read_fd;  // also the write fd while in kOwcTaskWrite
  i64 read_addr;
  u64 read_size;
  int recvmsg_fd;
  i64 recvmsg_addr;
  int recvmsg_flags;
  i64 poll_fdsaddr;
  u64 poll_nfds;
#endif
  int wait_pid;
  i64 wait_wstatus_addr;
  i64 wait_rusage_addr;
  int vfork_pid;
  struct Machine *exec_machine;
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

struct OwcZombie {
  int pid;
  int ppid;
  i32 status;
  struct rusage rusage;
  struct OwcZombie *next;
};

struct OwcProcess {
  struct System *system;
  int ppid;
  struct OwcProcess *next;
};

static struct OwcScheduler g_owc_sched;
static struct OwcZombie *g_owc_zombies;
static struct OwcProcess *g_owc_processes;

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

static struct OwcProcess *OwcSchedFindProcess(struct System *s) {
  struct OwcProcess *p;
  for (p = g_owc_processes; p; p = p->next) {
    if (p->system == s) return p;
  }
  return 0;
}

int OwcSchedGetPpid(struct System *s) {
  struct OwcProcess *p;
  return s && (p = OwcSchedFindProcess(s)) ? p->ppid : 1;
}

int OwcSchedSetPpid(struct System *s, int ppid) {
  struct OwcProcess *p;
  if (!s) return einval();
  if ((p = OwcSchedFindProcess(s))) {
    p->ppid = ppid ? ppid : 1;
    return 0;
  }
  if (!(p = (struct OwcProcess *)calloc(1, sizeof(*p)))) return enomem();
  p->system = s;
  p->ppid = ppid ? ppid : 1;
  p->next = g_owc_processes;
  g_owc_processes = p;
  return 0;
}

void OwcSchedForgetSystem(struct System *s) {
  struct OwcProcess **p, *q;
  for (p = &g_owc_processes; (q = *p); p = &q->next) {
    if (q->system == s) {
      *p = q->next;
      free(q);
      return;
    }
  }
}

static void OwcSchedResetTasks(void) {
  struct OwcTask *t, *next;
  struct OwcZombie *z, *znext;
  struct OwcProcess *p, *pnext;
  for (t = g_owc_sched.tasks; t; t = next) {
    next = t->next;
    free(t);
  }
  for (z = g_owc_zombies; z; z = znext) {
    znext = z->next;
    free(z);
  }
  g_owc_zombies = 0;
  for (p = g_owc_processes; p; p = pnext) {
    pnext = p->next;
    free(p);
  }
  g_owc_processes = 0;
  memset(&g_owc_sched, 0, sizeof(g_owc_sched));
}

bool OwcSchedIsActive(void) {
  return g_owc_sched.active;
}

int OwcSchedAddMachine(struct Machine *m) {
  struct OwcTask *t;
  if (!g_owc_sched.active) return einval();
  if (OwcSchedFind(m)) return 0;
  if (!(t = (struct OwcTask *)calloc(1, sizeof(*t)))) return enomem();
  t->machine = m;
  t->state = kOwcTaskRunnable;
  t->futex_bitset = FUTEX_BITSET_MATCH_ANY_LINUX;
  t->next = g_owc_sched.tasks;
  g_owc_sched.tasks = t;
  g_owc_sched.cursor = t;
  if (g_owc_sched.current &&
      g_owc_sched.current->state == kOwcTaskRunning) {
    g_owc_sched.current->yield_after_syscall = true;
  }
  ++g_owc_sched.live;
  return 0;
}

// finds the machine for a live task with the given thread id inside
// the given thread group (system). used by tkill/tgkill to direct a
// signal at one specific thread under the cooperative scheduler.
struct Machine *OwcSchedFindTid(struct System *s, int tid) {
  struct OwcTask *t;
  for (t = g_owc_sched.tasks; t; t = t->next) {
    if (t->state != kOwcTaskExited && t->machine->system == s &&
        t->machine->tid == tid) {
      return t->machine;
    }
  }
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
#ifdef OWC_WASM
  t->read_fd = -1;
  t->read_addr = 0;
  t->read_size = 0;
  t->poll_fdsaddr = 0;
  t->poll_nfds = 0;
#endif
  t->wait_pid = 0;
  t->wait_wstatus_addr = 0;
  t->wait_rusage_addr = 0;
  t->vfork_pid = 0;
  t->exec_machine = 0;
  Put64(t->machine->ax, rc);
}

static void OwcSchedWakeVfork(int child_pid) {
  struct OwcTask *t;
  for (t = g_owc_sched.tasks; t; t = t->next) {
    if (t->state == kOwcTaskVfork && t->vfork_pid == child_pid) {
      OwcSchedMakeRunnable(t, child_pid);
    }
  }
}

static bool OwcSchedWaitPidMatches(int want, int got) {
  return want == -1 || want == 0 || want == got || want < -1;
}

static bool OwcSchedIsProcessAlive(int pid) {
  struct OwcTask *t;
  for (t = g_owc_sched.tasks; t; t = t->next) {
    if (t->machine->system->pid == pid) return true;
  }
  return false;
}

static bool OwcSchedHasChild(int ppid, int pid) {
  struct OwcTask *t;
  struct OwcZombie *z;
  for (t = g_owc_sched.tasks; t; t = t->next) {
    if (OwcSchedGetPpid(t->machine->system) == ppid &&
        OwcSchedWaitPidMatches(pid, t->machine->system->pid)) {
      return true;
    }
  }
  for (z = g_owc_zombies; z; z = z->next) {
    if (z->ppid == ppid && OwcSchedWaitPidMatches(pid, z->pid)) return true;
  }
  return false;
}

static int OwcSchedWriteWaitResult(struct Machine *m, i64 wstatus_addr,
                                   i64 rusage_addr, const struct OwcZombie *z) {
  u8 gwstatusb[4];
  struct rusage_linux grusage;
  if (wstatus_addr) {
    Write32(gwstatusb, z->status);
    if (CopyToUserWrite(m, wstatus_addr, gwstatusb, sizeof(gwstatusb)) == -1) {
      return -(XlatErrno(errno) & 0xfff);
    }
  }
  if (rusage_addr) {
    XlatRusageToLinux(&grusage, &z->rusage);
    if (CopyToUserWrite(m, rusage_addr, &grusage, sizeof(grusage)) == -1) {
      return -(XlatErrno(errno) & 0xfff);
    }
  }
  return z->pid;
}

static struct OwcZombie *OwcSchedTakeZombie(int ppid, int pid) {
  struct OwcZombie **p, *z;
  for (p = &g_owc_zombies; (z = *p); p = &z->next) {
    if (z->ppid == ppid && OwcSchedWaitPidMatches(pid, z->pid)) {
      *p = z->next;
      z->next = 0;
      return z;
    }
  }
  return 0;
}

static void OwcSchedWakeWaiters(void) {
  int rc;
  struct OwcTask *t;
  struct OwcZombie *z;
  for (t = g_owc_sched.tasks; t; t = t->next) {
    if (t->state != kOwcTaskWait) continue;
    if ((z = OwcSchedTakeZombie(t->machine->system->pid, t->wait_pid))) {
      rc = OwcSchedWriteWaitResult(t->machine, t->wait_wstatus_addr,
                                   t->wait_rusage_addr, z);
      free(z);
      OwcSchedMakeRunnable(t, rc);
    }
  }
}

static void OwcSchedReparentChildren(int oldppid) {
  struct OwcTask *t;
  struct OwcZombie *z;
  int newppid = g_owc_sched.system ? g_owc_sched.system->pid : 1;
  if (oldppid == newppid) newppid = 1;
  for (t = g_owc_sched.tasks; t; t = t->next) {
    if (OwcSchedGetPpid(t->machine->system) == oldppid) {
      OwcSchedSetPpid(t->machine->system, newppid);
    }
  }
  for (z = g_owc_zombies; z; z = z->next) {
    if (z->ppid == oldppid) z->ppid = newppid;
  }
}

static void OwcSchedRecordProcessExit(struct System *s, int rc) {
  struct OwcTask *t;
  struct OwcZombie *z;
  if (!s || s == g_owc_sched.system) return;
  OwcSchedWakeVfork(s->pid);
  if (!(z = (struct OwcZombie *)calloc(1, sizeof(*z)))) return;
  z->pid = s->pid;
  z->ppid = OwcSchedGetPpid(s);
  // negative rc = killed by signal -rc (WIFSIGNALED wait status);
  // otherwise a normal exit code (WIFEXITED).
  z->status = rc < 0 ? (-rc & 0x7f) : (rc & 255) << 8;
  z->next = g_owc_zombies;
  g_owc_zombies = z;
  // Process termination also generates SIGCHLD for the parent. waitpid's
  // zombie bookkeeping is independent of signal delivery: event-loop based
  // supervisors (Foot, Wine, GLib) commonly block SIGCHLD and consume the
  // siginfo through signalfd instead of calling waitpid speculatively.
  for (t = g_owc_sched.tasks; t; t = t->next) {
    if (t->state == kOwcTaskExited ||
        t->machine->system->pid != z->ppid) continue;
    EnqueueSignalInfo(t->machine, SIGCHLD_LINUX,
                      rc < 0 ? CLD_KILLED_LINUX : CLD_EXITED_LINUX,
                      z->pid, 0, 0, rc < 0 ? -rc : rc & 255);
    break;
  }
  OwcSchedReparentChildren(s->pid);
  OwcSchedWakeWaiters();
}

static bool OwcSchedIsBlocked(const struct OwcTask *t) {
  switch (t->state) {
    case kOwcTaskFutex:
    case kOwcTaskEpoll:
    case kOwcTaskEventfdRead:
    case kOwcTaskTimerfdRead:
#ifdef OWC_WASM
    case kOwcTaskRead:
    case kOwcTaskWrite:
    case kOwcTaskRecvmsg:
    case kOwcTaskPoll:
#endif
    case kOwcTaskSleep:
    case kOwcTaskWait:
    case kOwcTaskVfork:
      return true;
    default:
      return false;
  }
}

static void OwcSchedWakeExpired(void) {
  int rc;
  struct OwcTask *t;
  for (t = g_owc_sched.tasks; t; t = t->next) {
    if (t->state != kOwcTaskVfork && OwcSchedIsBlocked(t) &&
        HasPendingDeliverableSignal(t->machine)) {
      // a signal such as tgkill() is pending on a blocked task; wake it
      // with EINTR so the handler runs, mirroring linux syscall interrupt
      // semantics. ignored signals never wake (linux doesn't EINTR them).
      OwcSchedMakeRunnable(t, -EINTR_LINUX);
      continue;
    }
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
    } else if (t->state == kOwcTaskTimerfdRead) {
      i64 read_rc;
      if (OwcReadFinishWait(t->machine, t->eventfd, t->eventfd_readaddr,
                            t->eventfd_readsize, &read_rc)) {
        OwcSchedMakeRunnable(t, read_rc);
      }
#ifdef OWC_WASM
    } else if (t->state == kOwcTaskRead) {
      i64 read_rc;
      if (OwcReadFinishWait(t->machine, t->read_fd, t->read_addr,
                            t->read_size, &read_rc)) {
        OwcSchedMakeRunnable(t, read_rc);
      }
    } else if (t->state == kOwcTaskWrite) {
      i64 write_rc;
      if (OwcWriteFinishWait(t->machine, t->read_fd, t->read_addr,
                             t->read_size, &write_rc)) {
        OwcSchedMakeRunnable(t, write_rc);
      }
    } else if (t->state == kOwcTaskRecvmsg) {
      i64 recvmsg_rc;
      if (OwcRecvmsgFinishWait(t->machine, t->recvmsg_fd,
                               t->recvmsg_addr, t->recvmsg_flags,
                               &recvmsg_rc)) {
        OwcSchedMakeRunnable(t, recvmsg_rc);
      }
    } else if (t->state == kOwcTaskPoll) {
      rc = OwcPollFinishWait(t->machine, t->poll_fdsaddr, t->poll_nfds);
      if (rc) {
        OwcSchedMakeRunnable(t, rc);
      } else if (t->has_deadline &&
                 CompareTime(OwcSchedNow(t->clock), t->deadline) >= 0) {
        OwcSchedMakeRunnable(t, 0);
      }
#endif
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

int OwcSchedIdleParkMs(struct Machine *self, int want_ms) {
  i64 ms;
  int cap;
  struct OwcTask *t;
  struct timespec now, left;
  cap = want_ms;
  if (cap <= 0) return 0;
  if (!g_owc_sched.active) return cap;
  OwcSchedWakeExpired();
  for (t = g_owc_sched.tasks; t; t = t->next) {
    if (t->machine == self) continue;
    if (t->state == kOwcTaskRunnable || t->state == kOwcTaskRunning) {
      return 0;
    }
    if (!OwcSchedIsBlocked(t)) continue;
    if (t->state == kOwcTaskEpoll) {
      cap = OwcEpollNextWakeMs(t->machine, t->epfd, cap);
      if (cap <= 0) return 0;
    }
    if (t->has_deadline) {
      now = OwcSchedNow(t->clock);
      if (CompareTime(now, t->deadline) >= 0) return 0;
      left = SubtractTime(t->deadline, now);
      ms = (i64)left.tv_sec * 1000 + left.tv_nsec / 1000000;
      if (ms <= 0) return 0;
      if (cap > ms) cap = (int)ms;
    }
  }
  return cap;
}

// Parks the host thread for up to `ms` milliseconds. On wasm this blocks in
// the owc.idle_wait import (which returns early on stdin input or a pending
// signal); the native coop-test build simply sleeps.
static void OwcSchedIdlePark(int epoch, int ms) {
#ifdef OWC_WASM
  OwcIdleWait(epoch, ms);
#else
  struct timespec ts;
  ts.tv_sec = ms / 1000;
  ts.tv_nsec = (long)(ms % 1000) * 1000000;
  nanosleep(&ts, 0);
#endif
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

static int OwcSchedCountTasksInSystem(struct System *s) {
  int n = 0;
  struct OwcTask *t;
  for (t = g_owc_sched.tasks; t; t = t->next) {
    if (t->machine->system == s) ++n;
  }
  return n;
}

static void OwcSchedRemoveCurrent(bool exited_process) {
  struct OwcTask **p;
  struct OwcTask *t = g_owc_sched.current;
  if (!t) return;
  if (exited_process) {
    OwcSchedRecordProcessExit(t->machine->system, t->exitcode);
    OwcSchedForgetSystem(t->machine->system);
  }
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

static void OwcSchedRemoveSystem(struct System *s, int rc) {
  struct OwcTask **p, *t;
  OwcSchedRecordProcessExit(s, rc);
  OwcSchedForgetSystem(s);
  for (p = &g_owc_sched.tasks; (t = *p);) {
    if (t->machine->system == s) {
      *p = t->next;
      if (g_owc_sched.cursor == t) {
        g_owc_sched.cursor = t->next ? t->next : g_owc_sched.tasks;
      }
      if (g_owc_sched.live > 0) --g_owc_sched.live;
      FreeMachine(t->machine);
      free(t);
    } else {
      p = &t->next;
    }
  }
  g_owc_sched.current = 0;
}

static _Noreturn void OwcSchedFinish(int rc) {
  // The root process's System is never FreeSystem'd on the exit path;
  // flush its OWC_VA_TRACE record (no-op unless the env flag is set).
  if (g_machine && g_machine->system) OwcVaTraceDump(g_machine->system);
  OwcSchedResetTasks();
  // negative rc = terminated by signal -rc: exit 128+sig like a shell
  exit(rc < 0 ? 128 + (-rc & 0x7f) : rc);
}

void OwcSchedAfterSyscall(struct Machine *m) {
  struct OwcTask *t;
  if (!g_owc_sched.active || !(t = g_owc_sched.current) ||
      t->machine != m || t->state != kOwcTaskRunning) {
    return;
  }
  if (!t->yield_after_syscall) return;
  t->yield_after_syscall = false;
  if (!OwcSchedHasOtherRunnable(t)) return;
  t->state = kOwcTaskRunnable;
  siglongjmp(m->onhalt, kOwcSchedYield);
}

void OwcSchedYieldCurrent(struct Machine *m) {
  struct OwcTask *t;
  if (!g_owc_sched.active || !(t = g_owc_sched.current) ||
      t->machine != m || t->state != kOwcTaskRunning) {
    return;
  }
  if (!OwcSchedHasOtherRunnable(t)) return;
  t->state = kOwcTaskRunnable;
  Put64(m->ax, 0);
  siglongjmp(m->onhalt, kOwcSchedYield);
}

int OwcSchedWaitChild(struct Machine *m, int pid, int options,
                      i64 wstatus_addr, i64 rusage_addr) {
  int rc;
  struct OwcTask *t;
  struct OwcZombie *z;
  if (!g_owc_sched.active || !(t = g_owc_sched.current) ||
      t->machine != m || t->state != kOwcTaskRunning) {
    return enosys();
  }
  if ((z = OwcSchedTakeZombie(m->system->pid, pid))) {
    rc = OwcSchedWriteWaitResult(m, wstatus_addr, rusage_addr, z);
    free(z);
    return rc;
  }
  if (!OwcSchedHasChild(m->system->pid, pid)) {
    errno = ECHILD;
    return -1;
  }
  if (options & OWC_WAIT_NOHANG) return 0;
  t->state = kOwcTaskWait;
  t->wait_pid = pid;
  t->wait_wstatus_addr = wstatus_addr;
  t->wait_rusage_addr = rusage_addr;
  Put64(m->ax, 0);
  siglongjmp(m->onhalt, kOwcSchedBlock);
}

int OwcSchedWaitVfork(struct Machine *m, int child_pid) {
  struct OwcTask *t;
  if (!g_owc_sched.active || !(t = g_owc_sched.current) ||
      t->machine != m || t->state != kOwcTaskRunning) {
    return enosys();
  }
  t->state = kOwcTaskVfork;
  t->vfork_pid = child_pid;
  Put64(m->ax, child_pid);
  siglongjmp(m->onhalt, kOwcSchedBlock);
}

_Noreturn void OwcSchedReplaceCurrent(struct Machine *old,
                                      struct Machine *replacement) {
  struct OwcTask *t;
  if (!g_owc_sched.active || !(t = g_owc_sched.current) ||
      t->machine != old || !replacement) {
    exit(127);
  }
  // Linux releases a CLONE_VFORK parent once the child has committed a
  // successful exec. The replacement may not have run user code yet, so a
  // subsequent blocking pipe read still uses kOwcTaskRead below.
  OwcSchedWakeVfork(old->system->pid);
  t->exec_machine = replacement;
  siglongjmp(old->onhalt, kOwcSchedExec);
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
  // An already-expired deadline must not touch scheduler state: the task
  // is still Running, and demoting it here would make every later blocking
  // syscall bail with ENOSYS (JSC parking then degrades to a clock spin).
  if (deadline && CompareTime(OwcSchedNow(clock), *deadline) >= 0) {
    return etimedout();
  }
  t->state = kOwcTaskFutex;
  t->futex_addr = uaddr;
  t->futex_bitset = bitset;
  t->clock = clock;
  t->wake_rc = -ETIMEDOUT_LINUX;
  if (deadline) {
    t->has_deadline = true;
    t->deadline = *deadline;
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

int OwcSchedTimerfdRead(struct Machine *m, int fildes, i64 addr, u64 size,
                        const struct timespec *deadline, int clock) {
  struct OwcTask *t;
  if (!g_owc_sched.active || !(t = g_owc_sched.current) ||
      t->machine != m || t->state != kOwcTaskRunning) {
    return enosys();
  }
  t->state = kOwcTaskTimerfdRead;
  t->eventfd = fildes;
  t->eventfd_readaddr = addr;
  t->eventfd_readsize = size;
  t->clock = clock;
  t->has_deadline = deadline != 0;
  if (deadline) t->deadline = *deadline;
  t->wake_rc = 0;
  Put64(m->ax, 0);
  siglongjmp(m->onhalt, kOwcSchedBlock);
}

#ifdef OWC_WASM
int OwcSchedReadWait(struct Machine *m, int fildes, i64 addr, u64 size) {
  struct OwcTask *t;
  if (!g_owc_sched.active || !(t = g_owc_sched.current) ||
      t->machine != m || t->state != kOwcTaskRunning) {
    return enosys();
  }
  t->state = kOwcTaskRead;
  t->read_fd = fildes;
  t->read_addr = addr;
  t->read_size = size;
  t->has_deadline = false;
  Put64(m->ax, 0);
  siglongjmp(m->onhalt, kOwcSchedBlock);
}

int OwcSchedWriteWait(struct Machine *m, int fildes, i64 addr, u64 size) {
  struct OwcTask *t;
  if (!g_owc_sched.active || !(t = g_owc_sched.current) ||
      t->machine != m || t->state != kOwcTaskRunning) {
    return enosys();
  }
  t->state = kOwcTaskWrite;
  t->read_fd = fildes;
  t->read_addr = addr;
  t->read_size = size;
  t->has_deadline = false;
  Put64(m->ax, 0);
  siglongjmp(m->onhalt, kOwcSchedBlock);
}

int OwcSchedRecvmsgWait(struct Machine *m, int fildes, i64 msgaddr,
                        int flags) {
  struct OwcTask *t;
  if (!g_owc_sched.active || !(t = g_owc_sched.current) ||
      t->machine != m || t->state != kOwcTaskRunning) {
    return enosys();
  }
  t->state = kOwcTaskRecvmsg;
  t->recvmsg_fd = fildes;
  t->recvmsg_addr = msgaddr;
  t->recvmsg_flags = flags;
  t->has_deadline = false;
  Put64(m->ax, 0);
  siglongjmp(m->onhalt, kOwcSchedBlock);
}

int OwcSchedPollWait(struct Machine *m, i64 fdsaddr, u64 nfds,
                     const struct timespec *deadline, int clock,
                     bool restore_sigmask, u64 old_sigmask) {
  struct OwcTask *t;
  if (!g_owc_sched.active || !(t = g_owc_sched.current) ||
      t->machine != m || t->state != kOwcTaskRunning) {
    return enosys();
  }
  t->state = kOwcTaskPoll;
  t->poll_fdsaddr = fdsaddr;
  t->poll_nfds = nfds;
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
#endif

// finds a live process (thread group) by pid.
struct System *OwcSchedFindSystemPid(int pid) {
  struct OwcTask *t;
  for (t = g_owc_sched.tasks; t; t = t->next) {
    if (t->state != kOwcTaskExited && t->machine->system->pid == pid) {
      return t->machine->system;
    }
  }
  return 0;
}

#ifdef OWC_WASM
// enqueues a process-directed signal on one machine of the given system.
static void OwcSchedSignalSystem(struct System *s, int sig) {
  struct OwcTask *t;
  for (t = g_owc_sched.tasks; t; t = t->next) {
    if (t->state != kOwcTaskExited && t->machine->system == s) {
      EnqueueSignal(t->machine, sig);
      return;
    }
  }
}

// delivers `sig` to every process whose (resolved) process group is pgid.
// returns the number of processes signaled.
int OwcSchedSignalPgrp(int pgid, int sig) {
  int n = 0;
  struct OwcTask *t;
  struct System *last = 0;
  if (pgid <= 0) return 0;
  for (t = g_owc_sched.tasks; t; t = t->next) {
    if (t->state == kOwcTaskExited) continue;
    if (t->machine->system == last) continue;  // one signal per process
    if (OwcSystemPgid(t->machine->system) == pgid) {
      EnqueueSignal(t->machine, sig);
      last = t->machine->system;
      ++n;
    }
  }
  return n;
}

// delivers `sig` to the process with the given pid; esrch if unknown.
int OwcSchedSignalPid(int pid, int sig) {
  struct System *s;
  if (!(s = OwcSchedFindSystemPid(pid))) return esrch();
  if (sig) OwcSchedSignalSystem(s, sig);
  return 0;
}

// polls the host for externally raised signals (owc.pending_signals) and
// delivers them like an in-guest kill(2) to the foreground process group
// of the console tty, falling back to the root process. called from
// CheckInterrupt (syscall paths), from the scheduler quantum boundary
// (CPU-spinning guests) and from the scheduler idle loop (all-blocked
// guests, before/after idle_wait parks).
void OwcSchedPollHostSignals(void) {
  int sig, pgid;
  uint64_t mask;
  if (!(mask = OwcPendingSignals())) return;
  pgid = (int)OwcTtyForegroundPgrp();
  for (sig = 1; sig <= 64; ++sig) {
    if (!(mask & ((uint64_t)1 << (sig - 1)))) continue;
    if (g_owc_sched.active) {
      if (pgid > 0 && OwcSchedSignalPgrp(pgid, sig) > 0) continue;
      if (g_owc_sched.system) {
        OwcSchedSignalSystem(g_owc_sched.system, sig);
        continue;
      }
    }
    if (g_machine) EnqueueSignal(g_machine, sig);
  }
}
#else
void OwcSchedPollHostSignals(void) {
}

int OwcSchedSignalPgrp(int pgid, int sig) {
  (void)pgid;
  (void)sig;
  return 0;
}

int OwcSchedSignalPid(int pid, int sig) {
  (void)pid;
  (void)sig;
  return esrch();
}
#endif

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
  if (!g_owc_sched.active) exit(rc);
  if (m && m->system != g_owc_sched.system) {
    struct OwcTask *t;
    for (t = g_owc_sched.tasks; t; t = t->next) {
      if (t->machine->system == m->system) {
        t->state = kOwcTaskExited;
        t->exitcode = rc;
      }
    }
  } else {
    g_owc_sched.exiting_group = true;
  }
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
    int readiness_epoch = OwcReadinessEpoch();
    if (g_owc_sched.exiting_group) {
      OwcSchedFinish(g_owc_sched.exitcode);
    }
    if (!(t = OwcSchedPick())) {
      int park;
      if (!g_owc_sched.live) {
        OwcSchedFinish(g_owc_sched.exitcode);
      }
      // all tasks are blocked: this is where host-raised signals must be
      // noticed (idle_wait returns early when one becomes pending, and
      // OwcSchedWakeExpired then EINTR-wakes the target task).
      OwcSchedPollHostSignals();
      if ((park = OwcSchedIdleParkMs(0, kOwcIdleMaxParkMs)) > 0) {
        OwcSchedIdlePark(readiness_epoch, park);
      } else {
        OwcSchedHostYield();
      }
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
          // a guest spinning in pure computation never blocks and never
          // calls CheckInterrupt, so host-raised signals (Ctrl+C) are
          // polled here, once per quantum.
          OwcSchedPollHostSignals();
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
      case kOwcSchedExit: {
        // SYS_exit terminates one thread; the process ends only after its
        // last thread exits. Whole-process teardown is handled by exit_group.
        bool last_in_system =
            OwcSchedCountTasksInSystem(t->machine->system) <= 1;
        if (last_in_system) g_owc_sched.exitcode = t->exitcode;
        if (last_in_system && t->machine->system == g_owc_sched.system) {
          OwcSchedFinish(t->exitcode);
        }
        OwcSchedRemoveCurrent(last_in_system);
        if (!g_owc_sched.live) OwcSchedFinish(g_owc_sched.exitcode);
        break;
      }
      case kOwcSchedExitGroup:
        if (g_owc_sched.exiting_group || t->machine->system == g_owc_sched.system) {
          OwcSchedFinish(g_owc_sched.exitcode);
        }
        OwcSchedRemoveSystem(t->machine->system, g_owc_sched.exitcode);
        if (!g_owc_sched.live) OwcSchedFinish(g_owc_sched.exitcode);
        break;
      case kOwcSchedExec: {
        struct Machine *old = t->machine;
        t->machine = t->exec_machine;
        t->exec_machine = 0;
        t->state = kOwcTaskRunnable;
        OwcSchedForgetSystem(old->system);
        FreeMachine(old);
        break;
      }
      default:
        if (t->state == kOwcTaskRunning) t->state = kOwcTaskRunnable;
        break;
    }
  }
}

#endif /* OWC_WASM || OWC_COOP_TEST */
