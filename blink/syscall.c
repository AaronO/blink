/*-*- mode:c;indent-tabs-mode:nil;c-basic-offset:2;tab-width:8;coding:utf-8 -*-│
│ vi: set et ft=c ts=2 sts=2 sw=2 fenc=utf-8                               :vi │
╞══════════════════════════════════════════════════════════════════════════════╡
│ Copyright 2022 Justine Alexandra Roberts Tunney                              │
│                                                                              │
│ Permission to use, copy, modify, and/or distribute this software for         │
│ any purpose with or without fee is hereby granted, provided that the         │
│ above copyright notice and this permission notice appear in all copies.      │
│                                                                              │
│ THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL                │
│ WARRANTIES WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED                │
│ WARRANTIES OF MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE             │
│ AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL         │
│ DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR        │
│ PROFITS, WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER               │
│ TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE OR             │
│ PERFORMANCE OF THIS SOFTWARE.                                                │
╚─────────────────────────────────────────────────────────────────────────────*/
#include "blink/syscall.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <inttypes.h>
#include <limits.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/param.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <sys/times.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "blink/ancillary.h"
#include "blink/assert.h"
#include "blink/atomic.h"
#include "blink/bitscan.h"
#include "blink/bus.h"
#include "blink/case.h"
#include "blink/checked.h"
#include "blink/debug.h"
#include "blink/endian.h"
#include "blink/errno.h"
#include "blink/flag.h"
#include "blink/iovs.h"
#include "blink/limits.h"
#include "blink/linux.h"
#include "blink/loader.h"
#include "blink/log.h"
#include "blink/machine.h"
#include "blink/macros.h"
#include "blink/map.h"
#include "blink/ndelay.h"
#include "blink/overlays.h"
#include "blink/owclocks.h"
#include "blink/owcdrm.h"
#include "blink/owcpty.h"
#include "blink/owcsched.h"
#include "blink/owcshm.h"
#include "blink/pml4t.h"
#include "blink/preadv.h"
#include "blink/random.h"
#include "blink/signal.h"
#include "blink/stats.h"
#include "blink/strace.h"
#include "blink/swap.h"
#include "blink/thread.h"
#include "blink/timespec.h"
#include "blink/util.h"
#include "blink/vfs.h"
#include "blink/xlat.h"

#ifdef __linux
#include <sys/prctl.h>
#endif

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

#if defined(OWC_WASM) || defined(OWC_COOP_TEST)
#define OWC_SYNTH_FDS 1
#endif

#ifdef OWC_WASM
// temporary diagnostic tracing for the go-toolchain fork/exec + *at
// anchoring investigation; gated behind OWC_DBG so it costs nothing
// unless the env var is set. does not depend on LOG_ENABLED/NDEBUG.
static int OwcDbgEnabled(void) {
  static int cached = -1;
  if (cached < 0) cached = getenv("OWC_DBG") ? 1 : 0;
  return cached;
}
#define OWC_DBG(...)                              \
  do {                                             \
    if (__builtin_expect(OwcDbgEnabled(), 0)) {    \
      fprintf(stderr, __VA_ARGS__);                \
    }                                              \
  } while (0)
#endif

#ifdef __HAIKU__
#include <OS.h>
#include <sys/sockio.h>
#endif

#ifdef HAVE_SCHED_H
#include <sched.h>
#endif

#if !defined(OWC_SYNTH_FDS) && defined(HAVE_EPOLL_PWAIT1)
#include <sys/epoll.h>
#endif

#ifdef HAVE_SYS_MOUNT_H
#include <sys/mount.h>
#endif

#ifdef SO_LINGER_SEC
#define SO_LINGER_ SO_LINGER_SEC
#else
#define SO_LINGER_ SO_LINGER
#endif

#if defined(__APPLE__) || defined(__NetBSD__)
#define st_atim st_atimespec
#define st_ctim st_ctimespec
#define st_mtim st_mtimespec
#endif

#define SYSARGS0
#define SYSARGS1 , di
#define SYSARGS2 , di, si
#define SYSARGS3 , di, si, dx
#define SYSARGS4 , di, si, dx, r0
#define SYSARGS5 , di, si, dx, r0, r8
#define SYSARGS6 , di, si, dx, r0, r8, r9

#define SYSCALL(arity, ordinal, name, func, signature)            \
  case ordinal:                                                   \
    if (STRACE && FLAG_strace >= (signature)[0]) {                \
      Strace(m, name, true, &(signature)[1] SYSARGS##arity);      \
    }                                                             \
    ax = func(m SYSARGS##arity);                                  \
    if (STRACE && FLAG_strace) {                                  \
      Strace(m, name, false, &(signature)[1], ax SYSARGS##arity); \
    }                                                             \
    break

char *g_blink_path;
bool FLAG_statistics;

#ifdef OWC_WASM
static void OwcSpawnProbeExit(struct Machine *, int);

static bool OwcClockIsMonotonicFamily(int clock) {
  switch (clock) {
    case CLOCK_MONOTONIC_LINUX:
    case CLOCK_MONOTONIC_RAW_LINUX:
    case CLOCK_MONOTONIC_COARSE_LINUX:
    case CLOCK_BOOTTIME_LINUX:
    case CLOCK_BOOTTIME_ALARM_LINUX:
      return true;
    default:
      return false;
  }
}

static bool OwcClockIsRealtimeFamily(int clock) {
  switch (clock) {
    case CLOCK_REALTIME_LINUX:
    case CLOCK_REALTIME_COARSE_LINUX:
    case CLOCK_REALTIME_ALARM_LINUX:
    case CLOCK_TAI_LINUX:
      return true;
    default:
      return false;
  }
}

static int OwcXlatClock(int clock, clock_t *sysclock) {
  if (OwcClockIsMonotonicFamily(clock) || OwcClockIsRealtimeFamily(clock)) {
    *sysclock = clock;
    return 0;
  }
  LOGF("%s %d not supported yet", "clock", clock);
  return einval();
}

static clockid_t OwcHostClockFromLinux(int clock) {
  return OwcClockIsMonotonicFamily(clock) ? CLOCK_MONOTONIC : CLOCK_REALTIME;
}

#define OWC_IP_MTU_LINUX              14
#define OWC_IPV6_V6ONLY_LINUX         26
#define OWC_PR_GET_KEEPCAPS_LINUX     7
#define OWC_PR_SET_KEEPCAPS_LINUX     8
#define OWC_PR_SET_NAME_LINUX         15
#define OWC_PR_GET_NAME_LINUX         16
#define OWC_PR_GET_NO_NEW_PRIVS_LINUX 39
#define OWC_CAP_VERSION_1             0x19980330
#define OWC_CAP_VERSION_2             0x20071026
#define OWC_CAP_VERSION_3             0x20080522
#define OWC_CLONE_NEWNS_LINUX         0x00020000
#define OWC_MEMBARRIER_CMD_QUERY      0
#define OWC_MEMBARRIER_CMD_GLOBAL     1
#define OWC_MEMBARRIER_CMD_GLOBAL_EXPEDITED 2
#define OWC_MEMBARRIER_CMD_REGISTER_GLOBAL_EXPEDITED 4
#define OWC_MEMBARRIER_CMD_PRIVATE_EXPEDITED 8
#define OWC_MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED 16
#define OWC_MEMBARRIER_CMD_PRIVATE_EXPEDITED_SYNC_CORE 32
#define OWC_MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED_SYNC_CORE 64
#define OWC_MEMBARRIER_CMD_PRIVATE_EXPEDITED_RSEQ 128
#define OWC_MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED_RSEQ 256
#define OWC_MEMBARRIER_SUPPORTED_MASK \
  (OWC_MEMBARRIER_CMD_GLOBAL | OWC_MEMBARRIER_CMD_GLOBAL_EXPEDITED | \
   OWC_MEMBARRIER_CMD_REGISTER_GLOBAL_EXPEDITED | \
   OWC_MEMBARRIER_CMD_PRIVATE_EXPEDITED | \
   OWC_MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED)
#endif

#define STATX_TYPE_LINUX        0x00000001u
#define STATX_MODE_LINUX        0x00000002u
#define STATX_NLINK_LINUX       0x00000004u
#define STATX_UID_LINUX         0x00000008u
#define STATX_GID_LINUX         0x00000010u
#define STATX_ATIME_LINUX       0x00000020u
#define STATX_MTIME_LINUX       0x00000040u
#define STATX_CTIME_LINUX       0x00000080u
#define STATX_INO_LINUX         0x00000100u
#define STATX_SIZE_LINUX        0x00000200u
#define STATX_BLOCKS_LINUX      0x00000400u
#define STATX_BASIC_STATS_LINUX 0x000007ffu
#define STATX_RESERVED_LINUX    0x80000000u

struct statx_timestamp_linux {
  u8 sec[8];
  u8 nsec[4];
  u8 reserved[4];
};

struct statx_linux {
  u8 mask[4];
  u8 blksize[4];
  u8 attributes[8];
  u8 nlink[4];
  u8 uid[4];
  u8 gid[4];
  u8 mode[2];
  u8 spare0[2];
  u8 ino[8];
  u8 size[8];
  u8 blocks[8];
  u8 attributes_mask[8];
  struct statx_timestamp_linux atime;
  struct statx_timestamp_linux btime;
  struct statx_timestamp_linux ctime;
  struct statx_timestamp_linux mtime;
  u8 rdev_major[4];
  u8 rdev_minor[4];
  u8 dev_major[4];
  u8 dev_minor[4];
  u8 mnt_id[8];
  u8 dio_mem_align[4];
  u8 dio_offset_align[4];
  u8 spare3[96];
};

_Static_assert(sizeof(struct statx_linux) == 256, "statx abi");

// delegate to work around function pointer errors, b/c
// old musl toolchains using `int ioctl(int, int, ...)`
static int SystemIoctl(int fd, unsigned long request, ...) {
  va_list va;
  uintptr_t arg;
  va_start(va, request);
  arg = va_arg(va, uintptr_t);
  va_end(va);
  return VfsIoctl(fd, request, (void *)arg);
}

#ifdef __EMSCRIPTEN__
// If this runs on the main thread, the browser is blocked until we return
// back to the main loop. Yield regularly when the process waits for some
// user input.

int em_poll(struct pollfd *fds, nfds_t nfds, int timeout) {
  int ret = VfsPoll(fds, nfds, timeout);
  if (ret == 0) emscripten_sleep(50);
  return ret;
}

ssize_t em_readv(int fd, const struct iovec *iov, int iovcnt) {
  // Handle blocking reads by waiting for POLLIN
  if ((VfsFcntl(fd, F_GETFL, 0) & O_NONBLOCK) == 0) {
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = POLLIN;
    while (em_poll(&pfd, 1, 50) == 0) {
    }
  }
  size_t ret = VfsReadv(fd, iov, iovcnt);
  if (ret == -1 && errno == EAGAIN) emscripten_sleep(50);
  return ret;
}
#endif

static int my_tcgetwinsize(int fd, struct winsize *ws) {
  return VfsIoctl(fd, TIOCGWINSZ, (void *)ws);
}

static int my_tcsetwinsize(int fd, const struct winsize *ws) {
  return VfsIoctl(fd, TIOCSWINSZ, (void *)ws);
}

const struct FdCb kFdCbHost = {
    .close = VfsClose,
#ifdef __EMSCRIPTEN__
    .readv = em_readv,
#else
    .readv = VfsReadv,
#endif
    .writev = VfsWritev,
#ifdef __EMSCRIPTEN__
    .poll = em_poll,
#else
    .poll = VfsPoll,
#endif
    .tcgetattr = VfsTcgetattr,
    .tcsetattr = VfsTcsetattr,
    .tcgetwinsize = my_tcgetwinsize,
    .tcsetwinsize = my_tcsetwinsize,
};

struct Fd *GetAndLockFd(struct Machine *m, int fildes) {
  struct Fd *fd;
  LOCK(&m->system->fds.lock);
  if ((fd = GetFd(&m->system->fds, fildes))) LockFd(fd);
  UNLOCK(&m->system->fds.lock);
  return fd;
}

int GetDirFildes(int fildes) {
  if (fildes == AT_FDCWD_LINUX) return AT_FDCWD;
  return fildes;
}

const char *GetDirFildesPath(struct System *s, int fildes) {
  struct Fd *fd;
  if (fildes == AT_FDCWD_LINUX) return ".";
  if ((fd = GetFd(&s->fds, fildes))) return fd->path;
  return 0;
}

void SignalActor(struct Machine *m) {
  for (;;) {
    STATISTIC(++interps);
    JitlessDispatch(DISPATCH_NOTHING);
    if (atomic_load_explicit(&m->attention, memory_order_acquire)) {
      if (m->restored) break;
      CheckForSignals(m);
    }
  }
}

bool DeliverSignalRecursively(struct Machine *m, int sig) {
  bool issigsuspend;
  sigset_t unblock, oldmask;
  SYS_LOGF("recursing %s", DescribeSignal(sig));
  if (m->sigdepth >= kMaxSigDepth) {
    LOGF("exceeded max signal depth");
    return false;
  }
  // we're officially calling a signal handler
  // run the signal handler code inside the i/o routine
  // it's very important that no locks are currently held
  // garbage may exist on the freelist for calls like sendmsg
  ++m->sigdepth;
  if ((issigsuspend = m->issigsuspend)) {
    m->issigsuspend = false;
    unassert(!sigemptyset(&unblock));
    unassert(!pthread_sigmask(SIG_BLOCK, &unblock, &oldmask));
  }
  m->restored = false;
  m->insyscall = false;
  SignalActor(m);
  m->insyscall = true;
  m->restored = false;
  if (issigsuspend) {
    unassert(!pthread_sigmask(SIG_SETMASK, &oldmask, 0));
    m->issigsuspend = true;
  }
  --m->sigdepth;
  return true;
}

bool CheckInterrupt(struct Machine *m, bool restartable) {
  bool res, restart;
  int sig, delivered;
#ifdef OWC_WASM
  // host-raised signals (terminal Ctrl+C -> SIGINT via owc.pending_signals)
  // surface here: blocking host paths return -EINTR when one is pending,
  // and INTERRUPTIBLE/RESTARTABLE call us. deliver them to the foreground
  // process before consuming this machine's queue.
  OwcSchedPollHostSignals();
#endif
  // an actual i/o call just received EINTR from the kernel
HandleSomeMoreInterrupts:
  // determine if there's any signals pending for our guest
  Put64(m->ax, -EINTR_LINUX);
  if ((sig = ConsumeSignal(m, &delivered, &restart))) {
    TerminateSignal(m, sig, 0);
  }
  if (delivered) {
    if (DeliverSignalRecursively(m, delivered)) {
      if (restart && restartable) {
        // try to consume some more signals while we're here
        goto HandleSomeMoreInterrupts;
      } else {
        // let the i/o routine return eintr
        errno = EINTR;
        res = true;
      }
    } else {
      errno = EINTR;
      res = true;
    }
  } else {
    // no signal is being delivered
    res = false;
  }
  m->interrupted = res;
  return res;
}

static struct Futex *FindFutex(struct Machine *m, i64 addr) {
  struct Dll *e;
  for (e = dll_first(g_bus->futexes.active); e;
       e = dll_next(g_bus->futexes.active, e)) {
    if (FUTEX_CONTAINER(e)->addr == addr) {
      return FUTEX_CONTAINER(e);
    }
  }
  return 0;
}

static int SysFutexWake(struct Machine *m, i64 uaddr, u32 count) {
  int rc;
  struct Futex *f;
  if (!count) return 0;
#ifdef OWC_COOP_SCHED
  if (OwcSchedIsActive()) {
    return OwcSchedFutexWake(m, uaddr, count, FUTEX_BITSET_MATCH_ANY_LINUX);
  }
#endif
  LOCK(&g_bus->futexes.lock);
  if ((f = FindFutex(m, uaddr))) {
    LOCK(&f->lock);
  }
  UNLOCK(&g_bus->futexes.lock);
  if (f && f->waiters) {
    THR_LOGF("pid=%d tid=%d is waking %d waiters at address %#" PRIx64,
             m->system->pid, m->tid, f->waiters, uaddr);
    if (count == 1) {
      unassert(!pthread_cond_signal(&f->cond));
      rc = 1;
    } else {
      unassert(!pthread_cond_broadcast(&f->cond));
      rc = f->waiters;
    }
    UNLOCK(&f->lock);
  } else {
    if (f) UNLOCK(&f->lock);
    THR_LOGF("pid=%d tid=%d is waking no one at address %#" PRIx64,
             m->system->pid, m->tid, uaddr);
    rc = 0;
  }
  return rc;
}

static void ClearChildTid(struct Machine *m) {
#if defined(HAVE_FORK) || defined(HAVE_THREADS) || defined(OWC_COOP_SCHED)
  _Atomic(int) *ctid;
  if (m->ctid) {
    THR_LOGF("ClearChildTid(%#" PRIx64 ")", m->ctid);
    if ((ctid = (_Atomic(int) *)LookupAddress(m, m->ctid))) {
      atomic_store_explicit(ctid, 0, memory_order_seq_cst);
    } else {
      THR_LOGF("invalid clear child tid address %#" PRIx64, m->ctid);
    }
  }
  SysFutexWake(m, m->ctid, INT_MAX);
#endif
}

_Noreturn void SysExitGroup(struct Machine *m, int rc) {
  THR_LOGF("pid=%d tid=%d SysExitGroup", m->system->pid, m->tid);
#ifdef OWC_WASM
  if (OwcSpawnProbeIsActive(m)) OwcSpawnProbeExit(m, rc);
  OwcLocksDropPid(m->system->pid);
#endif
  ClearChildTid(m);
#ifdef OWC_COOP_SCHED
  if (OwcSchedIsActive()) OwcSchedExitGroup(m, rc);
#endif
#ifdef OWC_WASM
  _Exit(rc);
#endif
  if (m->system->isfork) {
#ifndef NDEBUG
    if (FLAG_statistics) {
      PrintStats();
    }
#endif
    THR_LOGF("calling _Exit(%d)", rc);
    _Exit(rc);
  } else {
    THR_LOGF("calling exit(%d)", rc);
    KillOtherThreads(m->system);
#ifdef HAVE_JIT
    DisableJit(&m->system->jit);  // unmapping exec pages is slow
#endif
    if (m->system->trapexit && !m->system->exited) {
      m->system->exited = true;
      m->system->exitcode = rc;
      HaltMachine(m, kMachineExitTrap);
    }
    FreeMachine(m);
#ifdef HAVE_JIT
    ShutdownJit();
#endif
#ifndef NDEBUG
    if (FLAG_statistics) {
      PrintStats();
    }
#endif
    exit(rc);
  }
}

_Noreturn void SysExit(struct Machine *m, int rc) {
#ifdef OWC_WASM
  if (OwcSpawnProbeIsActive(m)) OwcSpawnProbeExit(m, rc);
#endif
#ifdef OWC_COOP_SCHED
  if (OwcSchedIsActive()) {
    THR_LOGF("pid=%d tid=%d SysExit", m->system->pid, m->tid);
    ClearChildTid(m);
    OwcSchedThreadExit(m, rc);
  }
#endif
#ifdef HAVE_THREADS
  THR_LOGF("pid=%d tid=%d SysExit", m->system->pid, m->tid);
  if (IsOrphan(m)) {
    SysExitGroup(m, rc);
  } else {
    ClearChildTid(m);
    FreeMachine(m);
    pthread_exit(EXIT_SUCCESS);
  }
#else
  SysExitGroup(m, rc);
#endif
}

#ifdef OWC_WASM

#define kOwcSpawnProbeExec        10001
#define kOwcSpawnProbeUnsupported 10002

struct OwcProbeFd {
  int guest;
  int host;
  int oflags;
  struct OwcProbeFd *next;
};

struct OwcSpawnChild {
  int pid;
  i32 status;
  struct OwcSpawnChild *next;
};

struct OwcSpawnProbe {
  struct Machine *machine;
  struct OwcProbeFd *fds;
  int pid;
  int exit_code;
  int spawn_errno;
  u64 unsupported_sysno;
  char cwd[VFS_PATH_MAX];
};

struct OwcMemSnapshotPage {
  i64 virt;
  u8 data[4096];
  struct OwcMemSnapshotPage *next;
};

struct OwcMemSnapshot {
  struct OwcMemSnapshotPage *pages;
};

static struct OwcSpawnProbe *g_owc_spawn_probe;
static struct OwcSpawnChild *g_owc_spawn_children;
static int g_owc_next_spawn_pid = 200000;

bool OwcSpawnProbeIsActive(struct Machine *m) {
  return m && m->owc_spawn_probe_active && g_owc_spawn_probe &&
         g_owc_spawn_probe->machine == m;
}

static struct OwcProbeFd *OwcProbeFindFd(struct OwcSpawnProbe *p, int guest) {
  struct OwcProbeFd *fd;
  for (fd = p->fds; fd; fd = fd->next) {
    if (fd->guest == guest) return fd;
  }
  return 0;
}

static void OwcProbeRemoveFd(struct OwcSpawnProbe *p, int guest) {
  struct OwcProbeFd **pp, *fd;
  for (pp = &p->fds; (fd = *pp); pp = &fd->next) {
    if (fd->guest == guest) {
      *pp = fd->next;
      free(fd);
      return;
    }
  }
}

static int OwcProbeSetFd(struct OwcSpawnProbe *p, int guest, int host,
                         int oflags) {
  struct OwcProbeFd *fd;
  OwcProbeRemoveFd(p, guest);
  if (!(fd = (struct OwcProbeFd *)calloc(1, sizeof(*fd)))) {
    return enomem();
  }
  fd->guest = guest;
  fd->host = host;
  fd->oflags = oflags;
  fd->next = p->fds;
  p->fds = fd;
  return guest;
}

static int OwcProbeInitFds(struct OwcSpawnProbe *p, struct Machine *m) {
  struct Dll *e;
  struct Fd *fd;
  LOCK(&m->system->fds.lock);
  for (e = dll_first(m->system->fds.list); e; e = dll_next(m->system->fds.list, e)) {
    fd = FD_CONTAINER(e);
    if (OwcProbeSetFd(p, FdGuestFd(fd), fd->fildes, FdOflags(fd)) == -1) {
      UNLOCK(&m->system->fds.lock);
      return -1;
    }
  }
  UNLOCK(&m->system->fds.lock);
  return 0;
}

static void OwcProbeFreeFds(struct OwcSpawnProbe *p) {
  struct OwcProbeFd *fd, *next;
  for (fd = p->fds; fd; fd = next) {
    next = fd->next;
    free(fd);
  }
  p->fds = 0;
}

static void OwcFreeMemSnapshot(struct OwcMemSnapshot *snap) {
  struct OwcMemSnapshotPage *page, *next;
  for (page = snap->pages; page; page = next) {
    next = page->next;
    free(page);
  }
  snap->pages = 0;
}

static int OwcSnapshotMemPage(struct Machine *m, struct OwcMemSnapshot *snap,
                              i64 virt, u64 entry) {
  u8 *host;
  struct OwcMemSnapshotPage *page;
  if ((entry & (PAGE_RW | PAGE_RSRV)) != PAGE_RW) return 0;
  if (!(host = GetPageAddress(m->system, entry, false))) return 0;
  if (!(page = (struct OwcMemSnapshotPage *)malloc(sizeof(*page)))) {
    return enomem();
  }
  page->virt = virt;
  memcpy(page->data, host, sizeof(page->data));
  page->next = snap->pages;
  snap->pages = page;
  return 0;
}

static int OwcSnapshotMemTable(struct Machine *m, struct OwcMemSnapshot *snap,
                               i64 addr, unsigned level, u64 pt, i64 a,
                               i64 b) {
  u8 *table;
  u64 entry;
  i64 i, page;
  if (!(table = GetPageAddress(m->system, pt, level == 39))) return 0;
  for (i = a; i < b; ++i) {
    entry = LoadPte(table + i * 8);
    if (!(entry & PAGE_V)) continue;
    page = (addr | i << level) << 16 >> 16;
    if (level == 12) {
      if (OwcSnapshotMemPage(m, snap, page, entry) == -1) return -1;
    } else if (!(entry & PAGE_PS)) {
      if (OwcSnapshotMemTable(m, snap, page, level - 9, entry, 0, 512) ==
          -1) {
        return -1;
      }
    }
  }
  return 0;
}

static int OwcSnapshotMemory(struct Machine *m, struct OwcMemSnapshot *snap) {
  u64 cr3;
  memset(snap, 0, sizeof(*snap));
  if (m->mode.omode != XED_MODE_LONG) return 0;
  cr3 = m->system->cr3;
  if (OwcSnapshotMemTable(m, snap, 0, 39, cr3, 256, 512) == -1 ||
      OwcSnapshotMemTable(m, snap, 0, 39, cr3, 0, 256) == -1) {
    OwcFreeMemSnapshot(snap);
    return -1;
  }
  return 0;
}

static void OwcRestoreMemory(struct Machine *m, struct OwcMemSnapshot *snap) {
  u8 *host;
  u64 entry;
  struct OwcMemSnapshotPage *page;
  for (page = snap->pages; page; page = page->next) {
    if ((entry = FindPageTableEntry(m, page->virt)) &&
        !(entry & PAGE_RSRV) &&
        (host = GetPageAddress(m->system, entry, false))) {
      memcpy(host, page->data, sizeof(page->data));
    }
  }
}

static int OwcCloneFdTable(struct System *dst, struct System *src) {
  struct Dll *e;
  struct Fd *fd, *fd2;
  LOCK(&src->fds.lock);
  LOCK(&dst->fds.lock);
  for (e = dll_first(src->fds.list); e; e = dll_next(src->fds.list, e)) {
    fd = FD_CONTAINER(e);
    if (!(fd2 = ShareFd(&dst->fds, fd, FdGuestFd(fd), FdOflags(fd)))) {
      UNLOCK(&dst->fds.lock);
      UNLOCK(&src->fds.lock);
      return enomem();
    }
#ifdef OWC_WASM
    // Cooperative fork keeps parent and child inside one wasm instance. A
    // host-backed Fd therefore cannot reuse the exact same imported fd number:
    // exec's CLOEXEC cleanup in the child would delete/close the parent's host
    // table entry too. Mint a host alias, just as a real kernel creates another
    // descriptor reference to the shared open-file description at fork.
    if (fd->cb == &kFdCbHost && fd->socktype) {
      int hostfd = OwcDup(fd->fildes);
      // Some synthetic host callbacks carry socket metadata but no entry in
      // the imported host-fd table. Preserve ShareFd's existing semantics for
      // those rather than turning one unaliasable descriptor into fork(ENOMEM).
      if (hostfd != -1) fd2->fildes = hostfd;
    }
#endif
    (void)fd2;
  }
  UNLOCK(&dst->fds.lock);
  UNLOCK(&src->fds.lock);
  return 0;
}

static char *OwcStrdup(const char *s) {
  return s ? strdup(s) : 0;
}

static u64 OwcCloneMemoryLeaf(struct System *dst, struct System *src,
                              u64 entry, i64 virt) {
  u8 *dstpage, *srcpage;
  u64 page, flags;
  // Phase 3 arena-to-arena clone: when the parent page is a direct-window
  // page and the child claimed its own partition, the copy is a straight
  // memcpy at the same window offset under the child's skew, and the PTE
  // shape is preserved (committed pages get a fresh g_hostpages slot for
  // the child's frame; uncommitted anonymous reservations — PAGE_RSRV
  // with the VA in PAGE_TA — are valid for the child verbatim, so the
  // commit stays lazy instead of Phase 1's eager copy-through-memset).
  if ((entry & PAGE_DIRECT) && dst->dm_base && (u64)virt < dst->dm_ceil) {
    u64 out;
    if (entry & PAGE_HOST) {
      srcpage = FindHostPage(entry);
      dstpage = dst->dm_base + ((u64)virt & PAGE_TA);
      if (srcpage) {
        memcpy(dstpage, srcpage, 4096);
      } else {
        memset(dstpage, 0, 4096);
      }
      page = TrackHostPage(dstpage);
      // PAGE_FILE is stripped like the paged clone arm below: the child
      // System has no filemap records of its own.
      out = (page & PAGE_TA) | (entry & ~(PAGE_TA | PAGE_LOCKS | PAGE_FILE));
      STATISTIC(++dm_fork_arena_pages);
    } else {
      unassert(entry & PAGE_RSRV);
      out = entry & ~(PAGE_LOCKS | PAGE_FILE);
    }
    dst->vss += 1;
    if (out & PAGE_RSRV) {
      dst->memstat.reserved += 1;
    } else {
      dst->memstat.committed += 1;
    }
    OwcDmSyncByte(dst, virt, out);
    return out;
  }
  // A fork child must keep untouched anonymous reservations lazy. Direct-map
  // parents additionally record the guest VA in PAGE_TA, which is stripped
  // along with PAGE_DIRECT because the child is paged. Copying these entries
  // through AllocateAnonymousPage() would eagerly materialize every byte of
  // large PROT_NONE reservations (Wine reserves about 1.5 GiB), exhausting
  // wasm32 memory before a vfork child can exec.
  if ((entry & (PAGE_RSRV | PAGE_MAP)) == PAGE_RSRV) {
    dst->vss += 1;
    dst->memstat.reserved += 1;
    return entry & ~(PAGE_TA | PAGE_DIRECT | PAGE_FILE);
  }
  if ((page = AllocateAnonymousPage(dst)) == -1) {
#ifdef OWC_WASM
    OwcTraceMissing("fork leaf ENOMEM at", virt);
    OwcTraceMissing("fork leaf entry", (i64)entry);
    OwcTraceMissing("fork leaf dst rss", (i64)dst->rss);
#endif
    return -1;
  }
  dstpage = FindHostPage(page);
  if (entry & PAGE_HOST) {
    srcpage = FindHostPage(entry);
    if (srcpage) {
      memcpy(dstpage, srcpage, 4096);
    } else {
      memset(dstpage, 0, 4096);
    }
  } else {
    memset(dstpage, 0, 4096);
  }
  // PAGE_DIRECT is per-System state: without a child partition the child
  // gets a normal anonymous page (paged mode). Committed direct parent
  // pages carry PAGE_HOST with a real g_hostpages slot, so the
  // FindHostPage copy above already reads the parent's window bytes;
  // uncommitted direct-anon pages (RSRV, no HOST) hit the memset arm.
  flags = entry & ~(PAGE_TA | PAGE_HOST | PAGE_MAP | PAGE_MUG | PAGE_FILE |
                    PAGE_LOCKS | PAGE_RSRV | PAGE_DIRECT);
  dst->vss += 1;
  dst->memstat.committed += 1;
  return (page & (PAGE_TA | PAGE_HOST)) | flags | PAGE_V;
}

// A page-table entry whose PAGE_HOST index points past the host-page
// registry would send FindHostPage into an out-of-bounds read (a wasm
// trap that kills the whole instance). The clone walk visits EVERY slot
// of every table — unlike normal execution, which only walks VAs the
// guest actually touches — so it must treat a malformed entry as data
// corruption to report, not trust it.
static bool OwcClonablePte(u64 entry, unsigned level, int i) {
  if ((entry & PAGE_HOST) && !HasLinearMapping() &&
      ((entry & PAGE_TA) >> 12) >= g_hostpages.n) {
    OwcTraceMissing("fork bogus pte level", level);
    OwcTraceMissing("fork bogus pte index", i);
    OwcTraceMissing("fork bogus pte entry", entry);
    return false;
  }
  return true;
}

static u64 OwcCloneMemoryTable(struct System *dst, struct System *src, u64 pt,
                               unsigned level, i64 virt) {
  u8 *srcpage, *dstpage;
  u64 child, entry, out;
  int i;
  if ((child = AllocatePageTable(dst)) == -1) return -1;
  srcpage = GetPageAddress(src, pt, level == 39);
  dstpage = GetPageAddress(dst, child, level == 39);
  if (!srcpage || !dstpage) return -1;
  for (i = 0; i < 512; ++i) {
    entry = LoadPte(srcpage + i * 8);
    if (!(entry & PAGE_V)) continue;
    if (!OwcClonablePte(entry, level, i)) return -1;
    if (level > 12 && !(entry & PAGE_PS)) {
      out = OwcCloneMemoryTable(dst, src, entry, level - 9,
                                virt | ((i64)i << level));
    } else if (level == 12) {
      out = OwcCloneMemoryLeaf(dst, src, entry, virt | ((i64)i << level));
    } else {
      OwcTraceMissing("fork PS-page clone at level", level);
      OwcTraceMissing("fork PS-page entry", entry);
      OwcTraceMissing("fork PS-page index", i);
      out = -1;
    }
    if (out == -1) return -1;
    StorePte(dstpage + i * 8, out);
  }
  return child;
}

static int OwcCloneAddressSpace(struct System *dst, struct System *src) {
  if (src->real) {
    if (!dst->real) return enomem();
    memcpy(dst->real, src->real, kRealSize);
  }
  if (src->cr3) {
    u64 cr3 = OwcCloneMemoryTable(dst, src, src->cr3, 39, 0);
    if (cr3 == -1) {
      // Leave cr3 = 0 so FreeSystem's teardown doesn't walk PTE -1 into
      // an out-of-bounds host-page index (it used to trap right here
      // when a big process's fork ran the allocator dry). Page tables
      // allocated by the failed partial clone are recycled with the
      // System's host pages.
      dst->cr3 = 0;
      OwcTraceMissing("fork clone ENOMEM, parent rss", (i64)src->rss);
      return enomem();
    }
    dst->cr3 = cr3;
  }
  return 0;
}

static void OwcCopySystemProcessState(struct System *dst, struct System *src,
                                      int pid) {
  dst->dlab = src->dlab;
  dst->loaded = src->loaded;
  dst->iscosmo = src->iscosmo;
  dst->trapexit = src->trapexit;
  dst->brkchanged = src->brkchanged;
  dst->efer = src->efer;
  dst->cr0 = src->cr0;
  dst->cr2 = src->cr2;
  dst->cr4 = src->cr4;
  dst->brk = src->brk;
  dst->automap = src->automap;
  dst->memchurn = src->memchurn;
  dst->codestart = src->codestart;
  dst->codesize = src->codesize;
  dst->ender = src->ender;
  dst->exec = src->exec;
  dst->redraw = src->redraw;
  dst->onfilemap = src->onfilemap;
  dst->onsymbols = src->onsymbols;
  dst->onbinbase = src->onbinbase;
  dst->onlongbranch = src->onlongbranch;
  dst->onromwriteattempt = src->onromwriteattempt;
  dst->pid = pid;
  dst->next_tid = src->next_tid;
  dst->gdt_limit = src->gdt_limit;
  dst->idt_limit = src->idt_limit;
  dst->gdt_base = src->gdt_base;
  dst->idt_base = src->idt_base;
  dst->elf.base = src->elf.base;
  dst->elf.aslr = src->elf.aslr;
  dst->elf.at_base = src->elf.at_base;
  dst->elf.at_phdr = src->elf.at_phdr;
  dst->elf.at_phent = src->elf.at_phent;
  dst->elf.at_entry = src->elf.at_entry;
  dst->elf.at_phnum = src->elf.at_phnum;
  memcpy(dst->elf.rng, src->elf.rng, sizeof(dst->elf.rng));
  dst->elf.prog = OwcStrdup(src->elf.prog);
  dst->elf.execfn = OwcStrdup(src->elf.execfn);
  dst->elf.interpreter = OwcStrdup(src->elf.interpreter);
  memcpy(&dst->exec_sigmask, &src->exec_sigmask, sizeof(dst->exec_sigmask));
  memcpy(dst->hands, src->hands, sizeof(dst->hands));
  dst->blinksigs = src->blinksigs;
  memcpy(dst->rlim, src->rlim, sizeof(dst->rlim));
  // fork() keeps the parent's session and process group (resolved to
  // concrete ids, since the defaults are "own pid").
  dst->owc_sid = OwcSystemSid(src);
  dst->owc_pgid = OwcSystemPgid(src);
  // fork() preserves both cwd and the running executable identity; see
  // VfsInheritCwd / owc_cwdinfo / owc_selfexeinfo comments in
  // vfs.c/machine.h for why these can't just be process-wide globals
  // under the coop scheduler.
  VfsInheritCwd(dst, src);
  unassert(!dst->owc_selfexeinfo);
  unassert(!VfsAcquireInfo(src->owc_selfexeinfo, &dst->owc_selfexeinfo));
}

static void OwcCopyMachineForFork(struct Machine *dst, struct Machine *src,
                                  struct System *system, int pid) {
  struct Dll elem;
  pthread_t thread;
  elem = dst->elem;
  thread = dst->thread;
  memcpy(dst, src, sizeof(*dst));
  dst->system = system;
  dst->thread = thread;
  dst->tid = pid;
  dst->ctid = 0;
  dst->elem = elem;
  memset(&dst->path, 0, sizeof(dst->path));
  memset(&dst->freelist, 0, sizeof(dst->freelist));
  memset(&dst->pagelocks, 0, sizeof(dst->pagelocks));
  ResetInstructionCache(dst);
  ResetTlb(dst);
  dst->xedd = 0;
  atomic_store_explicit(&dst->attention, false, memory_order_relaxed);
  atomic_store_explicit(&dst->killed, false, memory_order_relaxed);
  atomic_store_explicit(&dst->invalidated, false, memory_order_relaxed);
  atomic_store_explicit(&dst->opcache->invalidated, false, memory_order_relaxed);
  dst->insyscall = false;
  dst->nofault = false;
  dst->restored = false;
  dst->selfmodifying = false;
  dst->reserving = false;
  dst->sysdepth = 0;
  dst->sigdepth = 0;
  dst->interrupted = false;
  dst->trapno = 0;
  dst->segvcode = 0;
  dst->stashaddr = 0;
  dst->signals = 0;
  dst->owc_jit_bypass_once = 0;
#ifdef OWC_WASM
  memset(dst->owc_signal_head, 0, sizeof(dst->owc_signal_head));
  memset(dst->owc_signal_tail, 0, sizeof(dst->owc_signal_tail));
  // The whole-Machine memcpy above copied the PARENT's direct-map mirrors;
  // the fork child's System has its own (Phase 1: paged) state. Stale
  // nonzero mirrors would let v4 JIT blocks reached via cross-System block
  // chaining translate the child's accesses through the PARENT's partition.
  dst->dm_base = system->dm_base;
  dst->dm_flags = system->dm_flags;
  dst->dm_ceil = system->dm_ceil;
  // The child System's own dm_generation (0 if freshly allocated and
  // paged; whatever OwcDmMaybeClaim's claim-bump left it at if the child
  // claimed a direct partition just above in OwcForkMachine) — NEVER the
  // parent's. A region compiled against the parent's generation can never
  // silently observe the child's memory: paged children fail the existing
  // `dm_flags != 0` guard term, and direct children have a distinct
  // (post-claim-bump) generation from the parent.
  dst->dm_generation = system->dm_generation;
#endif
  dst->oplen = 0;
  memset(&dst->smcqueue, 0, sizeof(dst->smcqueue));
  dst->owc_spawn_probe_pending = false;
  dst->owc_spawn_probe_active = false;
  dst->owc_spawn_probe_pid = 0;
  dst->owc_spawn_probe_flags = 0;
  dst->owc_spawn_probe_stack = 0;
  dst->owc_spawn_probe_ptid = 0;
  dst->owc_spawn_probe_ctid = 0;
}

static struct Machine *OwcForkMachine(struct Machine *m, int pid) {
  struct System *child_system;
  struct Machine *child;
  if (!(child_system = NewSystem(m->system->mode))) return 0;
  OwcCopySystemProcessState(child_system, m->system, pid);
  // A fork child deliberately starts paged, even when its parent owns a
  // direct-map partition. Reserving another whole direct window here makes
  // transient fork/daemonization chains consume window_size per generation
  // (384 MiB by default) before any child has exec'd. Real applications such
  // as foot use the conventional double-fork pattern; underneath a compositor
  // that peak exhausted wasm32's 2 GiB memory before the grandchild could
  // exec. OwcCloneMemoryLeaf already has a fully-paged fallback which copies
  // only committed parent pages. An exec'd child gets a fresh opportunity to
  // claim a direct partition in LoadProgram, while a child that only performs
  // post-fork bookkeeping remains correctly paged for its short lifetime.
  if (OwcCloneAddressSpace(child_system, m->system) == -1 ||
      OwcCloneFdTable(child_system, m->system) == -1) {
    FreeSystem(child_system);
    return 0;
  }
  if (!(child = NewMachine(child_system, 0))) {
    FreeSystem(child_system);
    return 0;
  }
  OwcCopyMachineForFork(child, m, child_system, pid);
  return child;
}

int OwcSpawnProbeClose(struct Machine *m, int fildes) {
  struct OwcSpawnProbe *p = g_owc_spawn_probe;
  if (!OwcSpawnProbeIsActive(m)) return enosys();
  if (!OwcProbeFindFd(p, fildes)) return ebadf();
  OwcProbeRemoveFd(p, fildes);
  return 0;
}

int OwcSpawnProbeCloseRange(struct Machine *m, u32 first, u32 last, u32 flags) {
  struct OwcProbeFd *fd, *next;
  struct OwcSpawnProbe *p = g_owc_spawn_probe;
  if (!OwcSpawnProbeIsActive(m)) return enosys();
  if ((flags & ~CLOSE_RANGE_CLOEXEC_LINUX) || first > last) return einval();
  for (fd = p->fds; fd; fd = next) {
    next = fd->next;
    if (first <= (u32)fd->guest && (u32)fd->guest <= last) {
      if (flags & CLOSE_RANGE_CLOEXEC_LINUX) {
        fd->oflags |= O_CLOEXEC;
      } else {
        OwcProbeRemoveFd(p, fd->guest);
      }
    }
  }
  return 0;
}

static int OwcProbeFindFreeFd(struct Machine *m, int minfildes) {
  int fildes, lim;
  if (minfildes < 0) return einval();
  if (minfildes >= (lim = GetFileDescriptorLimit(m->system))) return emfile();
  for (fildes = minfildes; fildes < lim; ++fildes) {
    if (!OwcProbeFindFd(g_owc_spawn_probe, fildes)) return fildes;
  }
  return emfile();
}

static int OwcSpawnProbeDup(struct Machine *m, int fildes, int minfildes,
                            bool exact, int exactfildes, bool cloexec) {
  int oflags, newfildes;
  struct OwcProbeFd *fd;
  struct OwcSpawnProbe *p = g_owc_spawn_probe;
  if (!OwcSpawnProbeIsActive(m)) return enosys();
  if (!(fd = OwcProbeFindFd(p, fildes))) return ebadf();
  if (exact) {
    if (exactfildes < 0 || exactfildes >= GetFileDescriptorLimit(m->system)) {
      return ebadf();
    }
    if (fildes == exactfildes) return exactfildes;
    newfildes = exactfildes;
  } else if ((newfildes = OwcProbeFindFreeFd(m, minfildes)) == -1) {
    return -1;
  }
  oflags = fd->oflags & ~O_CLOEXEC;
  if (cloexec) oflags |= O_CLOEXEC;
  return OwcProbeSetFd(p, newfildes, fd->host, oflags);
}

static int OwcSpawnProbeFcntl(struct Machine *m, int fildes, int cmd, i64 arg) {
  int fl;
  struct OwcProbeFd *fd;
  if (!OwcSpawnProbeIsActive(m)) return enosys();
  if (cmd == F_DUPFD_LINUX) {
    return OwcSpawnProbeDup(m, fildes, arg, false, 0, false);
  } else if (cmd == F_DUPFD_CLOEXEC_LINUX) {
    return OwcSpawnProbeDup(m, fildes, arg, false, 0, true);
  }
  if (!(fd = OwcProbeFindFd(g_owc_spawn_probe, fildes))) return ebadf();
  if (cmd == F_GETFD_LINUX) {
    return (fd->oflags & O_CLOEXEC) ? FD_CLOEXEC_LINUX : 0;
  } else if (cmd == F_GETFL_LINUX) {
    return UnXlatOpenFlags(fd->oflags);
  } else if (cmd == F_SETFD_LINUX) {
    if (arg & ~FD_CLOEXEC_LINUX) return einval();
    fd->oflags &= ~O_CLOEXEC;
    if (arg) fd->oflags |= O_CLOEXEC;
    return 0;
  } else if (cmd == F_SETFL_LINUX) {
    fl = XlatOpenFlags(arg & (O_APPEND_LINUX | O_ASYNC_LINUX |
                              O_DIRECT_LINUX | O_NOATIME_LINUX |
                              O_NDELAY_LINUX));
    if (fl == -1) return -1;
    fd->oflags &= ~SETFL_FLAGS;
    fd->oflags |= fl;
    return 0;
  } else {
    return enosys();
  }
}

static int OwcSpawnProbeChdir(struct Machine *m, const char *path) {
  char oldcwd[VFS_PATH_MAX];
  struct OwcSpawnProbe *p = g_owc_spawn_probe;
  if (!OwcSpawnProbeIsActive(m)) return enosys();
  if (!path) return -1;
  if (!VfsGetcwd(oldcwd, sizeof(oldcwd))) return -1;
  if (VfsChdir(p->cwd) == -1) return -1;
  if (VfsChdir(path) == -1) {
    int err = errno;
    unassert(VfsChdir(oldcwd) != -1);
    errno = err;
    return -1;
  }
  if (!VfsGetcwd(p->cwd, sizeof(p->cwd))) {
    int err = errno;
    unassert(VfsChdir(oldcwd) != -1);
    errno = err;
    return -1;
  }
  unassert(VfsChdir(oldcwd) != -1);
  return 0;
}

static int OwcSpawnProbeAbsPath(const char *cwd, const char *prog, char *buf,
                                size_t size) {
  int n;
  if (!prog || !*prog) return enoent();
  if (prog[0] == '/') {
    n = snprintf(buf, size, "%s", prog);
  } else if (!strcmp(cwd, "/")) {
    n = snprintf(buf, size, "/%s", prog);
  } else {
    n = snprintf(buf, size, "%s/%s", cwd, prog);
  }
  if (n < 0 || (size_t)n >= size) return enametoolong();
  return 0;
}

static void OwcSpawnProbeWriteFd(struct OwcSpawnProbe *p, int guestfd,
                                 const char *data, size_t len) {
  ssize_t rc;
  size_t n;
  struct OwcProbeFd *fd;
  if (!len || !(fd = OwcProbeFindFd(p, guestfd)) ||
      (fd->oflags & O_CLOEXEC)) {
    return;
  }
  while (len) {
    n = MIN(len, (size_t)SSIZE_MAX);
    rc = VfsWrite(fd->host, data, n);
    if (rc <= 0) break;
    data += rc;
    len -= rc;
  }
}

static void OwcSpawnProbeWriteCaptured(struct OwcSpawnProbe *p,
                                       const struct OwcSpawnResult *r) {
  OwcSpawnProbeWriteFd(p, 1, r->stdout_data, r->stdout_len);
  OwcSpawnProbeWriteFd(p, 2, r->stderr_data, r->stderr_len);
}

static void OwcSpawnProbeExecve(struct Machine *m, char *prog, char **argv,
                                char **envp) {
  int err = 0;
  char *spawn_prog;
  char **spawn_argv;
  char oldcwd[VFS_PATH_MAX];
  char cmd[VFS_PATH_MAX];
  bool changed = false;
  struct OwcSpawnResult result;
  struct OwcSpawnProbe *p = g_owc_spawn_probe;
  unassert(OwcSpawnProbeIsActive(m));
  spawn_prog = prog;
  spawn_argv = argv;
  memset(&result, 0, sizeof(result));
  if (!VfsGetcwd(oldcwd, sizeof(oldcwd))) {
    err = errno;
  } else if (strcmp(oldcwd, p->cwd)) {
    if (VfsChdir(p->cwd) == -1) {
      err = errno;
    } else {
      changed = true;
    }
  }
  if (!err && !CanEmulateExecutable(m, &spawn_prog, &spawn_argv)) {
    err = errno ? errno : ENOEXEC;
  }
  if (!err && OwcSpawnProbeAbsPath(p->cwd, spawn_prog, cmd, sizeof(cmd)) ==
                  -1) {
    err = errno;
  }
  if (!err && OwcSpawnSync(cmd, spawn_argv, envp, p->cwd, &result) == -1) {
    err = errno;
  }
  if (!err) {
    p->exit_code = result.exit_code;
    OwcSpawnProbeWriteCaptured(p, &result);
  }
  OwcSpawnResultFree(&result);
  if (changed) {
    int err2 = errno;
    unassert(VfsChdir(oldcwd) != -1);
    errno = err2;
  }
  p->spawn_errno = err;
  siglongjmp(m->onhalt, kOwcSpawnProbeExec);
}

static void OwcSpawnProbeUnsupported(struct Machine *m, u64 sysno) {
  if (OwcSpawnProbeIsActive(m)) {
    char msg[80];
    snprintf(msg, sizeof(msg), "owc child unsupported syscall %#" PRIx64 "\n",
             sysno);
    WriteErrorString(msg);
    g_owc_spawn_probe->unsupported_sysno = sysno;
    siglongjmp(m->onhalt, kOwcSpawnProbeUnsupported);
  }
}

static void OwcSpawnProbeExit(struct Machine *m, int rc) {
  if (OwcSpawnProbeIsActive(m)) {
    g_owc_spawn_probe->exit_code = rc & 255;
    siglongjmp(m->onhalt, kOwcSpawnProbeUnsupported);
  }
}

static int OwcAddSpawnChild(int pid, i32 status) {
  struct OwcSpawnChild *child;
  if (!(child = (struct OwcSpawnChild *)calloc(1, sizeof(*child)))) {
    return enomem();
  }
  child->pid = pid;
  child->status = status;
  child->next = g_owc_spawn_children;
  g_owc_spawn_children = child;
  return 0;
}

static bool OwcWaitSpawnChild(int pid, int options, int *out_pid,
                              i32 *out_status, struct rusage *ru) {
  bool match;
  struct OwcSpawnChild **pp, *child;
  (void)options;
  for (pp = &g_owc_spawn_children; (child = *pp); pp = &child->next) {
    match = pid == -1 || pid == 0 || pid == child->pid || pid < -1;
    if (match) {
      *pp = child->next;
      *out_pid = child->pid;
      *out_status = child->status;
      if (ru) memset(ru, 0, sizeof(*ru));
      free(child);
      return true;
    }
  }
  return false;
}

static bool OwcCloneFlagsCanSpawn(u64 flags) {
  u64 body, signal, supported;
  signal = flags & 255;
  if (signal && signal != SIGCHLD_LINUX) return false;
  body = flags & ~255;
  if (body & CLONE_THREAD_LINUX) return false;
  if ((body & CLONE_VM_LINUX) && !(body & CLONE_VFORK_LINUX)) return false;
  supported = CLONE_VM_LINUX | CLONE_VFORK_LINUX |
              CLONE_PARENT_SETTID_LINUX | CLONE_CHILD_SETTID_LINUX |
              CLONE_CHILD_CLEARTID_LINUX;
  return !(body & ~supported);
}

static int OwcRequestSpawnProbe(struct Machine *m, u64 flags, u64 stack,
                                u64 ptid, u64 ctid) {
  int pid;
  _Atomic(int) *ptid_ptr;
  _Atomic(int) *ctid_ptr;
  if (m->owc_spawn_probe_pending || m->owc_spawn_probe_active) return eagain();
  if (flags && !OwcCloneFlagsCanSpawn(flags)) return enosys();
  if ((flags & CLONE_CHILD_SETTID_LINUX) &&
      ((ctid & (sizeof(int) - 1)) ||
       !IsValidMemory(m, ctid, 4, PROT_READ | PROT_WRITE) ||
       !(ctid_ptr = (_Atomic(int) *)LookupAddress(m, ctid)))) {
    return efault();
  }
  pid = g_owc_next_spawn_pid++;
  if ((flags & CLONE_PARENT_SETTID_LINUX)) {
    if ((ptid & (sizeof(int) - 1)) ||
        !IsValidMemory(m, ptid, 4, PROT_READ | PROT_WRITE) ||
        !(ptid_ptr = (_Atomic(int) *)LookupAddress(m, ptid))) {
      return efault();
    }
    atomic_store_explicit(ptid_ptr, Little32(pid), memory_order_release);
  }
  m->owc_spawn_probe_pending = true;
  m->owc_spawn_probe_pid = pid;
  m->owc_spawn_probe_flags = flags;
  m->owc_spawn_probe_stack = stack;
  m->owc_spawn_probe_ptid = ptid;
  m->owc_spawn_probe_ctid = ctid;
  return pid;
}

static int OwcRealFork(struct Machine *m, u64 flags, u64 stack, u64 ptid,
                       u64 ctid) {
  int pid;
  u64 body, signal, supported;
  _Atomic(int) *ptid_ptr = 0;
  _Atomic(int) *ctid_ptr = 0;
  struct Machine *child;
  signal = flags & 255;
  if (signal && signal != SIGCHLD_LINUX) return enosys();
  body = flags & ~255;
  supported = CLONE_PARENT_SETTID_LINUX | CLONE_CHILD_SETTID_LINUX |
              CLONE_CHILD_CLEARTID_LINUX;
  if (body & ~supported) return enosys();
  if ((flags & CLONE_PARENT_SETTID_LINUX) &&
      ((ptid & (sizeof(int) - 1)) ||
       !IsValidMemory(m, ptid, 4, PROT_READ | PROT_WRITE) ||
       !(ptid_ptr = (_Atomic(int) *)LookupAddress(m, ptid)))) {
    return efault();
  }
  if ((flags & CLONE_CHILD_SETTID_LINUX) &&
      ((ctid & (sizeof(int) - 1)))) {
    return efault();
  }
  pid = g_owc_next_spawn_pid++;
  if (!(child = OwcForkMachine(m, pid))) {
    OWC_DBG("OwcRealFork: OwcForkMachine failed (address space / fd table clone)\n");
    return eagain();
  }
  if (stack) Put64(child->sp, stack);
  if (flags & CLONE_CHILD_CLEARTID_LINUX) child->ctid = ctid;
  if (flags & CLONE_CHILD_SETTID_LINUX) {
    if (!IsValidMemory(child, ctid, 4, PROT_READ | PROT_WRITE) ||
        !(ctid_ptr = (_Atomic(int) *)LookupAddress(child, ctid))) {
      FreeMachine(child);
      return efault();
    }
    atomic_store_explicit(ctid_ptr, Little32(pid), memory_order_release);
  }
  if (OwcSchedSetPpid(child->system, m->system->pid) == -1) {
    FreeMachine(child);
    OWC_DBG("OwcRealFork: OwcSchedSetPpid failed\n");
    return eagain();
  }
  Put64(child->ax, 0);
  if (OwcSchedAddMachine(child) == -1) {
    OwcSchedForgetSystem(child->system);
    FreeMachine(child);
    OWC_DBG("OwcRealFork: OwcSchedAddMachine failed (sched inactive?)\n");
    return eagain();
  }
  if (flags & CLONE_PARENT_SETTID_LINUX) {
    atomic_store_explicit(ptid_ptr, Little32(pid), memory_order_release);
  }
  return pid;
}

static bool OwcSpawnProbeAllowedSyscall(u64 sysno) {
  switch (sysno) {
    case 0x003:  // close
    case 0x00D:  // rt_sigaction
    case 0x00E:  // rt_sigprocmask
    case 0x020:  // dup
    case 0x021:  // dup2
    case 0x027:  // getpid
    case 0x03B:  // execve
    case 0x03C:  // exit
    case 0x048:  // fcntl
    case 0x050:  // chdir
    case 0x051:  // fchdir
    case 0x06D:  // setpgid
    case 0x070:  // setsid
    case 0x0DA:  // set_tid_address
    case 0x0BA:  // gettid
    case 0x0E7:  // exit_group
    case 0x124:  // dup3
    case 0x1B4:  // close_range
      return true;
    default:
      return false;
  }
}

static void OwcRunSpawnProbe(struct Machine *m) {
  int rc;
  int pid;
  u64 stack;
  u64 flags;
  u64 ctid;
  _Atomic(int) *ctid_ptr;
  struct Machine parent;
  struct OwcSpawnProbe probe;
  struct OwcMemSnapshot memsnap;
  if (!m->owc_spawn_probe_pending) return;
  pid = m->owc_spawn_probe_pid;
  flags = m->owc_spawn_probe_flags;
  stack = m->owc_spawn_probe_stack;
  ctid = m->owc_spawn_probe_ctid;
  m->owc_spawn_probe_pending = false;
  parent = *m;
  memset(&probe, 0, sizeof(probe));
  probe.machine = m;
  probe.pid = pid;
  if (!VfsGetcwd(probe.cwd, sizeof(probe.cwd))) {
    strcpy(probe.cwd, "/");
  }
  if (OwcSnapshotMemory(m, &memsnap) == -1) {
    *m = parent;
    Put64(m->ax, -ENOMEM);
    return;
  }
  if (OwcProbeInitFds(&probe, m) == -1) {
    OwcProbeFreeFds(&probe);
    OwcFreeMemSnapshot(&memsnap);
    *m = parent;
    Put64(m->ax, -ENOMEM);
    return;
  }
  g_owc_spawn_probe = &probe;
  m->owc_spawn_probe_active = true;
  if ((flags & CLONE_CHILD_SETTID_LINUX) &&
      (ctid_ptr = (_Atomic(int) *)LookupAddress(m, ctid))) {
    atomic_store_explicit(ctid_ptr, Little32(pid), memory_order_release);
  }
  Put64(m->ax, 0);
  if (stack) Put64(m->sp, stack);
  if (!(rc = sigsetjmp(m->onhalt, 1))) {
    m->canhalt = true;
    Actor(m);
  }
  m->sysdepth = 0;
  m->sigdepth = 0;
  m->canhalt = false;
  m->nofault = false;
  m->insyscall = false;
  CollectPageLocks(m);
  CollectGarbage(m, 0);
  if (IsMakingPath(m)) AbandonPath(m);
  OwcRestoreMemory(m, &memsnap);
  g_owc_spawn_probe = 0;
  OwcProbeFreeFds(&probe);
  OwcFreeMemSnapshot(&memsnap);
  *m = parent;
  g_machine = m;
  if (rc == kOwcSpawnProbeExec && !probe.spawn_errno) {
    if (OwcAddSpawnChild(pid, (probe.exit_code & 255) << 8) == -1) {
      Put64(m->ax, -ENOMEM);
    }
  } else {
    if (rc == kOwcSpawnProbeUnsupported && probe.unsupported_sysno) {
      LOGF("unsupported child syscall before execve: %#" PRIx64,
           probe.unsupported_sysno);
    }
    Put64(m->ax, -ENOSYS);
  }
}

#endif /* OWC_WASM */

static int Fork(struct Machine *m, u64 flags, u64 stack, u64 ptid, u64 ctid) {
#ifdef OWC_WASM
  bool vfork;
  int pid;
  vfork = (flags & (CLONE_VM_LINUX | CLONE_VFORK_LINUX)) ==
          (CLONE_VM_LINUX | CLONE_VFORK_LINUX);
  if ((flags & (CLONE_VM_LINUX | CLONE_VFORK_LINUX)) ==
      (CLONE_VM_LINUX | CLONE_VFORK_LINUX)) {
    flags &= ~(CLONE_VM_LINUX | CLONE_VFORK_LINUX);
  }
  pid = OwcRealFork(m, flags, stack, ptid, ctid);
  if (pid > 0 && vfork) return OwcSchedWaitVfork(m, pid);
  return pid;
#else
  int pid, newpid = 0;
  _Atomic(int) *ctid_ptr;
  unassert(!m->path.jb);
  // NOTES ON THE LOCKING TOPOLOGY
  // exec_lock must come before sig_lock (see dup3)
  // exec_lock must come before fds.lock (see dup3)
  // exec_lock must come before fds.lock (see execve)
  // mmap_lock must come before fds.lock (see GetOflags)
  // mmap_lock must come before pagelocks_lock (see FreePage)
  if (m->threaded) {
    LOCK(&m->system->exec_lock);
    LOCK(&m->system->sig_lock);
    LOCK(&m->system->mmap_lock);
    LOCK(&m->system->pagelocks_lock);
    LOCK(&m->system->fds.lock);
    LOCK(&m->system->machines_lock);
#ifndef HAVE_PTHREAD_PROCESS_SHARED
    LOCK(&g_bus->futexes.lock);
#endif
#ifdef HAVE_JIT
    LOCK(&m->system->jit.lock);
#endif
  }
  pid = fork();
#ifdef __HAIKU__
  // haiku wipes tls after fork() in child
  // https://dev.haiku-os.org/ticket/17896
  if (!pid) g_machine = m;
#endif
  if (m->threaded) {
#ifdef HAVE_JIT
    UNLOCK(&m->system->jit.lock);
#endif
#ifndef HAVE_PTHREAD_PROCESS_SHARED
    UNLOCK(&g_bus->futexes.lock);
#endif
    UNLOCK(&m->system->machines_lock);
    UNLOCK(&m->system->fds.lock);
    UNLOCK(&m->system->pagelocks_lock);
    UNLOCK(&m->system->mmap_lock);
    UNLOCK(&m->system->sig_lock);
    UNLOCK(&m->system->exec_lock);
  }
  if (!pid) {
    newpid = getpid();
    if (stack) {
      Put64(m->sp, stack);
    }
#ifndef HAVE_PTHREAD_PROCESS_SHARED
    InitBus();
#endif
    THR_LOGF("pid=%d tid=%d SysFork -> pid=%d tid=%d",  //
             m->system->pid, m->tid, newpid, newpid);
    m->tid = m->system->pid = newpid;
    m->system->isfork = true;
    RemoveOtherThreads(m->system);
#ifdef __CYGWIN__
    // Cygwin doesn't seem to properly set the PROT_EXEC
    // protection for JIT blocks after forking.
    FixJitProtection(&m->system->jit);
#endif
    if ((flags & (CLONE_CHILD_SETTID_LINUX | CLONE_CHILD_CLEARTID_LINUX)) &&
        !(ctid & (sizeof(i32) - 1)) &&
        (ctid_ptr = (_Atomic(i32) *)LookupAddress(m, ctid))) {
      if (flags & CLONE_CHILD_SETTID_LINUX) {
        atomic_store_explicit(ctid_ptr, Little32(newpid), memory_order_release);
      }
      if (flags & CLONE_CHILD_CLEARTID_LINUX) {
        m->ctid = ctid;
      }
    }
  }
  return pid;
#endif
}

static int SysFork(struct Machine *m) {
  return Fork(m, 0, 0, 0, 0);
}

static int SysVfork(struct Machine *m) {
  return Fork(m, CLONE_VM_LINUX | CLONE_VFORK_LINUX | SIGCHLD_LINUX, 0, 0, 0);
}

static void *OnSpawn(void *arg) {
  int rc;
  struct Machine *m = (struct Machine *)arg;
  THR_LOGF("pid=%d tid=%d OnSpawn", m->system->pid, m->tid);
  m->thread = pthread_self();
  if (!(rc = sigsetjmp(m->onhalt, 1))) {
    m->canhalt = true;
    unassert(!pthread_sigmask(SIG_SETMASK, &m->spawn_sigmask, 0));
  } else if (rc == kMachineFatalSystemSignal) {
    HandleFatalSystemSignal(m, &g_siginfo);
  }
  Blink(m);
}

#ifdef OWC_COOP_SCHED
static int SysSpawnCoop(struct Machine *m, u64 flags, u64 stack, u64 ptid,
                        u64 ctid, u64 tls, u64 func) {
  int tid;
  int ignored;
  unsigned supported;
  unsigned mandatory;
  _Atomic(int) *ptid_ptr = 0;
  _Atomic(int) *ctid_ptr = 0;
  struct Machine *m2 = 0;
  (void)func;
  THR_LOGF("pid=%d tid=%d SysSpawnCoop", m->system->pid, m->tid);
  if (!OwcSchedIsActive()) return enosys();
  if ((flags & 255) != 0 && (flags & 255) != SIGCHLD_LINUX) {
    LOGF("unsupported clone() signal: %" PRId64, flags & 255);
    return enosys();
  }
  flags &= ~255;
  supported = CLONE_THREAD_LINUX | CLONE_VM_LINUX | CLONE_FS_LINUX |
              CLONE_FILES_LINUX | CLONE_SIGHAND_LINUX | CLONE_SETTLS_LINUX |
              CLONE_PARENT_SETTID_LINUX | CLONE_CHILD_CLEARTID_LINUX |
              CLONE_CHILD_SETTID_LINUX | CLONE_SYSVSEM_LINUX;
  mandatory = CLONE_THREAD_LINUX | CLONE_VM_LINUX | CLONE_FS_LINUX |
              CLONE_FILES_LINUX | CLONE_SIGHAND_LINUX;
  ignored = CLONE_DETACHED_LINUX | CLONE_IO_LINUX;
  flags &= ~ignored;
  if (flags & ~supported) {
    LOGF("unsupported clone() flags: %#" PRIx64, flags & ~supported);
    return enosys();
  }
  if ((flags & mandatory) != mandatory) {
    LOGF("missing mandatory clone() thread flags: %#" PRIx64
         " out of %#" PRIx64,
         (flags & mandatory) ^ mandatory, flags);
    return enosys();
  }
  if (((flags & CLONE_PARENT_SETTID_LINUX) &&
       ((ptid & (sizeof(int) - 1)) ||
        !IsValidMemory(m, ptid, 4, PROT_READ | PROT_WRITE) ||
        !(ptid_ptr = (_Atomic(int) *)LookupAddress(m, ptid)))) ||
      ((flags & CLONE_CHILD_SETTID_LINUX) &&
       ((ctid & (sizeof(int) - 1)) ||
        !IsValidMemory(m, ctid, 4, PROT_READ | PROT_WRITE) ||
        !(ctid_ptr = (_Atomic(int) *)LookupAddress(m, ctid))))) {
    LOGF("bad clone() ptid / ctid pointers: %#" PRIx64, flags);
    return efault();
  }
  m->threaded = true;
#ifdef HAVE_JIT
  m->system->jit.threaded = true;
#endif
  if (!(m2 = NewMachine(m->system, m))) {
    return eagain();
  }
  tid = m2->tid;
  if (flags & CLONE_SETTLS_LINUX) {
    m2->fs.base = tls;
  }
  if (flags & CLONE_CHILD_CLEARTID_LINUX) {
    m2->ctid = ctid;
  }
  if (flags & CLONE_CHILD_SETTID_LINUX) {
    atomic_store_explicit(ctid_ptr, Little32(tid), memory_order_release);
  }
  Put64(m2->ax, 0);
  Put64(m2->sp, stack);
  if (OwcSchedAddMachine(m2) == -1) {
    FreeMachine(m2);
    return eagain();
  }
  if (flags & CLONE_PARENT_SETTID_LINUX) {
    atomic_store_explicit(ptid_ptr, Little32(tid), memory_order_release);
  }
  return tid;
}
#endif

#ifdef HAVE_THREADS
static int SysSpawn(struct Machine *m, u64 flags, u64 stack, u64 ptid, u64 ctid,
                    u64 tls, u64 func) {
  int tid;
  int err;
  int ignored;
  pthread_t thread;
  unsigned supported;
  unsigned mandatory;
  sigset_t ss, oldss;
  pthread_attr_t attr;
  _Atomic(int) *ptid_ptr;
  _Atomic(int) *ctid_ptr;
  struct Machine *m2 = 0;
  THR_LOGF("pid=%d tid=%d SysSpawn", m->system->pid, m->tid);
  if ((flags & 255) != 0 && (flags & 255) != SIGCHLD_LINUX) {
    LOGF("unsupported clone() signal: %" PRId64, flags & 255);
    return einval();
  }
  flags &= ~255;
  supported = CLONE_THREAD_LINUX | CLONE_VM_LINUX | CLONE_FS_LINUX |
              CLONE_FILES_LINUX | CLONE_SIGHAND_LINUX | CLONE_SETTLS_LINUX |
              CLONE_PARENT_SETTID_LINUX | CLONE_CHILD_CLEARTID_LINUX |
              CLONE_CHILD_SETTID_LINUX | CLONE_SYSVSEM_LINUX;
  mandatory = CLONE_THREAD_LINUX | CLONE_VM_LINUX | CLONE_FS_LINUX |
              CLONE_FILES_LINUX | CLONE_SIGHAND_LINUX;
  ignored = CLONE_DETACHED_LINUX | CLONE_IO_LINUX;
  flags &= ~ignored;
  if (flags & ~supported) {
    LOGF("unsupported clone() flags: %#" PRIx64, flags & ~supported);
    return einval();
  }
  if ((flags & mandatory) != mandatory) {
    LOGF("missing mandatory clone() thread flags: %#" PRIx64
         " out of %#" PRIx64,
         (flags & mandatory) ^ mandatory, flags);
    return einval();
  }
  if (((flags & CLONE_PARENT_SETTID_LINUX) &&
       ((ptid & (sizeof(int) - 1)) ||
        !IsValidMemory(m, ptid, 4, PROT_READ | PROT_WRITE) ||
        !(ptid_ptr = (_Atomic(int) *)LookupAddress(m, ptid)))) ||
      ((flags & CLONE_CHILD_SETTID_LINUX) &&
       ((ctid & (sizeof(int) - 1)) ||
        !IsValidMemory(m, ctid, 4, PROT_READ | PROT_WRITE) ||
        !(ctid_ptr = (_Atomic(int) *)LookupAddress(m, ctid))))) {
    LOGF("bad clone() ptid / ctid pointers: %#" PRIx64, flags);
    return efault();
  }
  m->threaded = true;
  m->system->jit.threaded = true;
  if (!(m2 = NewMachine(m->system, m))) {
    return eagain();
  }
  sigfillset(&ss);
  unassert(!pthread_sigmask(SIG_SETMASK, &ss, &oldss));
  tid = m2->tid;
  if (flags & CLONE_SETTLS_LINUX) {
    m2->fs.base = tls;
  }
  if (flags & CLONE_CHILD_CLEARTID_LINUX) {
    m2->ctid = ctid;
  }
  if (flags & CLONE_CHILD_SETTID_LINUX) {
    atomic_store_explicit(ctid_ptr, Little32(tid), memory_order_release);
  }
  Put64(m2->ax, 0);
  Put64(m2->sp, stack);
  m2->spawn_sigmask = oldss;
  unassert(!pthread_attr_init(&attr));
  unassert(!pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED));
  err = pthread_create(&thread, &attr, OnSpawn, m2);
  unassert(!pthread_attr_destroy(&attr));
  if (err) {
    FreeMachine(m2);
    unassert(!pthread_sigmask(SIG_SETMASK, &oldss, 0));
    return eagain();
  }
  if (flags & CLONE_PARENT_SETTID_LINUX) {
    atomic_store_explicit(ptid_ptr, Little32(tid), memory_order_release);
  }
  unassert(!pthread_sigmask(SIG_SETMASK, &oldss, 0));
  return tid;
}
#endif

static bool IsForkOrVfork(u64 flags) {
  u64 supported = CLONE_CHILD_SETTID_LINUX | CLONE_CHILD_CLEARTID_LINUX;
  return (flags & ~supported) == SIGCHLD_LINUX ||
         (flags & ~supported) ==
             (CLONE_VM_LINUX | CLONE_VFORK_LINUX | SIGCHLD_LINUX);
}

static int SysClone(struct Machine *m, u64 flags, u64 stack, u64 ptid, u64 ctid,
                    u64 tls, u64 func) {
#ifdef OWC_WASM
  OWC_DBG("clone(flags=%#llx stack=%#llx ptid=%#llx ctid=%#llx tls=%#llx) pid=%d tid=%d\n",
          (unsigned long long)flags, (unsigned long long)stack,
          (unsigned long long)ptid, (unsigned long long)ctid,
          (unsigned long long)tls, m->system->pid, m->tid);
  if (!(flags & CLONE_THREAD_LINUX)) {
    int rc = Fork(m, flags, stack, ptid, ctid);
    OWC_DBG("clone() -> %d errno=%d\n", rc, rc == -1 ? errno : 0);
    return rc;
  }
#endif
  if (IsForkOrVfork(flags)) {
#ifdef HAVE_FORK
    return Fork(m, flags, stack, ptid, ctid);
#else
    LOGF("forking support disabled");
    return enosys();
#endif
  }
#ifdef HAVE_THREADS
  return SysSpawn(m, flags, stack, ptid, ctid, tls, func);
#elif defined(OWC_COOP_SCHED)
  return SysSpawnCoop(m, flags, stack, ptid, ctid, tls, func);
#else
  LOGF("threading support disabled");
  return enosys();
#endif
}

static int SysClone3(struct Machine *m, i64 argsaddr, u64 size) {
  u8 args[88];
  u64 flags, stack, stack_size, ptid, ctid, tls, exit_signal;
  if (size < 64) return einval();
  memset(args, 0, sizeof(args));
  size = MIN(size, sizeof(args));
  if (CopyFromUserRead(m, args, argsaddr, size) == -1) return -1;
  flags = Read64(args + 0);
  ptid = Read64(args + 24);
  ctid = Read64(args + 16);
  exit_signal = Read64(args + 32);
  stack = Read64(args + 40);
  stack_size = Read64(args + 48);
  tls = Read64(args + 56);
  if (exit_signal > 255) return einval();
  flags |= exit_signal;
  if (stack_size) stack += stack_size;
  return SysClone(m, flags, stack, ptid, ctid, tls, 0);
}

static struct Futex *NewFutex(i64 addr) {
  struct Dll *e;
  struct Futex *f;
  if (!(e = dll_first(g_bus->futexes.free))) {
    LOG_ONCE(LOGF("ran out of futexes"));
    enomem();
    return 0;
  }
  dll_remove(&g_bus->futexes.free, e);
  f = FUTEX_CONTAINER(e);
  f->waiters = 1;
  f->addr = addr;
  return f;
}

static void FreeFutex(struct Futex *f) {
  dll_make_first(&g_bus->futexes.free, &f->elem);
}

static int LoadTimespec(struct Machine *m, i64 addr, struct timespec *ts,
                        u64 mask, u64 need) {
  const struct timespec_linux *gt;
  if ((gt = (const struct timespec_linux *)Schlep(m, addr, sizeof(*gt), mask,
                                                  need))) {
    ts->tv_sec = Read64(gt->sec);
    ts->tv_nsec = Read64(gt->nsec);
    if (0 <= ts->tv_sec && (0 <= ts->tv_nsec && ts->tv_nsec < 1000000000)) {
      return 0;
    } else {
      return einval();
    }
  } else {
    return -1;
  }
}

static int LoadTimespecR(struct Machine *m, i64 addr, struct timespec *ts) {
  return LoadTimespec(m, addr, ts, PAGE_U, PAGE_U);
}

static int LoadTimespecRW(struct Machine *m, i64 addr, struct timespec *ts) {
  return LoadTimespec(m, addr, ts, PAGE_U | PAGE_RW, PAGE_U | PAGE_RW);
}

#ifdef OWC_COOP_SCHED
static int SysFutexWaitCoop(struct Machine *m, i64 uaddr, i32 op, u32 expect,
                            i64 timeout_addr, u32 bitset) {
  int clock = CLOCK_MONOTONIC_LINUX;
  struct timespec ts, deadline, *deadlinep = 0;
  if (op == FUTEX_WAIT_LINUX) {
    if (timeout_addr) {
      if (LoadTimespecR(m, timeout_addr, &ts) == -1) return -1;
      deadline = AddTime(GetMonotonic(), ts);
      deadlinep = &deadline;
    }
  } else {
    if (!bitset) return einval();
    if (op & FUTEX_CLOCK_REALTIME_LINUX) {
      clock = CLOCK_REALTIME_LINUX;
    }
    if (timeout_addr) {
      if (LoadTimespecR(m, timeout_addr, &deadline) == -1) return -1;
      deadlinep = &deadline;
    }
  }
  return OwcSchedFutexWait(m, uaddr, expect, deadlinep, clock, bitset);
}
#endif

static int SysFutexWait(struct Machine *m,  //
                        i64 uaddr,          //
                        i32 op,             //
                        u32 expect,         //
                        i64 timeout_addr) {
  int rc;
  u8 *mem;
  struct Futex *f;
  const struct timespec_linux *gtimeout;
  struct timespec now, tick, timeout, deadline;
#ifdef OWC_COOP_SCHED
  if (OwcSchedIsActive()) {
    return SysFutexWaitCoop(m, uaddr, op, expect, timeout_addr,
                            FUTEX_BITSET_MATCH_ANY_LINUX);
  }
#endif
  now = tick = GetTime();
  if (timeout_addr) {
    if (!(gtimeout = (const struct timespec_linux *)SchlepR(
              m, timeout_addr, sizeof(*gtimeout)))) {
      return -1;
    }
    timeout.tv_sec = Read64(gtimeout->sec);
    timeout.tv_nsec = Read64(gtimeout->nsec);
    if (!(0 <= timeout.tv_nsec && timeout.tv_nsec < 1000000000)) {
      return einval();
    }
    deadline = AddTime(now, timeout);
  } else {
    deadline = GetMaxTime();
  }
  if (!(mem = LookupAddress(m, uaddr))) return -1;
  LOCK(&g_bus->futexes.lock);
  if (Load32(mem) != expect) {
    UNLOCK(&g_bus->futexes.lock);
    return eagain();
  }
  if ((f = FindFutex(m, uaddr))) {
    LOCK(&f->lock);
    ++f->waiters;
    UNLOCK(&f->lock);
  }
  if (!f) {
    if ((f = NewFutex(uaddr))) {
      dll_make_first(&g_bus->futexes.active, &f->elem);
    } else {
      UNLOCK(&g_bus->futexes.lock);
      return -1;
    }
  }
  UNLOCK(&g_bus->futexes.lock);
  THR_LOGF("pid=%d tid=%d is waiting at address %#" PRIx64, m->system->pid,
           m->tid, uaddr);
  do {
    if (m->killed) {
      rc = EAGAIN;
      break;
    }
    if (CheckInterrupt(m, true)) {
      rc = EINTR;
      break;
    }
    if (!(mem = LookupAddress(m, uaddr))) {
      rc = errno;
      break;
    }
    LOCK(&f->lock);
    if (Load32(mem) != expect) {
      rc = 0;
    } else {
      tick = AddTime(tick, FromMilliseconds(kPollingMs));
      if (CompareTime(tick, deadline) > 0) tick = deadline;
      rc = pthread_cond_timedwait(&f->cond, &f->lock, &tick);
      if (rc == ETIMEDOUT) {
        THR_LOGF("futex wait timed out");
      } else {
        THR_LOGF("futex wait returned %s", DescribeHostErrno(rc));
      }
    }
    UNLOCK(&f->lock);
  } while (rc == ETIMEDOUT && CompareTime(tick, deadline) < 0);
  LOCK(&g_bus->futexes.lock);
  LOCK(&f->lock);
  if (!--f->waiters) {
    dll_remove(&g_bus->futexes.active, &f->elem);
    UNLOCK(&f->lock);
    FreeFutex(f);
    UNLOCK(&g_bus->futexes.lock);
  } else {
    UNLOCK(&f->lock);
    UNLOCK(&g_bus->futexes.lock);
  }
  if (rc) {
    errno = rc;
    rc = -1;
  }
  return rc;
}

static int SysFutex(struct Machine *m,  //
                    i64 uaddr,          //
                    i32 op,             //
                    u32 val,            //
                    i64 timeout_addr,   //
                    i64 uaddr2,         //
                    u32 val3) {
  if (uaddr & 3) return efault();
  op &= ~FUTEX_PRIVATE_FLAG_LINUX;
  switch (op) {
    case FUTEX_WAIT_LINUX:
      return SysFutexWait(m, uaddr, op, val, timeout_addr);
    case FUTEX_WAKE_LINUX:
      return SysFutexWake(m, uaddr, val);
#ifdef OWC_COOP_SCHED
    case FUTEX_WAKE_BITSET_LINUX:
      if (!val3) return einval();
      if (OwcSchedIsActive()) return OwcSchedFutexWake(m, uaddr, val, val3);
      goto DefaultCase;
    case FUTEX_REQUEUE_LINUX:
      if (OwcSchedIsActive()) {
        return OwcSchedFutexRequeue(m, uaddr, val, (u32)timeout_addr, uaddr2,
                                    0, false);
      }
      goto DefaultCase;
    case FUTEX_CMP_REQUEUE_LINUX:
      if (OwcSchedIsActive()) {
        return OwcSchedFutexRequeue(m, uaddr, val, (u32)timeout_addr, uaddr2,
                                    val3, true);
      }
      goto DefaultCase;
#endif
    case FUTEX_WAIT_BITSET_LINUX:
    case FUTEX_WAIT_BITSET_LINUX | FUTEX_CLOCK_REALTIME_LINUX:
#ifdef OWC_COOP_SCHED
      if (OwcSchedIsActive()) {
        return SysFutexWaitCoop(m, uaddr, op, val, timeout_addr, val3);
      }
#endif
      // will be supported soon
      // avoid logging when cosmo feature checks this
      if (!m->system->iscosmo) goto DefaultCase;
      return einval();
    default:
    DefaultCase:
      LOGF("unsupported %s op %#x", "futex", op);
      return einval();
  }
}

#ifdef OWC_SYNTH_FDS

#define OWC_SYNTH_FD_MAX 1048575
#define OWC_EVENTFD_MAX  (~(u64)0 - 1)

enum OwcSyntheticFdKind {
  kOwcSyntheticEventfd = 1,
  kOwcSyntheticEpoll = 2,
  kOwcSyntheticTimerfd = 3,
  kOwcSyntheticSignalfd = 4,
  kOwcSyntheticInotify = 5,
};

struct OwcEventfd {
  int refs;
  u64 counter;
  bool semaphore;
};

struct OwcEpollEntry {
  int fd;
  int target_fildes;
  const struct FdCb *target_cb;
  struct OwcOpenFileDescription *ofd;
  u32 events;
  u64 data;
  u32 pending_events;
  u32 last_ready;
  u64 last_generation;
  bool queued;
  bool disabled;
  struct OwcEpollEntry *next;
  struct OwcEpollEntry *ready_next;
};

struct OwcEpoll {
  int refs;
  struct System *system;
  struct OwcEpollEntry *entries;
  struct OwcEpollEntry *ready_head;
  struct OwcEpollEntry **ready_tail;
  size_t ready_count;
};

struct OwcTimerfd {
  int refs;
  int clock;
  bool armed;
  u64 expirations;
  struct timespec next;
  struct timespec interval;
};

struct OwcSignalfd {
  int refs;
  struct System *system;
  u64 mask;
};

struct OwcInotifyEntry {
  char *name;
  u64 version;
  bool isdir;
  struct OwcInotifyEntry *next;
};

struct OwcInotifyWatch {
  int wd;
  u32 mask;
  char *path;
  bool exists;
  bool isdir;
  u64 version;
  struct OwcInotifyEntry *entries;
  struct OwcInotifyWatch *next;
};

struct OwcInotifyEvent {
  int wd;
  u32 mask;
  u32 cookie;
  char *name;
  size_t len;
  struct OwcInotifyEvent *next;
};

struct OwcInotify {
  int refs;
  int host;
  int next_wd;
  struct OwcInotifyWatch *watches;
  struct OwcInotifyEvent *events_head;
  struct OwcInotifyEvent **events_tail;
};

struct itimerspec_linux {
  struct timespec_linux interval;
  struct timespec_linux value;
};

struct OwcSyntheticFd {
  int key;
  int kind;
  u64 readiness_generation;
  void *object;
  struct OwcSyntheticFd *next;
};

#define OWC_TFD_CLOEXEC       O_CLOEXEC_LINUX
#define OWC_TFD_NONBLOCK      O_NDELAY_LINUX
#define OWC_SFD_CLOEXEC       O_CLOEXEC_LINUX
#define OWC_SFD_NONBLOCK      O_NDELAY_LINUX
#define OWC_IN_CLOEXEC        O_CLOEXEC_LINUX
#define OWC_IN_NONBLOCK       O_NDELAY_LINUX
#define OWC_IN_ACCESS         0x00000001u
#define OWC_IN_MODIFY         0x00000002u
#define OWC_IN_ATTRIB         0x00000004u
#define OWC_IN_CLOSE_WRITE    0x00000008u
#define OWC_IN_CLOSE_NOWRITE  0x00000010u
#define OWC_IN_OPEN           0x00000020u
#define OWC_IN_MOVED_FROM     0x00000040u
#define OWC_IN_MOVED_TO       0x00000080u
#define OWC_IN_CREATE         0x00000100u
#define OWC_IN_DELETE         0x00000200u
#define OWC_IN_DELETE_SELF    0x00000400u
#define OWC_IN_MOVE_SELF      0x00000800u
#define OWC_IN_UNMOUNT        0x00002000u
#define OWC_IN_Q_OVERFLOW     0x00004000u
#define OWC_IN_IGNORED        0x00008000u
#define OWC_IN_ONLYDIR        0x01000000u
#define OWC_IN_DONT_FOLLOW    0x02000000u
#define OWC_IN_EXCL_UNLINK    0x04000000u
#define OWC_IN_MASK_CREATE    0x10000000u
#define OWC_IN_MASK_ADD       0x20000000u
#define OWC_IN_ISDIR          0x40000000u
#define OWC_IN_ONESHOT        0x80000000u
#define OWC_IN_ALL_EVENTS     0x00000fffu
#define OWC_IN_EVENT_SIZE     16
#define OWC_SIGNALFD_INFO_SIZE 128

static int OwcSyntheticClose(int);
static ssize_t OwcEventfdReadv(int, const struct iovec *, int);
static ssize_t OwcEventfdWritev(int, const struct iovec *, int);
static int OwcEventfdPoll(struct pollfd *, nfds_t, int);
static ssize_t OwcTimerfdReadv(int, const struct iovec *, int);
static int OwcTimerfdPoll(struct pollfd *, nfds_t, int);
static ssize_t OwcSignalfdReadv(int, const struct iovec *, int);
static int OwcSignalfdPoll(struct pollfd *, nfds_t, int);
static ssize_t OwcInotifyReadv(int, const struct iovec *, int);
static int OwcInotifyPoll(struct pollfd *, nfds_t, int);
static ssize_t OwcSyntheticBadReadv(int, const struct iovec *, int);
static ssize_t OwcSyntheticBadWritev(int, const struct iovec *, int);
static int OwcEpollPoll(struct pollfd *, nfds_t, int);

static const struct FdCb kFdCbOwcEventfd = {
    .close = OwcSyntheticClose,
    .readv = OwcEventfdReadv,
    .writev = OwcEventfdWritev,
    .poll = OwcEventfdPoll,
};

static const struct FdCb kFdCbOwcEpoll = {
    .close = OwcSyntheticClose,
    .readv = OwcSyntheticBadReadv,
    .writev = OwcSyntheticBadWritev,
    .poll = OwcEpollPoll,
};

static const struct FdCb kFdCbOwcTimerfd = {
    .close = OwcSyntheticClose,
    .readv = OwcTimerfdReadv,
    .writev = OwcSyntheticBadWritev,
    .poll = OwcTimerfdPoll,
};

static const struct FdCb kFdCbOwcSignalfd = {
    .close = OwcSyntheticClose,
    .readv = OwcSignalfdReadv,
    .writev = OwcSyntheticBadWritev,
    .poll = OwcSignalfdPoll,
};

static const struct FdCb kFdCbOwcInotify = {
    .close = OwcSyntheticClose,
    .readv = OwcInotifyReadv,
    .writev = OwcSyntheticBadWritev,
    .poll = OwcInotifyPoll,
};

static struct OwcSyntheticFd *g_owc_synthetic_fds;
static int g_owc_synthetic_key = 0x40000000;

static bool OwcFdNumberUsedLocked(struct Fds *fds, int fildes) {
  struct Dll *e;
  for (e = dll_first(fds->list); e; e = dll_next(fds->list, e)) {
    if (FdGuestFd(FD_CONTAINER(e)) == fildes) return true;
  }
  return false;
}

static int OwcAllocSyntheticFdLocked(struct System *s, int min, bool high) {
  int fd, lim, top;
  if ((lim = GetFileDescriptorLimit(s)) <= 0) return emfile();
  if (min < 0) min = 0;
  if (min >= lim) return emfile();
  top = MIN(lim - 1, OWC_SYNTH_FD_MAX);
  if (high) {
    for (fd = top; fd >= min; --fd) {
      if (!OwcFdNumberUsedLocked(&s->fds, fd)) return fd;
    }
  } else {
    for (fd = min; fd <= top; ++fd) {
      if (!OwcFdNumberUsedLocked(&s->fds, fd)) return fd;
    }
  }
  return emfile();
}

static struct OwcSyntheticFd *OwcFindSyntheticFd(int key) {
  struct OwcSyntheticFd *sfd;
  for (sfd = g_owc_synthetic_fds; sfd; sfd = sfd->next) {
    if (sfd->key == key) return sfd;
  }
  return 0;
}

static u64 OwcSyntheticReadinessGeneration(int key) {
  struct OwcSyntheticFd *sfd = OwcFindSyntheticFd(key);
  return sfd ? sfd->readiness_generation : 0;
}

static void OwcSyntheticBumpReadiness(int key) {
  struct OwcSyntheticFd *sfd = OwcFindSyntheticFd(key);
  if (sfd) ++sfd->readiness_generation;
}

static bool OwcFdIsSyntheticFd(const struct Fd *fd) {
  return fd && (fd->cb == &kFdCbOwcEventfd ||
                fd->cb == &kFdCbOwcEpoll ||
                fd->cb == &kFdCbOwcTimerfd ||
                fd->cb == &kFdCbOwcSignalfd ||
                fd->cb == &kFdCbOwcInotify);
}

static bool OwcFdIsEventfdFd(const struct Fd *fd) {
  return fd && fd->cb == &kFdCbOwcEventfd;
}

static bool OwcFdIsTimerfdFd(const struct Fd *fd) {
  return fd && fd->cb == &kFdCbOwcTimerfd;
}

static bool OwcFdIsSignalfdFd(const struct Fd *fd) {
  return fd && fd->cb == &kFdCbOwcSignalfd;
}

static bool OwcFdIsInotifyFd(const struct Fd *fd) {
  return fd && fd->cb == &kFdCbOwcInotify;
}

static bool OwcFdIsSynthetic(struct Machine *m, int fildes) {
  struct Fd *fd;
  LOCK(&m->system->fds.lock);
  fd = GetFd(&m->system->fds, fildes);
  UNLOCK(&m->system->fds.lock);
  return OwcFdIsSyntheticFd(fd);
}

static int OwcSyntheticKey(struct Machine *m, int fildes) {
  int key = -1;
  struct Fd *fd;
  LOCK(&m->system->fds.lock);
  if ((fd = GetFd(&m->system->fds, fildes)) && OwcFdIsSyntheticFd(fd)) {
    key = fd->fildes;
  }
  UNLOCK(&m->system->fds.lock);
  return key;
}

static struct OwcEventfd *OwcGetEventfd(int fildes) {
  struct OwcSyntheticFd *sfd = OwcFindSyntheticFd(fildes);
  if (!sfd || sfd->kind != kOwcSyntheticEventfd) return 0;
  return (struct OwcEventfd *)sfd->object;
}

static struct OwcEpoll *OwcGetEpoll(int fildes) {
  struct OwcSyntheticFd *sfd = OwcFindSyntheticFd(fildes);
  if (!sfd || sfd->kind != kOwcSyntheticEpoll) return 0;
  return (struct OwcEpoll *)sfd->object;
}

static struct OwcTimerfd *OwcGetTimerfd(int fildes) {
  struct OwcSyntheticFd *sfd = OwcFindSyntheticFd(fildes);
  if (!sfd || sfd->kind != kOwcSyntheticTimerfd) return 0;
  return (struct OwcTimerfd *)sfd->object;
}

static struct OwcSignalfd *OwcGetSignalfd(int fildes) {
  struct OwcSyntheticFd *sfd = OwcFindSyntheticFd(fildes);
  if (!sfd || sfd->kind != kOwcSyntheticSignalfd) return 0;
  return (struct OwcSignalfd *)sfd->object;
}

static struct OwcInotify *OwcGetInotify(int fildes) {
  struct OwcSyntheticFd *sfd = OwcFindSyntheticFd(fildes);
  if (!sfd || sfd->kind != kOwcSyntheticInotify) return 0;
  return (struct OwcInotify *)sfd->object;
}

static const struct FdCb *OwcSyntheticFdCb(int kind) {
  switch (kind) {
    case kOwcSyntheticEventfd:
      return &kFdCbOwcEventfd;
    case kOwcSyntheticEpoll:
      return &kFdCbOwcEpoll;
    case kOwcSyntheticTimerfd:
      return &kFdCbOwcTimerfd;
    case kOwcSyntheticSignalfd:
      return &kFdCbOwcSignalfd;
    case kOwcSyntheticInotify:
      return &kFdCbOwcInotify;
    default:
      unassert(false);
      return 0;
  }
}

static void OwcSyntheticIncref(int kind, void *object) {
  if (kind == kOwcSyntheticEventfd) {
    ++((struct OwcEventfd *)object)->refs;
  } else if (kind == kOwcSyntheticEpoll) {
    ++((struct OwcEpoll *)object)->refs;
  } else if (kind == kOwcSyntheticTimerfd) {
    ++((struct OwcTimerfd *)object)->refs;
  } else if (kind == kOwcSyntheticSignalfd) {
    ++((struct OwcSignalfd *)object)->refs;
  } else if (kind == kOwcSyntheticInotify) {
    ++((struct OwcInotify *)object)->refs;
  }
}

static void OwcFreeEpoll(struct OwcEpoll *ep) {
  struct OwcEpollEntry *e, *next;
  for (e = ep->entries; e; e = next) {
    next = e->next;
    OwcReleaseOpenFileDescription(e->ofd);
    free(e);
  }
  free(ep);
}

static void OwcEpollUnqueue(struct OwcEpoll *ep, struct OwcEpollEntry *entry) {
  struct OwcEpollEntry **p, *e;
  for (p = &ep->ready_head; (e = *p); p = &e->ready_next) {
    if (e != entry) continue;
    *p = e->ready_next;
    e->ready_next = 0;
    e->queued = false;
    e->pending_events = 0;
    if (ep->ready_count) --ep->ready_count;
    ep->ready_tail = &ep->ready_head;
    while (*ep->ready_tail) ep->ready_tail = &(*ep->ready_tail)->ready_next;
    return;
  }
}

static void OwcFreeInotifyEntries(struct OwcInotifyEntry *e) {
  struct OwcInotifyEntry *next;
  while (e) {
    next = e->next;
    free(e->name);
    free(e);
    e = next;
  }
}

static void OwcFreeInotifyEvents(struct OwcInotifyEvent *e) {
  struct OwcInotifyEvent *next;
  while (e) {
    next = e->next;
    free(e->name);
    free(e);
    e = next;
  }
}

static void OwcFreeInotify(struct OwcInotify *ino) {
  struct OwcInotifyWatch *w, *next;
  for (w = ino->watches; w; w = next) {
    next = w->next;
    OwcFreeInotifyEntries(w->entries);
    free(w->path);
    free(w);
  }
  OwcFreeInotifyEvents(ino->events_head);
  if (ino->host >= 0) OwcImportInotifyClose(ino->host);
  free(ino);
}

static void OwcSyntheticDecref(int kind, void *object) {
  if (kind == kOwcSyntheticEventfd) {
    struct OwcEventfd *efd = (struct OwcEventfd *)object;
    if (!--efd->refs) free(efd);
  } else if (kind == kOwcSyntheticEpoll) {
    struct OwcEpoll *ep = (struct OwcEpoll *)object;
    if (!--ep->refs) OwcFreeEpoll(ep);
  } else if (kind == kOwcSyntheticTimerfd) {
    struct OwcTimerfd *tfd = (struct OwcTimerfd *)object;
    if (!--tfd->refs) free(tfd);
  } else if (kind == kOwcSyntheticSignalfd) {
    struct OwcSignalfd *sfd = (struct OwcSignalfd *)object;
    if (!--sfd->refs) free(sfd);
  } else if (kind == kOwcSyntheticInotify) {
    struct OwcInotify *ino = (struct OwcInotify *)object;
    if (!--ino->refs) OwcFreeInotify(ino);
  }
}

static int OwcSyntheticClose(int fildes) {
  struct OwcSyntheticFd **p, *sfd;
  for (p = &g_owc_synthetic_fds; (sfd = *p); p = &sfd->next) {
    if (sfd->key == fildes) {
      *p = sfd->next;
      OwcSyntheticDecref(sfd->kind, sfd->object);
      free(sfd);
      return 0;
    }
  }
  return ebadf();
}

static struct Fd *OwcAddSyntheticFdLocked(struct Machine *m, int fildes,
                                          int oflags, int kind,
                                          void *object,
                                          struct OwcSyntheticFd *sfd) {
  struct Fd *fd;
  if ((fd = AddFd(&m->system->fds, fildes, oflags))) {
    fd->cb = OwcSyntheticFdCb(kind);
    sfd->key = g_owc_synthetic_key++;
    if (g_owc_synthetic_key < 0x40000000) g_owc_synthetic_key = 0x40000000;
    fd->fildes = sfd->key;
    sfd->kind = kind;
    sfd->object = object;
    sfd->readiness_generation = 1;
    sfd->next = g_owc_synthetic_fds;
    g_owc_synthetic_fds = sfd;
  }
  return fd;
}

static int OwcInstallSyntheticFd(struct Machine *m, int oflags, int kind,
                                 void *object) {
  int fildes;
  struct OwcSyntheticFd *sfd;
  if (!(sfd = (struct OwcSyntheticFd *)calloc(1, sizeof(*sfd)))) {
    return enomem();
  }
  LOCK(&m->system->fds.lock);
  if ((fildes = OwcAllocSyntheticFdLocked(m->system, 0, true)) != -1) {
    if (!OwcAddSyntheticFdLocked(m, fildes, oflags, kind, object, sfd)) {
      fildes = enomem();
    }
  }
  UNLOCK(&m->system->fds.lock);
  if (fildes == -1) free(sfd);
  return fildes;
}

static void OwcCloseSyntheticForReplace(struct Fd *fd) {
  (void)fd;  // CloseFd releases the shared open-file-description exactly once.
}

#ifdef OWC_WASM
// installs a pty endpoint as a guest fd. the guest NUMBER comes from the
// same high range the synthetic fds use (it can't collide with VFS fds),
// but fd->fildes is overwritten with the endpoint's globally unique
// registry key so dup()/fork() sharing via ShareFd keeps working across
// Systems (see owcpty.h).
static int OwcPtyInstallFd(struct Machine *m, struct OwcPtyFd *pfd,
                           int oflags) {
  int fildes;
  struct Fd *fd;
  LOCK(&m->system->fds.lock);
  if ((fildes = OwcAllocSyntheticFdLocked(m->system, 0, true)) != -1) {
    if ((fd = AddFd(&m->system->fds, fildes, oflags))) {
      fd->cb = &kFdCbOwcPty;
      fd->fildes = pfd->key;
    } else {
      fildes = enomem();
    }
  }
  UNLOCK(&m->system->fds.lock);
  if (fildes == -1) kFdCbOwcPty.close(pfd->key);
  return fildes;
}

// intercepts open() of /dev/ptmx, /dev/pts/<n> and (when the caller's
// session has a controlling pty) /dev/tty. returns a guest fd, -1 with
// errno set, or INT_MIN when the path is not pty-related (caller falls
// through to the VFS).
int OwcPtySysOpen(struct Machine *m, const char *path, i32 goflags,
                  int sysflags) {
  int err, unit;
  char *end;
  struct OwcPty *pty;
  struct OwcPtyFd *pfd;
  if (!path || path[0] != '/') return INT_MIN;
  if (!strcmp(path, "/dev/ptmx")) {
    if (!(pfd = OwcPtyOpenMaster())) return enomem();
    return OwcPtyInstallFd(m, pfd, (sysflags & ~O_ACCMODE) | O_RDWR);
  }
  if (!strncmp(path, "/dev/pts/", 9) && path[9]) {
    unit = (int)strtol(path + 9, &end, 10);
    if (*end || unit < 0) return INT_MIN;  // not a pts node (e.g. ptmx)
    if (!(pfd = OwcPtyOpenSlave(unit, &err))) {
      switch (-err) {
        case EIO_LINUX:
          errno = EIO;
          break;
        case ENOMEM_LINUX:
          errno = ENOMEM;
          break;
        default:
          errno = ENOENT;
          break;
      }
      return -1;
    }
    goto InstallSlave;
  }
  if (!strcmp(path, "/dev/tty")) {
    // only claim /dev/tty when this session's controlling terminal is one
    // of our ptys; otherwise fall through to the host console.
    if (!(pty = OwcPtyFindSession(OwcSystemSid(m->system)))) return INT_MIN;
    if (!(pfd = OwcPtyOpenSlaveOf(pty))) return enomem();
    goto InstallSlave;
  }
  return INT_MIN;
InstallSlave:
  // Linux: opening a slave makes it the controlling tty if the opener is
  // a session leader without one and O_NOCTTY wasn't given.
  pty = pfd->pty;
  if (!(goflags & O_NOCTTY_LINUX) && pty->sid <= 0 &&
      OwcSystemSid(m->system) == m->system->pid &&
      !OwcPtyFindSession(m->system->pid)) {
    pty->sid = m->system->pid;
    if (pty->fgpgrp <= 0) pty->fgpgrp = OwcSystemPgid(m->system);
  }
  return OwcPtyInstallFd(m, pfd, sysflags);
}

// installs a drm device as a guest fd. Like OwcPtyInstallFd, the guest NUMBER
// comes from the high synthetic range; fd->fildes is overwritten with the drm
// registry key so dup()/fork() sharing via ShareFd keeps working.
static int OwcDrmInstallFd(struct Machine *m, struct OwcDrmFd *drm, int oflags) {
  int fildes;
  struct Fd *fd;
  LOCK(&m->system->fds.lock);
  if ((fildes = OwcAllocSyntheticFdLocked(m->system, 0, true)) != -1) {
    if ((fd = AddFd(&m->system->fds, fildes, oflags))) {
      fd->cb = &kFdCbOwcDrm;
      fd->fildes = drm->key;
    } else {
      fildes = enomem();
    }
  }
  UNLOCK(&m->system->fds.lock);
  return fildes;
}

// intercepts open() of /dev/dri/renderD128. Returns a guest fd, -1 with errno
// set, or INT_MIN when the path is not the render node (caller falls through
// to the VFS — e.g. /dev/dri/card0 is intentionally left to 404 naturally).
int OwcDrmSysOpen(struct Machine *m, const char *path, i32 goflags,
                  int sysflags) {
  int fildes;
  struct OwcDrmFd *drm;
  (void)goflags;
  if (!OwcDrmIsRenderPath(path)) return INT_MIN;
  if (!(drm = OwcDrmOpenDevice())) return -1;  // errno set by OwcDrmOpenDevice
  // render nodes are opened O_RDWR; force it so mmap(MAP_SHARED) is permitted.
  if ((fildes = OwcDrmInstallFd(m, drm, (sysflags & ~O_ACCMODE) | O_RDWR)) == -1) {
    kFdCbOwcDrm.close(drm->key);
  }
  return fildes;
}
#endif /* OWC_WASM */

static int OwcDupSynthetic(struct Machine *m, int fildes, int minfildes,
                           bool exact, int exactfildes, bool cloexec) {
  int newfildes, oflags;
  struct Fd *fd, *old;
  LOCK(&m->system->fds.lock);
  if (!(fd = GetFd(&m->system->fds, fildes)) || !OwcFdIsSyntheticFd(fd)) {
    UNLOCK(&m->system->fds.lock);
    return -1;
  }
  if (exact) {
    if (exactfildes >= GetFileDescriptorLimit(m->system)) {
      UNLOCK(&m->system->fds.lock);
      return ebadf();
    }
    newfildes = exactfildes;
  } else {
    newfildes = OwcAllocSyntheticFdLocked(m->system, minfildes, false);
    if (newfildes == -1) {
      UNLOCK(&m->system->fds.lock);
      return -1;
    }
  }
  if (newfildes == fildes) {
    UNLOCK(&m->system->fds.lock);
    return newfildes;
  }
  if ((old = GetFd(&m->system->fds, newfildes))) {
    dll_remove(&m->system->fds.list, &old->elem);
    CloseFd(old);
  }
  oflags = FdOflags(fd) & ~O_CLOEXEC;
  if (cloexec) oflags |= O_CLOEXEC;
  if (!ShareFd(&m->system->fds, fd, newfildes, oflags)) {
    newfildes = enomem();
  }
  UNLOCK(&m->system->fds.lock);
  return newfildes;
}

static ssize_t OwcSyntheticBadReadv(int fildes, const struct iovec *iov,
                                    int iovcnt) {
  (void)fildes;
  (void)iov;
  (void)iovcnt;
  return einval();
}

static ssize_t OwcSyntheticBadWritev(int fildes, const struct iovec *iov,
                                     int iovcnt) {
  (void)fildes;
  (void)iov;
  (void)iovcnt;
  return einval();
}

static bool OwcIovHasAtLeast(const struct iovec *iov, int iovcnt, size_t size) {
  int i;
  size_t got = 0;
  for (i = 0; i < iovcnt; ++i) {
    got += iov[i].iov_len;
    if (got >= size) return true;
  }
  return false;
}

static void OwcCopyToIov(const struct iovec *iov, int iovcnt, const void *data,
                         size_t size) {
  int i;
  size_t n;
  const char *p = (const char *)data;
  for (i = 0; size && i < iovcnt; ++i) {
    n = MIN(size, iov[i].iov_len);
    memcpy(iov[i].iov_base, p, n);
    p += n;
    size -= n;
  }
}

static void OwcCopyFromIov(void *data, const struct iovec *iov, int iovcnt,
                           size_t size) {
  int i;
  size_t n;
  char *p = (char *)data;
  for (i = 0; size && i < iovcnt; ++i) {
    n = MIN(size, iov[i].iov_len);
    memcpy(p, iov[i].iov_base, n);
    p += n;
    size -= n;
  }
}

static int OwcEventfdReadValue(struct Machine *m, int fildes, i64 addr,
                               u64 size) {
  u64 value;
  u8 buf[8];
  struct OwcEventfd *efd;
  if (size < 8) return einval();
  if (!IsValidMemory(m, addr, 8, PROT_WRITE)) return efault();
  if (!(efd = OwcGetEventfd(OwcSyntheticKey(m, fildes)))) return ebadf();
  if (!efd->counter) return 0;
  if (efd->semaphore) {
    value = 1;
    --efd->counter;
  } else {
    value = efd->counter;
    efd->counter = 0;
  }
  Write64(buf, value);
  if (CopyToUserWrite(m, addr, buf, sizeof(buf)) == -1) return -1;
  SetWriteAddr(m, addr, sizeof(buf));
  return 8;
}

int OwcEventfdFinishRead(struct Machine *m, int fildes, i64 addr, u64 size) {
  int rc = OwcEventfdReadValue(m, fildes, addr, size);
  return rc != -1 ? rc : -(XlatErrno(errno) & 0xfff);
}

static i64 OwcSysEventfdRead(struct Machine *m, int fildes, i64 addr, u64 size,
                             int oflags) {
  int rc;
  if ((rc = OwcEventfdReadValue(m, fildes, addr, size))) return rc;
  if (oflags & O_NDELAY) return eagain();
  rc = OwcSchedEventfdRead(m, fildes, addr, size);
  if (rc == -1 && errno == ENOSYS) return eagain();
  return rc;
}

static int OwcEventfdWriteValue(int fildes, u64 value) {
  struct OwcEventfd *efd;
  if (value == ~(u64)0) return einval();
  if (!(efd = OwcGetEventfd(fildes))) return ebadf();
  if (value > OWC_EVENTFD_MAX - efd->counter) return eagain();
  efd->counter += value;
  OwcSyntheticBumpReadiness(fildes);
  return 8;
}

static i64 OwcSysEventfdWrite(struct Machine *m, int fildes, i64 addr,
                              u64 size) {
  u64 value;
  u8 buf[8];
  int rc;
  if (size < 8) return einval();
  if (CopyFromUserRead(m, buf, addr, sizeof(buf)) == -1) return -1;
  value = Read64(buf);
  rc = OwcEventfdWriteValue(OwcSyntheticKey(m, fildes), value);
  if (rc != -1) SetReadAddr(m, addr, sizeof(buf));
  return rc;
}

static ssize_t OwcEventfdReadv(int fildes, const struct iovec *iov,
                               int iovcnt) {
  u64 value;
  u8 buf[8];
  struct OwcEventfd *efd;
  if (!OwcIovHasAtLeast(iov, iovcnt, 8)) return einval();
  if (!(efd = OwcGetEventfd(fildes))) return ebadf();
  if (!efd->counter) return eagain();
  if (efd->semaphore) {
    value = 1;
    --efd->counter;
  } else {
    value = efd->counter;
    efd->counter = 0;
  }
  OwcSyntheticBumpReadiness(fildes);
  Write64(buf, value);
  OwcCopyToIov(iov, iovcnt, buf, sizeof(buf));
  return 8;
}

static ssize_t OwcEventfdWritev(int fildes, const struct iovec *iov,
                                int iovcnt) {
  u64 value;
  u8 buf[8];
  if (!OwcIovHasAtLeast(iov, iovcnt, 8)) return einval();
  OwcCopyFromIov(buf, iov, iovcnt, sizeof(buf));
  value = Read64(buf);
  return OwcEventfdWriteValue(fildes, value);
}

static int OwcEventfdPoll(struct pollfd *fds, nfds_t nfds, int timeout) {
  short revents = 0;
  struct OwcEventfd *efd;
  (void)timeout;
  if (nfds != 1) return einval();
  if (!(efd = OwcGetEventfd(fds[0].fd))) {
    fds[0].revents = POLLNVAL;
    return 1;
  }
  if ((fds[0].events & POLLIN) && efd->counter) revents |= POLLIN;
  if ((fds[0].events & POLLOUT) && efd->counter < OWC_EVENTFD_MAX) {
    revents |= POLLOUT;
  }
  fds[0].revents = revents;
  return revents ? 1 : 0;
}

static bool OwcTimespecIsZero(struct timespec ts) {
  return !ts.tv_sec && !ts.tv_nsec;
}

static bool OwcTimespecIsValid(struct timespec ts) {
  return ts.tv_sec >= 0 && 0 <= ts.tv_nsec && ts.tv_nsec < 1000000000;
}

static unsigned __int128 OwcTimespecToNs128(struct timespec ts) {
  unsigned __int128 ns = (unsigned __int128)ts.tv_sec;
  ns *= 1000000000;
  ns += ts.tv_nsec;
  return ns;
}

static struct timespec OwcNs128ToTimespec(unsigned __int128 ns) {
  struct timespec ts;
  unsigned __int128 sec = ns / 1000000000;
  if (sec > (unsigned __int128)NUMERIC_MAX(time_t)) {
    ts.tv_sec = NUMERIC_MAX(time_t);
    ts.tv_nsec = 999999999;
  } else {
    ts.tv_sec = (time_t)sec;
    ts.tv_nsec = (long)(ns % 1000000000);
  }
  return ts;
}

static struct timespec OwcClockNow(int clock) {
  return OwcClockIsMonotonicFamily(clock) ? GetMonotonic() : GetTime();
}

static bool OwcTimerfdUpdate(struct OwcTimerfd *tfd) {
  u64 add;
  struct timespec now;
  unsigned __int128 now_ns, next_ns, interval_ns, count;
  if (!tfd || !tfd->armed) return false;
  now = OwcClockNow(tfd->clock);
  if (CompareTime(now, tfd->next) < 0) return false;
  if (OwcTimespecIsZero(tfd->interval)) {
    add = 1;
    tfd->armed = false;
  } else {
    now_ns = OwcTimespecToNs128(now);
    next_ns = OwcTimespecToNs128(tfd->next);
    interval_ns = OwcTimespecToNs128(tfd->interval);
    count = 1 + (now_ns - next_ns) / interval_ns;
    add = count > (unsigned __int128)NUMERIC_MAX(u64)
              ? NUMERIC_MAX(u64)
              : (u64)count;
    tfd->next = OwcNs128ToTimespec(next_ns + count * interval_ns);
  }
  if (NUMERIC_MAX(u64) - tfd->expirations < add) {
    tfd->expirations = NUMERIC_MAX(u64);
  } else {
    tfd->expirations += add;
  }
  return true;
}

static int OwcTimerfdReadValue(struct Machine *m, int fildes, i64 addr,
                               u64 size) {
  u8 buf[8];
  struct OwcTimerfd *tfd;
  if (size < 8) return einval();
  if (!IsValidMemory(m, addr, 8, PROT_WRITE)) return efault();
  if (!(tfd = OwcGetTimerfd(OwcSyntheticKey(m, fildes)))) return ebadf();
  if (OwcTimerfdUpdate(tfd)) {
    OwcSyntheticBumpReadiness(OwcSyntheticKey(m, fildes));
  }
  if (!tfd->expirations) return 0;
  Write64(buf, tfd->expirations);
  tfd->expirations = 0;
  OwcSyntheticBumpReadiness(OwcSyntheticKey(m, fildes));
  if (CopyToUserWrite(m, addr, buf, sizeof(buf)) == -1) return -1;
  SetWriteAddr(m, addr, sizeof(buf));
  return 8;
}

static void OwcSleepUntil(struct timespec deadline, int clock) {
  struct timespec now, wait, maxwait;
  maxwait = FromMilliseconds(1);
  while (CompareTime((now = OwcClockNow(clock)), deadline) < 0) {
    wait = SubtractTime(deadline, now);
    if (CompareTime(maxwait, wait) < 0) wait = maxwait;
    nanosleep(&wait, 0);
  }
}

static i64 OwcSysTimerfdRead(struct Machine *m, int fildes, i64 addr, u64 size,
                             int oflags) {
  int rc;
  struct OwcTimerfd *tfd;
  if ((rc = OwcTimerfdReadValue(m, fildes, addr, size))) return rc;
  if (oflags & O_NDELAY) return eagain();
  if (!(tfd = OwcGetTimerfd(OwcSyntheticKey(m, fildes)))) return ebadf();
  rc = OwcSchedTimerfdRead(m, fildes, addr, size,
                           tfd->armed ? &tfd->next : 0, tfd->clock);
  if (rc == -1 && errno == ENOSYS) return eagain();
  return rc;
}

static ssize_t OwcTimerfdReadv(int fildes, const struct iovec *iov,
                               int iovcnt) {
  u8 buf[8];
  struct OwcTimerfd *tfd;
  if (!OwcIovHasAtLeast(iov, iovcnt, 8)) return einval();
  if (!(tfd = OwcGetTimerfd(fildes))) return ebadf();
  if (OwcTimerfdUpdate(tfd)) OwcSyntheticBumpReadiness(fildes);
  if (!tfd->expirations) return eagain();
  Write64(buf, tfd->expirations);
  tfd->expirations = 0;
  OwcSyntheticBumpReadiness(fildes);
  OwcCopyToIov(iov, iovcnt, buf, sizeof(buf));
  return 8;
}

static int OwcTimerfdPoll(struct pollfd *fds, nfds_t nfds, int timeout) {
  struct OwcTimerfd *tfd;
  (void)timeout;
  if (nfds != 1) return einval();
  if (!(tfd = OwcGetTimerfd(fds[0].fd))) {
    fds[0].revents = POLLNVAL;
    return 1;
  }
  if (OwcTimerfdUpdate(tfd)) OwcSyntheticBumpReadiness(fds[0].fd);
  fds[0].revents = (fds[0].events & POLLIN) && tfd->expirations ? POLLIN : 0;
  return fds[0].revents ? 1 : 0;
}

static int OwcLoadItimerspec(struct Machine *m, i64 addr,
                             struct timespec *interval,
                             struct timespec *value) {
  const struct itimerspec_linux *its;
  if (!(its = (const struct itimerspec_linux *)SchlepR(m, addr,
                                                       sizeof(*its)))) {
    return -1;
  }
  interval->tv_sec = Read64(its->interval.sec);
  interval->tv_nsec = Read64(its->interval.nsec);
  value->tv_sec = Read64(its->value.sec);
  value->tv_nsec = Read64(its->value.nsec);
  if (!OwcTimespecIsValid(*interval) || !OwcTimespecIsValid(*value)) {
    return einval();
  }
  return 0;
}

static int OwcStoreItimerspec(struct Machine *m, i64 addr,
                              struct timespec interval,
                              struct timespec value) {
  struct itimerspec_linux its;
  Write64(its.interval.sec, interval.tv_sec);
  Write64(its.interval.nsec, interval.tv_nsec);
  Write64(its.value.sec, value.tv_sec);
  Write64(its.value.nsec, value.tv_nsec);
  return CopyToUserWrite(m, addr, &its, sizeof(its));
}

static int OwcTimerfdGettime(struct Machine *m, struct OwcTimerfd *tfd,
                             i64 curraddr) {
  struct timespec now, value;
  OwcTimerfdUpdate(tfd);
  if (!tfd->armed) {
    value = GetZeroTime();
  } else {
    now = OwcClockNow(tfd->clock);
    value = CompareTime(tfd->next, now) > 0 ? SubtractTime(tfd->next, now)
                                            : GetZeroTime();
  }
  return OwcStoreItimerspec(m, curraddr, tfd->interval, value);
}

static i32 SysTimerfdCreate(struct Machine *m, i32 clockid, i32 flags) {
  int fildes, oflags;
  struct OwcTimerfd *tfd;
  if (clockid == CLOCK_REALTIME_ALARM_LINUX ||
      clockid == CLOCK_BOOTTIME_ALARM_LINUX) {
    return eperm();
  }
  if (clockid != CLOCK_MONOTONIC_LINUX &&
      clockid != CLOCK_REALTIME_LINUX &&
      clockid != CLOCK_BOOTTIME_LINUX) {
    return einval();
  }
  if (flags & ~(OWC_TFD_CLOEXEC | OWC_TFD_NONBLOCK)) return einval();
  if (!(tfd = (struct OwcTimerfd *)calloc(1, sizeof(*tfd)))) return enomem();
  tfd->refs = 1;
  tfd->clock = clockid;
  oflags = O_RDONLY;
  if (flags & OWC_TFD_CLOEXEC) oflags |= O_CLOEXEC;
  if (flags & OWC_TFD_NONBLOCK) oflags |= O_NDELAY;
  if ((fildes = OwcInstallSyntheticFd(m, oflags, kOwcSyntheticTimerfd,
                                      tfd)) == -1) {
    free(tfd);
  }
  return fildes;
}

static i32 SysTimerfdSettime(struct Machine *m, i32 fildes, i32 flags,
                             i64 newaddr, i64 oldaddr) {
  struct timespec interval, value;
  struct OwcTimerfd *tfd;
  if (flags & ~TIMER_ABSTIME_LINUX) return einval();
  if (!(tfd = OwcGetTimerfd(OwcSyntheticKey(m, fildes)))) return einval();
  if (oldaddr && OwcTimerfdGettime(m, tfd, oldaddr) == -1) return -1;
  if (OwcLoadItimerspec(m, newaddr, &interval, &value) == -1) return -1;
  tfd->interval = interval;
  tfd->expirations = 0;
  if (OwcTimespecIsZero(value)) {
    tfd->armed = false;
    tfd->next = GetZeroTime();
  } else {
    tfd->armed = true;
    tfd->next = (flags & TIMER_ABSTIME_LINUX)
                    ? value
                    : AddTime(OwcClockNow(tfd->clock), value);
  }
  OwcSyntheticBumpReadiness(OwcSyntheticKey(m, fildes));
  return 0;
}

static i32 SysTimerfdGettime(struct Machine *m, i32 fildes, i64 curraddr) {
  struct OwcTimerfd *tfd;
  if (!(tfd = OwcGetTimerfd(OwcSyntheticKey(m, fildes)))) return einval();
  return OwcTimerfdGettime(m, tfd, curraddr);
}

static u64 OwcSignalfdCleanMask(u64 mask) {
  mask &= ~((u64)1 << (SIGKILL_LINUX - 1));
  mask &= ~((u64)1 << (SIGSTOP_LINUX - 1));
  return mask;
}

static struct System *OwcSignalfdCurrentSystem(struct OwcSignalfd *sfd) {
  return g_machine ? g_machine->system : sfd->system;
}

static bool OwcSignalfdTake(struct OwcSignalfd *sfd,
                            struct OwcPendingSignalRecord *record) {
  int sig = 0;
  u64 pending;
  struct Dll *e;
  struct Machine *m;
  struct System *system;
  if (!sfd || !sfd->system) return false;
  system = OwcSignalfdCurrentSystem(sfd);
  LOCK(&system->machines_lock);
  LOCK(&system->sig_lock);
  for (e = dll_first(system->machines); e;
       e = dll_next(system->machines, e)) {
    m = MACHINE_CONTAINER(e);
    pending = m->signals & sfd->mask;
    if (pending) {
      sig = bsr(pending) + 1;
      OwcPopPendingSignal(m, sig, record);
      break;
    }
  }
  UNLOCK(&system->sig_lock);
  UNLOCK(&system->machines_lock);
  return sig != 0;
}

static bool OwcSignalfdReady(struct OwcSignalfd *sfd) {
  bool ready;
  struct Dll *e;
  struct System *system;
  if (!sfd || !sfd->system) return false;
  system = OwcSignalfdCurrentSystem(sfd);
  ready = false;
  LOCK(&system->machines_lock);
  LOCK(&system->sig_lock);
  for (e = dll_first(system->machines); e;
       e = dll_next(system->machines, e)) {
    if (MACHINE_CONTAINER(e)->signals & sfd->mask) {
      ready = true;
      break;
    }
  }
  UNLOCK(&system->sig_lock);
  UNLOCK(&system->machines_lock);
  return ready;
}

static void OwcWriteSignalfdSiginfo(u8 info[OWC_SIGNALFD_INFO_SIZE],
                                    struct OwcSignalfd *sfd,
                                    const struct OwcPendingSignalRecord *record) {
  memset(info, 0, OWC_SIGNALFD_INFO_SIZE);
  Write32(info + 0, record->sig);
  Write32(info + 8, record->code);
  Write32(info + 12, record->pid);
  Write32(info + 16, record->uid);
  Write32(info + 40, record->status);
  Write32(info + 44, (u32)record->value);
  Write64(info + 48, record->value);
  (void)sfd;
}

static int OwcSignalfdReadValue(struct Machine *m, int fildes, i64 addr,
                                u64 size) {
  u64 wrote = 0;
  u8 info[OWC_SIGNALFD_INFO_SIZE];
  struct OwcPendingSignalRecord record;
  struct OwcSignalfd *sfd;
  if (size < OWC_SIGNALFD_INFO_SIZE) return einval();
  if (!IsValidMemory(m, addr, size, PROT_WRITE)) return efault();
  if (!(sfd = OwcGetSignalfd(OwcSyntheticKey(m, fildes)))) return ebadf();
  while (wrote + OWC_SIGNALFD_INFO_SIZE <= size &&
         OwcSignalfdTake(sfd, &record)) {
    OwcWriteSignalfdSiginfo(info, sfd, &record);
    if (CopyToUserWrite(m, addr + wrote, info, sizeof(info)) == -1) {
      return -1;
    }
    wrote += sizeof(info);
  }
  if (wrote) SetWriteAddr(m, addr, wrote);
  return wrote;
}

static i64 OwcSysSignalfdRead(struct Machine *m, int fildes, i64 addr,
                              u64 size, int oflags) {
  int rc;
  if ((rc = OwcSignalfdReadValue(m, fildes, addr, size))) return rc;
  return eagain();
}

static ssize_t OwcSignalfdReadv(int fildes, const struct iovec *iov,
                                int iovcnt) {
  u8 info[OWC_SIGNALFD_INFO_SIZE];
  struct OwcPendingSignalRecord record;
  struct OwcSignalfd *sfd;
  if (!OwcIovHasAtLeast(iov, iovcnt, sizeof(info))) return einval();
  if (!(sfd = OwcGetSignalfd(fildes))) return ebadf();
  if (!OwcSignalfdTake(sfd, &record)) return eagain();
  OwcWriteSignalfdSiginfo(info, sfd, &record);
  OwcCopyToIov(iov, iovcnt, info, sizeof(info));
  return sizeof(info);
}

static int OwcSignalfdPoll(struct pollfd *fds, nfds_t nfds, int timeout) {
  struct OwcSignalfd *sfd;
  (void)timeout;
  if (nfds != 1) return einval();
  if (!(sfd = OwcGetSignalfd(fds[0].fd))) {
    fds[0].revents = POLLNVAL;
    return 1;
  }
  fds[0].revents = (fds[0].events & POLLIN) && OwcSignalfdReady(sfd)
                       ? POLLIN
                       : 0;
  return fds[0].revents ? 1 : 0;
}

static i32 SysSignalfd4(struct Machine *m, i32 fildes, i64 maskaddr,
                        u64 sigsetsize, i32 flags) {
  int oflags;
  u64 mask;
  const struct sigset_linux *sm;
  struct OwcSignalfd *sfd;
  if (sigsetsize != 8) return einval();
  if (flags & ~(OWC_SFD_CLOEXEC | OWC_SFD_NONBLOCK)) return einval();
  if (!(sm = (const struct sigset_linux *)SchlepR(m, maskaddr, sizeof(*sm)))) {
    return -1;
  }
  mask = OwcSignalfdCleanMask(Read64(sm->sigmask));
  if (fildes != -1) {
    if (!(sfd = OwcGetSignalfd(OwcSyntheticKey(m, fildes)))) return einval();
    sfd->mask = mask;
    return fildes;
  }
  if (!(sfd = (struct OwcSignalfd *)calloc(1, sizeof(*sfd)))) return enomem();
  sfd->refs = 1;
  sfd->system = m->system;
  sfd->mask = mask;
  oflags = O_RDONLY;
  if (flags & OWC_SFD_CLOEXEC) oflags |= O_CLOEXEC;
  if (flags & OWC_SFD_NONBLOCK) oflags |= O_NDELAY;
  if ((fildes = OwcInstallSyntheticFd(m, oflags, kOwcSyntheticSignalfd,
                                      sfd)) == -1) {
    free(sfd);
  }
  return fildes;
}

static i32 SysSignalfd(struct Machine *m, i32 fildes, i64 maskaddr,
                       u64 sigsetsize) {
  return SysSignalfd4(m, fildes, maskaddr, sigsetsize, 0);
}

static u64 OwcInotifyStatVersion(const struct stat *st) {
  u64 v = (u64)st->st_size;
  v ^= (u64)st->st_mode << 32;
  v ^= (u64)st->st_mtim.tv_sec * 1000000007u;
  v ^= (u64)st->st_mtim.tv_nsec;
  v ^= (u64)st->st_ctim.tv_sec * 16777619u;
  v ^= (u64)st->st_ctim.tv_nsec << 1;
  return v;
}

static struct OwcInotifyEntry *OwcInotifyFindEntry(
    struct OwcInotifyEntry *e, const char *name) {
  for (; e; e = e->next) {
    if (!strcmp(e->name, name)) return e;
  }
  return 0;
}

static void OwcInotifyQueue(struct OwcInotify *ino, struct OwcInotifyWatch *w,
                            u32 mask, const char *name) {
  size_t n = 0;
  struct OwcInotifyEvent *ev;
  u32 base = mask & ~OWC_IN_ISDIR;
  if (!ino || !w || !(w->mask & base)) return;
  if (!(ev = (struct OwcInotifyEvent *)calloc(1, sizeof(*ev)))) return;
  ev->wd = w->wd;
  ev->mask = mask;
  if (name && *name) {
    n = strlen(name) + 1;
    ev->len = ROUNDUP(n, 4);
    if (!(ev->name = (char *)calloc(1, ev->len))) {
      free(ev);
      return;
    }
    memcpy(ev->name, name, n);
  }
  *ino->events_tail = ev;
  ino->events_tail = &ev->next;
}

static struct OwcInotifyEntry *OwcInotifyReadDirEntries(const char *path) {
  int fd;
  DIR *dir;
  struct stat st;
  struct dirent *de;
  struct OwcInotifyEntry *head = 0, *e;
  if ((fd = VfsOpen(AT_FDCWD, path, O_RDONLY | O_DIRECTORY | O_CLOEXEC, 0)) ==
      -1) {
    return 0;
  }
  if (!(dir = VfsOpendir(fd))) {
    VfsClose(fd);
    return 0;
  }
  while ((de = VfsReaddir(dir))) {
    if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
    if (!(e = (struct OwcInotifyEntry *)calloc(1, sizeof(*e)))) break;
    if (!(e->name = strdup(de->d_name))) {
      free(e);
      break;
    }
    if (!VfsStat(fd, de->d_name, &st, 0)) {
      e->version = OwcInotifyStatVersion(&st);
      e->isdir = S_ISDIR(st.st_mode);
    }
    e->next = head;
    head = e;
  }
  VfsClosedir(dir);
  return head;
}

static int OwcInotifyScanWatch(struct OwcInotify *ino,
                               struct OwcInotifyWatch *w, bool emit) {
  struct stat st;
  struct OwcInotifyEntry *new_entries, *n, *o;
  u64 version;
  bool isdir;
  if (VfsStat(AT_FDCWD, w->path, &st, 0) == -1) {
    if (emit && w->exists) {
      OwcInotifyQueue(ino, w, OWC_IN_DELETE_SELF, 0);
      OwcInotifyQueue(ino, w, OWC_IN_IGNORED, 0);
    }
    w->exists = false;
    OwcFreeInotifyEntries(w->entries);
    w->entries = 0;
    return 0;
  }
  version = OwcInotifyStatVersion(&st);
  isdir = S_ISDIR(st.st_mode);
  if (!isdir) {
    if (emit && w->exists && version != w->version) {
      OwcInotifyQueue(ino, w, OWC_IN_MODIFY, 0);
      OwcInotifyQueue(ino, w, OWC_IN_CLOSE_WRITE, 0);
      OwcInotifyQueue(ino, w, OWC_IN_ATTRIB, 0);
    }
    w->exists = true;
    w->isdir = false;
    w->version = version;
    return 0;
  }
  new_entries = OwcInotifyReadDirEntries(w->path);
  if (emit && w->exists) {
    for (n = new_entries; n; n = n->next) {
      if (!(o = OwcInotifyFindEntry(w->entries, n->name))) {
        OwcInotifyQueue(ino, w, OWC_IN_CREATE | (n->isdir ? OWC_IN_ISDIR : 0),
                        n->name);
      } else if (o->version != n->version) {
        OwcInotifyQueue(ino, w, OWC_IN_MODIFY | (n->isdir ? OWC_IN_ISDIR : 0),
                        n->name);
        OwcInotifyQueue(ino, w,
                        OWC_IN_CLOSE_WRITE | (n->isdir ? OWC_IN_ISDIR : 0),
                        n->name);
        OwcInotifyQueue(ino, w, OWC_IN_ATTRIB | (n->isdir ? OWC_IN_ISDIR : 0),
                        n->name);
      }
    }
    for (o = w->entries; o; o = o->next) {
      if (!OwcInotifyFindEntry(new_entries, o->name)) {
        OwcInotifyQueue(ino, w, OWC_IN_DELETE | (o->isdir ? OWC_IN_ISDIR : 0),
                        o->name);
      }
    }
  }
  OwcFreeInotifyEntries(w->entries);
  w->entries = new_entries;
  w->exists = true;
  w->isdir = true;
  w->version = version;
  return 0;
}

static void OwcInotifyRefresh(struct OwcInotify *ino) {
  struct OwcInotifyWatch *w;
  if (!ino || ino->events_head) return;
  for (w = ino->watches; w; w = w->next) {
    OwcInotifyScanWatch(ino, w, true);
  }
}

static struct OwcInotifyWatch *OwcInotifyFindWatchPath(
    struct OwcInotify *ino, const char *path) {
  struct OwcInotifyWatch *w;
  for (w = ino->watches; w; w = w->next) {
    if (!strcmp(w->path, path)) return w;
  }
  return 0;
}

static size_t OwcInotifyEventSize(const struct OwcInotifyEvent *ev) {
  return OWC_IN_EVENT_SIZE + ev->len;
}

static void OwcInotifyWriteEvent(u8 *buf, const struct OwcInotifyEvent *ev) {
  Write32(buf + 0, ev->wd);
  Write32(buf + 4, ev->mask);
  Write32(buf + 8, ev->cookie);
  Write32(buf + 12, ev->len);
  if (ev->len) memcpy(buf + OWC_IN_EVENT_SIZE, ev->name, ev->len);
}

static ssize_t OwcInotifyReadBytes(struct OwcInotify *ino, u8 *buf,
                                   size_t size) {
  size_t got = 0, evsize;
  struct OwcInotifyEvent *ev;
  OwcInotifyRefresh(ino);
  if (!(ev = ino->events_head)) return 0;
  evsize = OwcInotifyEventSize(ev);
  if (size < evsize) return einval();
  while ((ev = ino->events_head) && got + OwcInotifyEventSize(ev) <= size) {
    evsize = OwcInotifyEventSize(ev);
    OwcInotifyWriteEvent(buf + got, ev);
    got += evsize;
    ino->events_head = ev->next;
    if (!ino->events_head) ino->events_tail = &ino->events_head;
    free(ev->name);
    free(ev);
  }
  return got;
}

static int OwcInotifyReadValue(struct Machine *m, int fildes, i64 addr,
                               u64 size) {
  u8 *buf;
  ssize_t rc;
  struct OwcInotify *ino;
  if (!size) return einval();
  if (size > 0x7ffff000) return einval();
  if (!IsValidMemory(m, addr, size, PROT_WRITE)) return efault();
  if (!(ino = OwcGetInotify(OwcSyntheticKey(m, fildes)))) return ebadf();
  if (!(buf = (u8 *)AddToFreeList(m, malloc(size)))) return enomem();
  rc = OwcImportInotifyRead(ino->host, buf, size);
  if (rc < 0) return OwcErrno(rc);
  if (rc > 0) {
    if (CopyToUserWrite(m, addr, buf, rc) == -1) return -1;
    SetWriteAddr(m, addr, rc);
  }
  return rc;
}

static i64 OwcSysInotifyRead(struct Machine *m, int fildes, i64 addr,
                             u64 size, int oflags) {
  int rc;
  if ((rc = OwcInotifyReadValue(m, fildes, addr, size))) return rc;
  return eagain();
}

static ssize_t OwcInotifyReadv(int fildes, const struct iovec *iov,
                               int iovcnt) {
  int i;
  size_t size = 0;
  u8 *buf;
  ssize_t rc;
  struct OwcInotify *ino;
  for (i = 0; i < iovcnt; ++i) size += iov[i].iov_len;
  if (!size) return einval();
  if (!(ino = OwcGetInotify(fildes))) return ebadf();
  if (!(buf = (u8 *)malloc(size))) return enomem();
  rc = OwcImportInotifyRead(ino->host, buf, size);
  if (rc < 0) {
    free(buf);
    return OwcErrno(rc);
  }
  if (rc > 0) OwcCopyToIov(iov, iovcnt, buf, rc);
  free(buf);
  return rc ? rc : eagain();
}

static int OwcInotifyPoll(struct pollfd *fds, nfds_t nfds, int timeout) {
  struct OwcInotify *ino;
  (void)timeout;
  if (nfds != 1) return einval();
  if (!(ino = OwcGetInotify(fds[0].fd))) {
    fds[0].revents = POLLNVAL;
    return 1;
  }
  int rc = OwcImportInotifyPoll(ino->host);
  if (rc < 0) return OwcErrno(rc);
  fds[0].revents = (fds[0].events & POLLIN) && rc ? POLLIN : 0;
  return fds[0].revents ? 1 : 0;
}

static i32 SysInotifyInit1(struct Machine *m, i32 flags) {
  int fildes, host, oflags;
  struct OwcInotify *ino;
  if (flags & ~(OWC_IN_CLOEXEC | OWC_IN_NONBLOCK)) return einval();
  if ((host = OwcImportInotifyCreate(flags)) < 0) return OwcErrno(host);
  if (!(ino = (struct OwcInotify *)calloc(1, sizeof(*ino)))) {
    OwcImportInotifyClose(host);
    return enomem();
  }
  ino->refs = 1;
  ino->host = host;
  ino->next_wd = 1;
  ino->events_tail = &ino->events_head;
  oflags = O_RDONLY;
  if (flags & OWC_IN_CLOEXEC) oflags |= O_CLOEXEC;
  if (flags & OWC_IN_NONBLOCK) oflags |= O_NDELAY;
  if ((fildes = OwcInstallSyntheticFd(m, oflags, kOwcSyntheticInotify,
                                      ino)) == -1) {
    OwcFreeInotify(ino);
  }
  return fildes;
}

static i32 SysInotifyInit(struct Machine *m) {
  return SysInotifyInit1(m, 0);
}

static i32 SysInotifyAddWatch(struct Machine *m, i32 fildes, i64 pathaddr,
                              u32 mask) {
  char *path;
  struct OwcInotify *ino;
  if (!(ino = OwcGetInotify(OwcSyntheticKey(m, fildes)))) return einval();
  if (!(path = LoadStr(m, pathaddr))) return -1;
  return OwcReturn(OwcImportInotifyAdd(ino->host, path, strlen(path), mask));
}

static i32 SysInotifyRmWatch(struct Machine *m, i32 fildes, i32 wd) {
  struct OwcInotify *ino;
  if (!(ino = OwcGetInotify(OwcSyntheticKey(m, fildes)))) return einval();
  return OwcReturn(OwcImportInotifyRm(ino->host, wd));
}

static i32 SysEventfd2(struct Machine *m, u32 initval, i32 flags) {
  int fildes, oflags;
  struct OwcEventfd *efd;
  i32 supported = EFD_SEMAPHORE_LINUX | EFD_CLOEXEC_LINUX |
                  EFD_NONBLOCK_LINUX;
  if (flags & ~supported) return einval();
  if (!(efd = (struct OwcEventfd *)calloc(1, sizeof(*efd)))) {
    return enomem();
  }
  efd->refs = 1;
  efd->counter = initval;
  efd->semaphore = !!(flags & EFD_SEMAPHORE_LINUX);
  oflags = O_RDWR;
  if (flags & EFD_CLOEXEC_LINUX) oflags |= O_CLOEXEC;
  if (flags & EFD_NONBLOCK_LINUX) oflags |= O_NDELAY;
  if ((fildes = OwcInstallSyntheticFd(m, oflags, kOwcSyntheticEventfd,
                                      efd)) == -1) {
    free(efd);
  }
  return fildes;
}

static i32 SysEventfd(struct Machine *m, u32 initval) {
  return SysEventfd2(m, initval, 0);
}

static i32 SysEpollCreate1(struct Machine *m, i32 flags) {
  int fildes, oflags;
  struct OwcEpoll *ep;
  if (flags & ~EPOLL_CLOEXEC_LINUX) return einval();
  if (!(ep = (struct OwcEpoll *)calloc(1, sizeof(*ep)))) return enomem();
  ep->refs = 1;
  ep->system = m->system;
  ep->ready_tail = &ep->ready_head;
  oflags = O_RDWR;
  if (flags & EPOLL_CLOEXEC_LINUX) oflags |= O_CLOEXEC;
  if ((fildes = OwcInstallSyntheticFd(m, oflags, kOwcSyntheticEpoll, ep)) ==
      -1) {
    OwcFreeEpoll(ep);
  }
  return fildes;
}

static i32 SysEpollCreate(struct Machine *m, i32 size) {
  if (size <= 0) return einval();
  return SysEpollCreate1(m, 0);
}

static struct OwcEpollEntry *OwcFindEpollEntry(struct OwcEpoll *ep, int fd,
                                               struct OwcOpenFileDescription *ofd,
                                               struct OwcEpollEntry ***prev) {
  struct OwcEpollEntry **p, *e;
  for (p = &ep->entries; (e = *p); p = &e->next) {
    if (e->fd == fd && e->ofd == ofd) {
      if (prev) *prev = p;
      return e;
    }
  }
  if (prev) *prev = p;
  return 0;
}

static int OwcEpollCheckNest(struct System *system, struct OwcEpoll *node,
                             struct OwcEpoll *root, int depth) {
  struct OwcEpoll *child;
  struct OwcEpollEntry *entry;
  (void)system;
  if (node == root || depth > 5) return eloop();
  for (entry = node->entries; entry; entry = entry->next) {
    child = entry->ofd->alive && entry->target_cb == &kFdCbOwcEpoll
                ? OwcGetEpoll(entry->target_fildes)
                : 0;
    if (child && OwcEpollCheckNest(system, child, root, depth + 1) == -1) {
      return -1;
    }
  }
  return 0;
}

static i32 SysEpollCtl(struct Machine *m, i32 epfd, i32 op, i32 fildes,
                       i64 eventaddr) {
  u32 events = 0;
  u64 data = 0;
  struct Fd *fd, *efd;
  struct OwcEpoll *ep;
  struct OwcEpoll *target_ep;
  struct OwcEpollEntry *e, **prev;
  struct stat st;
  const struct epoll_event_linux *gepe;
  LOCK(&m->system->fds.lock);
  efd = GetFd(&m->system->fds, epfd);
  fd = GetFd(&m->system->fds, fildes);
  UNLOCK(&m->system->fds.lock);
  if (!efd) return ebadf();
  if (!(ep = OwcGetEpoll(efd->fildes))) return einval();
  // Never return a raw -1 without setting errno. Apart from violating the
  // syscall contract, that leaks an unrelated previous errno (Mio observed a
  // spurious EINVAL while deregistering a descriptor).
  if (!fd) return ebadf();
  if (fildes == epfd) return einval();
  if (fd->cb == &kFdCbHost && fd->path && !VfsFstat(fd->fildes, &st) &&
      (S_ISREG(st.st_mode) || S_ISDIR(st.st_mode))) {
    return eperm();
  }
  switch (op) {
    case EPOLL_CTL_DEL_LINUX:
      break;
    case EPOLL_CTL_ADD_LINUX:
    case EPOLL_CTL_MOD_LINUX:
      if (!(gepe = (const struct epoll_event_linux *)SchlepR(
                m, eventaddr, sizeof(*gepe)))) {
        return -1;
      }
      events = Read32(gepe->events);
      data = Read64(gepe->data);
      break;
    default:
      return einval();
  }
  // Synthetic epoll backing ids share an integer namespace with ordinary VFS
  // fds. Only interpret the target as an epoll instance when its descriptor
  // callback says it is one; otherwise an unrelated file with the same
  // backing number is falsely rejected as epoll self-monitoring.
  target_ep = fd->cb == &kFdCbOwcEpoll ? OwcGetEpoll(fd->fildes) : 0;
  /* Linux rejects an epoll instance monitoring itself with EINVAL even when
     the target is reached through a duplicated descriptor.  Checking only
     the guest descriptor numbers above misses aliases and lets the nesting
     walk misreport this as ELOOP. */
  if (op == EPOLL_CTL_ADD_LINUX && target_ep == ep) return einval();
  if (op == EPOLL_CTL_ADD_LINUX && target_ep &&
      OwcEpollCheckNest(m->system, target_ep, ep, 1) == -1) {
    return -1;
  }
  e = OwcFindEpollEntry(ep, fildes, fd->owc_ofd, &prev);
  if (op == EPOLL_CTL_ADD_LINUX) {
    if (e) return eexist();
    if (!(e = (struct OwcEpollEntry *)calloc(1, sizeof(*e)))) return enomem();
    e->fd = fildes;
    e->target_fildes = fd->fildes;
    e->target_cb = fd->cb;
    e->ofd = fd->owc_ofd;
    OwcRetainOpenFileDescription(e->ofd);
    e->events = events;
    e->data = data;
    e->next = ep->entries;
    ep->entries = e;
  } else if (op == EPOLL_CTL_MOD_LINUX) {
    if (!e) return enoent();
    e->events = events;
    e->data = data;
    e->disabled = false;
    e->last_ready = 0;
    if (e->queued) OwcEpollUnqueue(ep, e);
  } else {
    if (!e) return enoent();
    if (e->queued) OwcEpollUnqueue(ep, e);
    *prev = e->next;
    OwcReleaseOpenFileDescription(e->ofd);
    free(e);
  }
  return 0;
}

static short OwcEpollToPollEvents(u32 events) {
  short pevents = 0;
  if (events & (EPOLLIN_LINUX | EPOLLRDNORM_LINUX | EPOLLRDBAND_LINUX)) {
    pevents |= POLLIN;
  }
  if (events & EPOLLOUT_LINUX) pevents |= POLLOUT;
  if (events & (EPOLLPRI_LINUX | EPOLLWRBAND_LINUX)) pevents |= POLLPRI;
  // The host poll ABI reports stream-peer shutdown as POLLHUP. Asking for
  // EPOLLRDHUP must still probe the readable/hangup side of the socket.
  if (events & EPOLLRDHUP_LINUX) pevents |= POLLIN;
  return pevents;
}

static u32 OwcPollToEpollEvents(u32 wanted, short revents) {
  u32 events = 0;
  if (revents & POLLIN) {
    events |= wanted & (EPOLLIN_LINUX | EPOLLRDNORM_LINUX |
                        EPOLLRDBAND_LINUX);
    if (!(events & (EPOLLIN_LINUX | EPOLLRDNORM_LINUX |
                    EPOLLRDBAND_LINUX))) {
      events |= EPOLLIN_LINUX;
    }
  }
  if (revents & POLLOUT) {
    events |= wanted & (EPOLLOUT_LINUX | EPOLLWRNORM_LINUX |
                        EPOLLWRBAND_LINUX);
    if (!(events & (EPOLLOUT_LINUX | EPOLLWRNORM_LINUX |
                    EPOLLWRBAND_LINUX))) {
      events |= EPOLLOUT_LINUX;
    }
  }
  if (revents & POLLPRI) events |= wanted & EPOLLPRI_LINUX;
  if (revents & POLLERR) events |= EPOLLERR_LINUX;
  if (revents & POLLHUP) {
    events |= EPOLLHUP_LINUX;
    if (wanted & EPOLLRDHUP_LINUX) events |= EPOLLRDHUP_LINUX;
  }
  if (revents & POLLNVAL) events |= EPOLLERR_LINUX;
  return events;
}

static u32 OwcEpollEntryReady(struct System *system,
                              const struct OwcEpollEntry *e,
                              u64 *generation) {
  int rc;
  struct pollfd pfd;
  (void)system;
  if (!e->ofd->alive) return 0;
  *generation = OwcSyntheticReadinessGeneration(e->target_fildes);
  if (!e->target_cb || !e->target_cb->poll) return 0;
  pfd.fd = e->target_fildes;
  pfd.events = OwcEpollToPollEvents(e->events);
  pfd.revents = 0;
  rc = e->target_cb->poll(&pfd, 1, 0);
  if (rc == 1) return OwcPollToEpollEvents(e->events, pfd.revents);
  if (rc == -1) {
    if (errno == ENOSYS || errno == EOPNOTSUPP || errno == ENOTSUP) return 0;
    return EPOLLERR_LINUX;
  }
  return 0;
}

static void OwcEpollEnqueue(struct OwcEpoll *ep, struct OwcEpollEntry *e,
                            u32 events) {
  if (e->queued) {
    e->pending_events |= events;
    return;
  }
  e->pending_events = events;
  e->queued = true;
  e->ready_next = 0;
  *ep->ready_tail = e;
  ep->ready_tail = &e->ready_next;
  ++ep->ready_count;
}

static void OwcEpollRefresh(struct System *system, struct OwcEpoll *ep) {
  u32 ready, edge;
  u64 generation;
  struct OwcEpollEntry *e;
  for (e = ep->entries; e; e = e->next) {
    generation = 0;
    ready = OwcEpollEntryReady(system, e, &generation);
    if (!ready) {
      e->last_ready = 0;
      continue;
    }
    if (e->disabled) continue;
    edge = ready & ~e->last_ready;
    if (!(e->events & EPOLLET_LINUX) || edge ||
        generation != e->last_generation) {
      OwcEpollEnqueue(ep, e, ready);
    }
    e->last_ready = ready;
    e->last_generation = generation;
  }
}

static int OwcEpollCollect(struct Machine *m, int epfd, i64 eventsaddr,
                           i32 maxevents) {
  i32 n = 0;
  u64 eventssize;
  u32 revents;
  struct OwcEpoll *ep;
  struct OwcEpollEntry *e;
  struct epoll_event_linux gepe;
  if (maxevents <= 0) return einval();
  if (ckd_mul(&eventssize, (u64)maxevents,
              sizeof(struct epoll_event_linux)) ||
      eventssize > 0x7ffff000) {
    return einval();
  }
  if (!IsValidMemory(m, eventsaddr, eventssize, PROT_WRITE)) return efault();
  LOCK(&m->system->fds.lock);
  if (!GetFd(&m->system->fds, epfd)) {
    UNLOCK(&m->system->fds.lock);
    return ebadf();
  }
  UNLOCK(&m->system->fds.lock);
  if (!(ep = OwcGetEpoll(OwcSyntheticKey(m, epfd)))) return einval();
  OwcEpollRefresh(m->system, ep);
  while (ep->ready_head && n < maxevents) {
    e = ep->ready_head;
    ep->ready_head = e->ready_next;
    if (!ep->ready_head) ep->ready_tail = &ep->ready_head;
    e->ready_next = 0;
    e->queued = false;
    if (ep->ready_count) --ep->ready_count;
    revents = e->pending_events;
    e->pending_events = 0;
    Write32(gepe.events, revents);
    Write64(gepe.data, e->data);
    if (CopyToUserWrite(m, eventsaddr + n * sizeof(gepe), &gepe,
                        sizeof(gepe)) == -1) {
      return -1;
    }
    if (e->events & EPOLLONESHOT_LINUX) e->disabled = true;
    ++n;
  }
  return n;
}

int OwcEpollFinishWait(struct Machine *m, int epfd, i64 eventsaddr,
                       i32 maxevents) {
  int rc = OwcEpollCollect(m, epfd, eventsaddr, maxevents);
  return rc != -1 ? rc : -(XlatErrno(errno) & 0xfff);
}

static int OwcTimerfdNextWakeMs(struct OwcTimerfd *tfd, int cap) {
  i64 ms;
  struct timespec now, left;
  if (!tfd || !tfd->armed || tfd->expirations) return cap;
  now = OwcClockNow(tfd->clock);
  if (CompareTime(now, tfd->next) >= 0) return 0;
  left = SubtractTime(tfd->next, now);
  // Round up: parking for a truncated interval would wake before the timer is
  // readable and can otherwise produce a tight zero-progress probe loop.
  ms = (i64)left.tv_sec * 1000 + (left.tv_nsec + 999999) / 1000000;
  if (ms <= 0) return 0;
  return ms < cap ? (int)ms : cap;
}

static int OwcEpollNextWakeMsImpl(struct OwcEpoll *ep, int cap) {
  struct OwcEpollEntry *e;
  struct OwcEpoll *nested;
  struct OwcTimerfd *tfd;
  if (!ep || cap <= 0) return cap;
  for (e = ep->entries; e; e = e->next) {
    if (!e->ofd->alive || e->disabled) continue;
    if (e->target_cb == &kFdCbOwcTimerfd &&
        (tfd = OwcGetTimerfd(e->target_fildes))) {
      cap = OwcTimerfdNextWakeMs(tfd, cap);
    } else if (e->target_cb == &kFdCbOwcEpoll &&
               (nested = OwcGetEpoll(e->target_fildes))) {
      cap = OwcEpollNextWakeMsImpl(nested, cap);
    }
    if (cap <= 0) break;
  }
  return cap;
}

int OwcEpollNextWakeMs(struct Machine *m, int epfd, int cap) {
  return OwcEpollNextWakeMsImpl(OwcGetEpoll(OwcSyntheticKey(m, epfd)), cap);
}

static int OwcEpollPoll(struct pollfd *fds, nfds_t nfds, int timeout) {
  struct OwcEpoll *ep;
  struct System *system;
  (void)timeout;
  if (nfds != 1) return einval();
  if (!(ep = OwcGetEpoll(fds[0].fd))) {
    fds[0].revents = POLLNVAL;
    return 1;
  }
  system = g_machine ? g_machine->system : ep->system;
  OwcEpollRefresh(system, ep);
  fds[0].revents = (fds[0].events & POLLIN) && ep->ready_count ? POLLIN : 0;
  return fds[0].revents ? 1 : 0;
}

static i32 OwcEpollPwait(struct Machine *m, i32 epfd, i64 eventsaddr,
                         i32 maxevents, const struct timespec *deadline,
                         bool immediate, i64 sigmaskaddr, u64 sigsetsize) {
  int rc;
  bool restore = false;
  u64 oldmask = 0;
  const struct sigset_linux *sigmaskp = 0;
  if (sigmaskaddr) {
    if (sigsetsize != 8) return einval();
    if (!(sigmaskp = (const struct sigset_linux *)SchlepR(
              m, sigmaskaddr, sizeof(*sigmaskp)))) {
      return -1;
    }
    oldmask = m->sigmask;
    m->sigmask = Read64(sigmaskp->sigmask);
    restore = true;
    SIG_LOGF("sigmask push %" PRIx64, m->sigmask);
  }
  if (CheckInterrupt(m, false)) {
    rc = -1;
  } else if ((rc = OwcEpollCollect(m, epfd, eventsaddr, maxevents)) ||
             immediate) {
  } else {
    rc = OwcSchedEpollWait(m, epfd, eventsaddr, maxevents, deadline,
                           CLOCK_MONOTONIC_LINUX, restore, oldmask);
  }
  if (restore) {
    m->sigmask = oldmask;
    SIG_LOGF("sigmask pop %" PRIx64, m->sigmask);
  }
  return rc;
}

static i32 SysEpollPwait(struct Machine *m, i32 epfd, i64 eventsaddr,
                         i32 maxevents, i32 timeout, i64 sigmaskaddr,
                         u64 sigsetsize) {
  struct timespec deadline, *deadlinep = 0;
  bool immediate = false;
  if (timeout >= 0) {
    deadline = AddTime(GetMonotonic(), FromMilliseconds(timeout));
    deadlinep = &deadline;
    immediate = timeout == 0;
  }
  return OwcEpollPwait(m, epfd, eventsaddr, maxevents, deadlinep, immediate,
                       sigmaskaddr, sigsetsize);
}

static i32 SysEpollPwait2(struct Machine *m, i32 epfd, i64 eventsaddr,
                          i32 maxevents, i64 timeoutaddr, i64 sigmaskaddr,
                          u64 sigsetsize) {
  struct timespec ts, deadline, *deadlinep = 0;
  bool immediate = false;
  if (timeoutaddr) {
    if (LoadTimespecR(m, timeoutaddr, &ts) == -1) return -1;
    deadline = AddTime(GetMonotonic(), ts);
    deadlinep = &deadline;
    immediate = !ts.tv_sec && !ts.tv_nsec;
  }
  return OwcEpollPwait(m, epfd, eventsaddr, maxevents, deadlinep, immediate,
                       sigmaskaddr, sigsetsize);
}

static int SysEpollWait(struct Machine *m, i32 epfd, i64 eventsaddr,
                        i32 maxevents, i32 timeout) {
  return SysEpollPwait(m, epfd, eventsaddr, maxevents, timeout, 0, 8);
}

#endif /* OWC_SYNTH_FDS */

static void UnlockRobustFutex(struct Machine *m, u64 futex_addr,
                              bool ispending) {
  int owner;
  u32 value, replace;
  _Atomic(u32) *futex;
  if (futex_addr & 3) {
    LOGF("robust futex isn't aligned");
    return;
  }
  if (!(futex = (_Atomic(u32) *)SchlepR(m, futex_addr, 4))) {
    LOGF("encountered efault in robust futex list");
    return;
  }
  for (value = atomic_load_explicit(futex, memory_order_acquire);;) {
    owner = value & FUTEX_TID_MASK_LINUX;
    if (ispending && !owner) {
      THR_LOGF("unlocking pending ownerless futex");
      SysFutexWake(m, futex_addr, 1);
      return;
    }
    if (owner && owner != m->tid) {
      THR_LOGF("robust futex 0x%08" PRIx32
               " was owned by %d but we're tid=%d pid=%d",
               value, owner, m->tid, m->system->pid);
      return;
    }
    replace = FUTEX_OWNER_DIED_LINUX | (value & FUTEX_WAITERS_LINUX);
    if (atomic_compare_exchange_weak_explicit(futex, &value, replace,
                                              memory_order_release,
                                              memory_order_acquire)) {
      THR_LOGF("successfully unlocked robust futex");
      if (value & FUTEX_WAITERS_LINUX) {
        THR_LOGF("waking robust futex waiters");
        SysFutexWake(m, futex_addr, 1);
      }
      return;
    } else {
      THR_LOGF("robust futex cas failed");
    }
  }
}

void UnlockRobustFutexes(struct Machine *m) {
  if (1) return;  // TODO: Figure out how these work.
  int limit = 1000;
  bool once = false;
  u64 list, item, pending;
  struct robust_list_linux *data;
  if (!(item = list = m->robust_list)) return;
  m->robust_list = 0;
  pending = 0;
  do {
    if (!(data = (struct robust_list_linux *)SchlepR(m, item, sizeof(*data)))) {
      LOGF("encountered efault in robust futex list");
      break;
    }
    THR_LOGF("unlocking robust futex %#" PRIx64 " {.next=%#" PRIx64
             " .offset=%" PRId64 " .pending=%#" PRIx64 "}",
             item, Read64(data->next), Read64(data->offset),
             Read64(data->pending));
    if (!once) {
      pending = Read64(data->pending);
      once = true;
    }
    if (!--limit) {
      LOGF("encountered cycle or limit in robust futex list");
      break;
    }
    if (item != pending) {
      UnlockRobustFutex(m, item + Read64(data->offset), false);
    }
    item = Read64(data->next);
  } while (item != list);
  if (!pending) return;
  if (!(data =
            (struct robust_list_linux *)SchlepR(m, pending, sizeof(*data)))) {
    LOGF("encountered efault in robust futex list");
    return;
  }
  THR_LOGF("unlocking pending robust futex %#" PRIx64 " {.next=%#" PRIx64
           " .offset=%" PRId64 " .pending=%#" PRIx64 "}",
           item, Read64(data->next), Read64(data->offset),
           Read64(data->pending));
  UnlockRobustFutex(m, pending + Read64(data->offset), true);
}

static i32 ReturnRobustList(struct Machine *m, i64 head_ptr_addr,
                            i64 len_ptr_addr) {
  u8 buf[8];
  Write64(buf, m->robust_list);
  CopyToUserWrite(m, head_ptr_addr, buf, sizeof(buf));
  Write64(buf, sizeof(struct robust_list_linux));
  CopyToUserWrite(m, len_ptr_addr, buf, sizeof(buf));
  return 0;
}

static i32 SysGetRobustList(struct Machine *m, int pid, i64 head_ptr_addr,
                            i64 len_ptr_addr) {
  int rc;
  struct Dll *e;
  struct Machine *m2;
  if (!pid || pid == m->tid) {
    rc = ReturnRobustList(m, head_ptr_addr, len_ptr_addr);
  } else {
    rc = -1;
    errno = ESRCH;
    LOCK(&m->system->machines_lock);
    for (e = dll_first(m->system->machines); e;
         e = dll_next(m->system->machines, e)) {
      m2 = MACHINE_CONTAINER(e);
      if (m2->tid == pid) {
        rc = ReturnRobustList(m2, head_ptr_addr, len_ptr_addr);
        break;
      }
    }
    UNLOCK(&m->system->machines_lock);
  }
  return rc;
}

static i32 SysSetRobustList(struct Machine *m, i64 head_addr, u64 len) {
  if (len != sizeof(struct robust_list_linux)) return einval();
  if (!IsValidMemory(m, head_addr, len, PROT_READ | PROT_WRITE)) return -1;
  m->robust_list = head_addr;
  return 0;
}

static int ValidateAffinityPid(struct Machine *m, int pid) {
  if (pid < 0) return esrch();
  if (pid && pid != m->tid && pid != m->system->pid) return eperm();
  return 0;
}

static int SysSchedSetaffinity(struct Machine *m,  //
                               i32 pid,            //
                               u64 cpusetsize,     //
                               i64 maskaddr) {
  if (ValidateAffinityPid(m, pid) == -1) return -1;
#ifdef OWC_WASM
  u8 first;
  if (!cpusetsize) return einval();
  if (cpusetsize > INT64_MAX) return einval();
  if (!IsValidMemory(m, maskaddr, cpusetsize, PROT_READ)) return -1;
  if (CopyFromUserRead(m, &first, maskaddr, 1) == -1) return -1;
  if (!(first & 1)) return einval();
  return 0;
#else
#ifdef HAVE_SCHED_GETAFFINITY
  u8 *mask;
  size_t i, n;
  cpu_set_t sysmask;
  GetCpuCount();  // call for effect
  n = MIN(cpusetsize, CPU_SETSIZE / 8) * 8;
  if (!(mask = (u8 *)AddToFreeList(m, malloc(n / 8)))) return -1;
  if (CopyFromUserRead(m, mask, maskaddr, n / 8) == -1) return -1;
  CPU_ZERO(&sysmask);
  for (i = 0; i < n; ++i) {
    if (mask[i / 8] & (1 << (i % 8))) {
      CPU_SET(i, &sysmask);
    }
  }
  return sched_setaffinity(pid, sizeof(sysmask), &sysmask);
#else
  return 0;  // do nothing
#endif
#endif
}

static int SysSchedGetaffinity(struct Machine *m,  //
                               i32 pid,            //
                               u64 cpusetsize,     //
                               i64 maskaddr) {
  if (ValidateAffinityPid(m, pid) == -1) return -1;
#ifdef OWC_WASM
  u8 mask[8];
  if (cpusetsize < sizeof(mask)) return einval();
  memset(mask, 0, sizeof(mask));
  mask[0] = 1;
  if (CopyToUserWrite(m, maskaddr, mask, sizeof(mask)) == -1) return -1;
  return sizeof(mask);
#else
#ifdef HAVE_SCHED_GETAFFINITY
  int rc;
  u8 *mask;
  size_t i, n;
  cpu_set_t sysmask;
  n = MIN(cpusetsize, CPU_SETSIZE / 8) * 8;
  if (!(mask = (u8 *)AddToFreeList(m, malloc(n / 8)))) return -1;
  rc = sched_getaffinity(pid, sizeof(sysmask), &sysmask);
  unassert(rc == 0 || rc == -1);
  if (!rc) {
    rc = n / 8;
    memset(mask, 0, n / 8);
    for (i = 0; i < n; ++i) {
      if (CPU_ISSET(i, &sysmask)) {
        mask[i / 8] |= 1 << (i % 8);
      }
    }
    if (CopyToUserWrite(m, maskaddr, mask, n / 8) == -1) rc = -1;
  }
  return rc;
#else
  u8 *mask;
  unsigned i, rc, count;
  count = GetCpuCount();
  rc = ROUNDUP(count, 64) / 8;
  if (cpusetsize < rc) return einval();
  if (!(mask = (u8 *)AddToFreeList(m, calloc(1, rc)))) return -1;
  count = MIN(count, rc * 8);
  for (i = 0; i < count; ++i) {
    mask[i / 8] |= 1 << (i % 8);
  }
  if (CopyToUserWrite(m, maskaddr, mask, rc) == -1) rc = -1;
  return rc;
#endif
#endif
}

static int SysPrctlGetTsc(struct Machine *m, i64 arg2) {
  u8 word[4];
  Write32(word, m->traprdtsc ? PR_TSC_SIGSEGV_LINUX : PR_TSC_ENABLE_LINUX);
  return CopyToUserWrite(m, arg2, word, sizeof(word));
}

static int SysPrctlSetTsc(struct Machine *m, i64 arg2) {
  switch (arg2) {
    case PR_TSC_ENABLE_LINUX:
      m->traprdtsc = false;
      return 0;
    case PR_TSC_SIGSEGV_LINUX:
      m->traprdtsc = true;
      return 0;
    default:
      return einval();
  }
}

#ifdef OWC_WASM
static int OwcPrctlGetName(struct Machine *m, i64 arg2) {
  char name[16] = "blink";
  return CopyToUserWrite(m, arg2, name, sizeof(name));
}
#endif

static int SysPrctl(struct Machine *m, int op, i64 arg2, i64 arg3, i64 arg4,
                    i64 arg5) {
  switch (op) {
    case PR_GET_TSC_LINUX:
      return SysPrctlGetTsc(m, arg2);
    case PR_SET_TSC_LINUX:
      return SysPrctlSetTsc(m, arg2);
#ifdef OWC_WASM
    case OWC_PR_SET_NAME_LINUX:
      if (!SchlepR(m, arg2, 1)) return -1;
      return 0;
    case OWC_PR_GET_NAME_LINUX:
      return OwcPrctlGetName(m, arg2);
    case OWC_PR_GET_KEEPCAPS_LINUX:
      return 0;
    case OWC_PR_SET_KEEPCAPS_LINUX:
      return arg2 == 0 || arg2 == 1 ? 0 : einval();
    case PR_CAPBSET_READ_LINUX:
      return 0 <= arg2 && arg2 < 64 ? 0 : einval();
    case PR_CAPBSET_DROP_LINUX:
      return 0 <= arg2 && arg2 < 64 ? 0 : einval();
    case PR_SET_NO_NEW_PRIVS_LINUX:
      return arg2 == 0 || arg2 == 1 ? 0 : einval();
    case OWC_PR_GET_NO_NEW_PRIVS_LINUX:
      return 0;
#else
#ifdef PR_CAPBSET_DROP
    case PR_CAPBSET_DROP_LINUX:
      return prctl(PR_CAPBSET_DROP, arg2, arg3, arg4, arg5);
#else
    case PR_CAPBSET_DROP_LINUX:
      return einval();
#endif
#ifdef PR_SET_NO_NEW_PRIVS
    case PR_SET_NO_NEW_PRIVS_LINUX:
      return prctl(PR_SET_NO_NEW_PRIVS, arg2, arg3, arg4, arg5);
#else
    case PR_SET_NO_NEW_PRIVS_LINUX:
      return einval();
#endif
#endif
    case PR_GET_SECCOMP_LINUX:
    case PR_SET_SECCOMP_LINUX:
      // avoid noisy feature check warnings in cosmopolitan
      if (!m->system->iscosmo) goto DefaultCase;
      return einval();
    default:
    DefaultCase:
      LOGF("unsupported %s op %#x", "prctl", op);
      return einval();
  }
}

static int SysArchPrctl(struct Machine *m, int op, i64 addr) {
#ifndef DISABLE_NONPOSIX
  u8 buf[8];
#endif
  switch (op) {
    case ARCH_SET_FS_LINUX:
      m->fs.base = addr;
      return 0;
#ifndef DISABLE_NONPOSIX
    case ARCH_SET_GS_LINUX:
      m->gs.base = addr;
      return 0;
    case ARCH_GET_FS_LINUX:
      Write64(buf, m->fs.base);
      return CopyToUserWrite(m, addr, buf, 8);
    case ARCH_GET_GS_LINUX:
      Write64(buf, m->gs.base);
      return CopyToUserWrite(m, addr, buf, 8);
    case ARCH_GET_CPUID_LINUX:
      return !m->trapcpuid;
    case ARCH_SET_CPUID_LINUX:
      m->trapcpuid = !addr;
      return 0;
#endif
    default:
      LOGF("unsupported %s op %#x", "arch_prctl", op);
      return einval();
  }
}

static u64 Prot2Page(int prot) {
  u64 key = 0;
  if (prot & ~(PROT_READ | PROT_WRITE | PROT_EXEC)) return einval();
  if (prot & PROT_READ) key |= PAGE_U;
  if (prot & PROT_WRITE) key |= PAGE_RW | PAGE_U;
  if (~prot & PROT_EXEC) key |= PAGE_XD;
  return key;
}

static int SysMprotect(struct Machine *m, i64 addr, u64 size, int prot) {
  _Static_assert(PROT_READ == 1, "");
  _Static_assert(PROT_WRITE == 2, "");
  _Static_assert(PROT_EXEC == 4, "");
  int rc;
  int unsupported;
  if (size > NUMERIC_MAX(size_t)) return eoverflow();
  if (!IsValidAddrSize(addr, size)) return einval();
  if ((unsupported = prot & ~(PROT_READ | PROT_WRITE | PROT_EXEC))) {
    LOGF("unsupported mprotect() protection: %#x", unsupported);
    return einval();
  }
  BEGIN_NO_PAGE_FAULTS;
  LOCK(&m->system->mmap_lock);
  rc = ProtectVirtual(m->system, addr, size, prot, false);
  unassert(CheckMemoryInvariants(m->system));
  UNLOCK(&m->system->mmap_lock);
  END_NO_PAGE_FAULTS;
#ifdef OWC_RUBY_DEBUG_DECODE
  fprintf(stderr,
          "OWC_RUBY_DEBUG_DECODE: mprotect addr=%#" PRIx64 " size=%#" PRIx64
          " prot=%#x -> %d\n",
          addr, size, prot, rc);
#endif
  return rc;
}

extern int AdviseDontneedVirtual(struct System *, i64, i64);

static int SysMadvise(struct Machine *m, i64 addr, u64 len, int advice) {
  static const int MADV_DONTNEED_LINUX = 4;
  int rc;
  u64 size;
  if (addr & 4095) return einval();
  if (!len) return 0;
  if (len > 0x1000000000000) return einval();
  if (len > UINT64_MAX - 4095) return einval();
  size = ROUNDUP(len, 4096);
  if (size > NUMERIC_MAX(i64)) return einval();
  if (advice != MADV_DONTNEED_LINUX) return 0;
  BEGIN_NO_PAGE_FAULTS;
  LOCK(&m->system->mmap_lock);
  rc = AdviseDontneedVirtual(m->system, addr, size);
  unassert(CheckMemoryInvariants(m->system));
  UNLOCK(&m->system->mmap_lock);
  END_NO_PAGE_FAULTS;
#ifdef OWC_RUBY_DEBUG_DECODE
  fprintf(stderr,
          "OWC_RUBY_DEBUG_DECODE: madvise addr=%#" PRIx64 " size=%#" PRIx64
          " advice=%d -> %d\n",
          addr, size, advice, rc);
#endif
  return rc;
}

static i64 SysBrk(struct Machine *m, i64 addr) {
  i64 rc, size, oldbrk;
  long pagesize;
  BEGIN_NO_PAGE_FAULTS;
  LOCK(&m->system->mmap_lock);
  MEM_LOGF("brk(%#" PRIx64 ") currently %#" PRIx64, addr, m->system->brk);
  pagesize = FLAG_pagesize;
  addr = ROUNDUP(addr, pagesize);
  if (addr >= kNullSize) {
    if (addr > m->system->brk) {
      size = addr - m->system->brk;
      oldbrk = m->system->brk;
      // Real Linux refuses to grow the break into address space that's
      // already occupied by another mapping (e.g. musl's mallocng
      // deliberately mmaps a PROT_NONE guard page right after the initial
      // break specifically to make further brk() growth impossible, so it
      // can rely exclusively on mmap() for its heap arenas). Silently
      // reserving over such a mapping here would corrupt whatever owned
      // it, so bail out early and return the unchanged break, matching
      // the kernel's collision behavior instead of clobbering it.
      if (!IsFullyUnmapped(m->system, oldbrk, size)) {
        MEM_LOGF("brk(%#" PRIx64 ") blocked: [%" PRIx64 ",%" PRIx64
                 ") is already mapped",
                 addr, oldbrk, addr);
        goto BrkDone;
      }
      CleanseMemory(m->system, size);
      if (m->system->rss < GetMaxRss(m->system)) {
        if (size / 4096 + m->system->vss < GetMaxVss(m->system)) {
          if (ReserveVirtual(m->system, oldbrk, size,
                             PAGE_FILE | PAGE_RW | PAGE_U | PAGE_XD, -1, 0, 0,
                             0) != -1) {
            if (AddFileMap(m->system, oldbrk, size, "[heap]", -1)) {
              m->system->brkchanged = true;
              MEM_LOGF("increased break %" PRIx64 " -> %" PRIx64, oldbrk,
                       addr);
              m->system->brk = addr;
            } else {
              FreeVirtual(m->system, oldbrk, size);
            }
          }
        } else {
          LOGF("not enough virtual memory (%lx / %#lx pages) to map size "
               "%#" PRIx64,
               m->system->vss, GetMaxVss(m->system), size);
        }
      } else {
        LOGF("ran out of resident memory (%#lx / %#lx pages)", m->system->rss,
             GetMaxRss(m->system));
      }
    } else if (addr < m->system->brk) {
      if (FreeVirtual(m->system, addr, m->system->brk - addr) != -1) {
        m->system->brk = addr;
      }
    }
  }
BrkDone:
  rc = m->system->brk;
  unassert(CheckMemoryInvariants(m->system));
  UNLOCK(&m->system->mmap_lock);
  END_NO_PAGE_FAULTS;
#ifdef OWC_RUBY_DEBUG_DECODE
  fprintf(stderr, "OWC_RUBY_DEBUG_DECODE: brk(%#" PRIx64 ") -> %#" PRIx64 "\n",
          addr, rc);
#endif
  return rc;
}

static int SysMunmap(struct Machine *m, i64 virt, u64 size) {
  int rc;
#ifdef OWC_WASM
  // Write tracked MAP_SHARED contents back to their files before the
  // pages disappear (owcshm.c).
  if (m->system->owc_shm_maps && IsValidAddrSize(virt, size)) {
    OwcShmUnmapRange(m, virt, size);
  }
#endif
  BEGIN_NO_PAGE_FAULTS;
  LOCK(&m->system->mmap_lock);
  rc = FreeVirtual(m->system, virt, size);
  unassert(CheckMemoryInvariants(m->system));
  UNLOCK(&m->system->mmap_lock);
  END_NO_PAGE_FAULTS;
  return rc;
}

int GetOflags(struct Machine *m, int fildes) {
  int oflags;
  struct Fd *fd;
  LOCK(&m->system->fds.lock);
  if ((fd = GetFd(&m->system->fds, fildes))) {
    oflags = FdOflags(fd);
  } else {
    oflags = -1;
  }
  UNLOCK(&m->system->fds.lock);
  return oflags;
}

static i64 SysMmapImpl(struct Machine *m, i64 virt, i64 size, int prot,
                       int flags, int fildes, i64 offset) {
  u64 key;
  int oflags;
  bool fixedmap;
  i64 newautomap;
#ifdef OWC_WASM
  int drm_guest_fd = -1;
  i64 drm_map_offset = -1;
#endif
  if (!IsValidAddrSize(virt, size)) return einval();
  if (flags & MAP_GROWSDOWN_LINUX) return enotsup();
  if ((key = Prot2Page(prot)) == (u64)-1) return einval();
  CleanseMemory(m->system, size);
  if (m->system->rss >= GetMaxRss(m->system)) {
    LOGF("ran out of resident memory (%lx / %lx pages)", m->system->rss,
         GetMaxRss(m->system));
    return enomem();
  }
  if (size / 4096 + m->system->vss > GetMaxVss(m->system)) {
    LOGF("not enough virtual memory (%lx / %lx pages) to map size %" PRIx64,
         m->system->vss, GetMaxVss(m->system), size);
    return enomem();
  }
  if (flags & MAP_ANONYMOUS_LINUX) {
    fildes = -1;
    if ((flags & MAP_TYPE_LINUX) == MAP_FILE_LINUX) {
      return einval();
    }
  } else if (offset < 0) {
    return einval();
  } else if (offset > NUMERIC_MAX(off_t)) {
    return eoverflow();
  }
  if (fildes != -1) {
    if ((oflags = GetOflags(m, fildes)) == -1) return -1;
    if ((oflags & O_ACCMODE) == O_WRONLY ||  //
        ((prot & PROT_WRITE) &&              //
         (oflags & O_APPEND)) ||             //
        ((prot & PROT_WRITE) &&              //
         (flags & MAP_SHARED_LINUX) &&       //
         (oflags & O_ACCMODE) != O_RDWR)) {  //
      errno = EACCES;
      return -1;
    }
#ifdef OWC_WASM
    {
      // /dev/dri/renderD128 buffer objects: VIRTGPU_MAP handed out a fake
      // mmap offset; substitute the real backing VFS fd (offset 0) so the
      // software MMU pread-populates from the bo file and owcshm tracks the
      // MAP_SHARED range for write-back (owcdrm.c). Record the mapping after
      // the reservation for TRANSFER_FROM_HOST readback.
      int drm_backing = OwcDrmMmapBacking(m, fildes, offset);
      if (drm_backing >= 0) {
        drm_guest_fd = fildes;
        drm_map_offset = offset;
        fildes = drm_backing;
        offset = 0;
      } else {
        fildes = OwcSysFdToVfs(m, fildes);
      }
    }
#else
    // ReserveVirtual/OwcShmTrackMapping consume the underlying VFS fd;
    // guest numbers can differ after dup/dup2 renumbering.
    fildes = OwcSysFdToVfs(m, fildes);
#endif
  }
  newautomap = -1;
  fixedmap = false;
  if (flags & MAP_FIXED_LINUX) {
    fixedmap = true;
#ifdef OWC_WASM
    // MAP_FIXED can silently replace a tracked MAP_SHARED mapping
    // without a munmap: flush what's there now and untrack it before
    // ReserveVirtual clobbers the range (owcshm.c).
    if (m->system->owc_shm_maps) {
      OwcShmUnmapRange(m, virt, size);
    }
#endif
    goto CreateTheMap;
  }
  if (flags & MAP_FIXED_NOREPLACE_LINUX) {
    if (IsFullyUnmapped(m->system, virt, size)) {
      goto CreateTheMap;
    } else {
      MEM_LOGF("memory already exists on the interval"
               " [%" PRIx64 ",%" PRIx64 ")\n"
               "%s",
               virt, virt + size, FormatPml4t(g_machine));
      errno = EEXIST;
      virt = -1;
      goto Finished;
    }
  }
  if (HasLinearMapping() && FLAG_vabits <= 47 && !kSkew && !virt) {
    goto CreateTheMap;
  }
  if ((!virt || !IsFullyUnmapped(m->system, virt, size))) {
    i64 searchstart = m->system->automap;
#ifdef OWC_WASM
    // Direct-map big-mmap refinement (plan section 2.1): GiB-class
    // reservations (Go arenas, JSC gigacage) are placed directly in the
    // paged zone above the window instead of consuming — or straddling —
    // the direct window, and they do not advance the small-mmap cursor.
    // FindVirtual's probe is O(#mappings) at this granularity because
    // unmapped upper levels advance it by whole table strides.
    if (m->system->dm_base && (u64)size >= OWC_DM_BIG_MMAP_BYTES) {
      if ((virt = FindVirtual(m->system, m->system->dm_ceil, size)) == -1) {
        goto Finished;
      }
      STATISTIC(++dm_big_mmap_paged);
      goto CreateTheMap;
    }
#endif
    if ((virt = FindVirtual(m->system, searchstart, size)) == -1) {
      goto Finished;
    }
    newautomap = ROUNDUP(virt + size, FLAG_pagesize);
    if (newautomap >= FLAG_automapend) {
      newautomap = FLAG_automapstart;
    }
  }
CreateTheMap:
  virt = ReserveVirtual(m->system, virt, size, key, fildes, offset,
                        !!(flags & MAP_SHARED_LINUX), fixedmap);
  if (virt != -1 && newautomap != -1) {
    m->system->automap = newautomap;
  }
#ifdef OWC_WASM
  // The software MMU realized this file map as pread copies; track
  // writable MAP_SHARED file mappings so guest stores can be written
  // back to the file at IPC boundaries (owcshm.c).
  if (virt != -1 && fildes != -1 && (flags & MAP_SHARED_LINUX) &&
      (prot & PROT_WRITE_LINUX)) {
    OwcShmTrackMapping(m->system, virt, size, fildes, offset);
  }
  // Record the active drm bo mapping for host->guest readback (owcdrm.c).
  if (virt != -1 && drm_guest_fd >= 0) {
    OwcDrmRecordMapping(m, drm_guest_fd, drm_map_offset, virt, size);
  }
#endif
Finished:
  return virt;
}

static i64 SysMmap(struct Machine *m, i64 virt, u64 size, int prot, int flags,
                   int fildes, i64 offset) {
  i64 res;
  BEGIN_NO_PAGE_FAULTS;
  LOCK(&m->system->mmap_lock);
  res = SysMmapImpl(m, virt, size, prot, flags, fildes, offset);
  unassert(CheckMemoryInvariants(m->system));
  UNLOCK(&m->system->mmap_lock);
  END_NO_PAGE_FAULTS;
#ifdef OWC_RUBY_DEBUG_DECODE
  fprintf(stderr,
          "OWC_RUBY_DEBUG_DECODE: mmap virt=%#" PRIx64 " size=%#" PRIx64
          " prot=%#x flags=%#x fd=%d off=%#" PRIx64 " -> %#" PRIx64 "\n",
          virt, size, prot, flags, fildes, offset, res);
#endif
  return res;
}

static i64 SysMremap(struct Machine *m, i64 old_address, u64 old_size,
                     u64 new_size, int flags, i64 new_address) {
  const int MREMAP_MAYMOVE_LINUX = 1;
  const int MREMAP_FIXED_LINUX = 2;
  const int MREMAP_DONTUNMAP_LINUX = 4;
  i64 rc;
  if ((old_address & 4095) ||
      ((flags & MREMAP_FIXED_LINUX) && (new_address & 4095))) {
    return einval();
  }
  if (!old_size || !new_size) return einval();
  if (flags & ~(MREMAP_MAYMOVE_LINUX | MREMAP_FIXED_LINUX |
                MREMAP_DONTUNMAP_LINUX)) {
    return einval();
  }
  if ((flags & MREMAP_FIXED_LINUX) && !(flags & MREMAP_MAYMOVE_LINUX)) {
    return einval();
  }
  if (!IsValidAddrSize(old_address, old_size) ||
      !IsValidAddrSize(old_address, new_size)) {
    return einval();
  }
  if ((flags & MREMAP_FIXED_LINUX) &&
      !IsValidAddrSize(new_address, new_size)) {
    return einval();
  }
#ifdef OWC_WASM
  // Blink only supports shrinking mremap (tail FreeVirtual below):
  // flush + untrack the tail of any MAP_SHARED mapping first (owcshm.c).
  if (m->system->owc_shm_maps && new_size < old_size) {
    OwcShmUnmapRange(m, old_address + new_size, old_size - new_size);
  }
#endif
  BEGIN_NO_PAGE_FAULTS;
  LOCK(&m->system->mmap_lock);
  if (!IsFullyMapped(m->system, old_address, old_size)) {
    rc = efault();
  } else if (new_size == old_size) {
    rc = old_address;
  } else if (new_size < old_size) {
    rc = FreeVirtual(m->system, old_address + new_size,
                     old_size - new_size) != -1
             ? old_address
             : -1;
  } else {
    LOG_ONCE(MEM_LOGF("mremap() growth not supported yet"));
    rc = enomem();
  }
  unassert(CheckMemoryInvariants(m->system));
  UNLOCK(&m->system->mmap_lock);
  END_NO_PAGE_FAULTS;
#ifdef OWC_RUBY_DEBUG_DECODE
  fprintf(stderr,
          "OWC_RUBY_DEBUG_DECODE: mremap old=%#" PRIx64 " oldsz=%#" PRIx64
          " newsz=%#" PRIx64 " flags=%#x new=%#" PRIx64 " -> %#" PRIx64 "\n",
          old_address, old_size, (u64)new_size, flags, new_address, rc);
#endif
  return rc;
}

static int XlatMsyncFlags(int flags) {
  int sysflags;
  if (flags & ~(MS_ASYNC_LINUX | MS_SYNC_LINUX | MS_INVALIDATE_LINUX)) {
    LOGF("unsupported msync() flags %#x", flags);
    return einval();
  }
  // According to POSIX, either MS_SYNC or MS_ASYNC must be specified
  // in flags, and indeed failure to include one of these flags will
  // cause msync() to fail on some systems. However, Linux permits a
  // call to msync() that specifies neither of these flags, with
  // semantics that are (currently) equivalent to specifying MS_ASYNC.
  // ──Quoth msync(2) of Linux Programmer's Manual
  if (flags & MS_ASYNC_LINUX) {
    sysflags = MS_ASYNC;
  } else if (flags & MS_SYNC_LINUX) {
    sysflags = MS_SYNC;
  } else {
    sysflags = MS_ASYNC;
  }
  if (flags & MS_INVALIDATE_LINUX) {
    sysflags |= MS_INVALIDATE;
  }
#ifdef __FreeBSD__
  // FreeBSD's manual says "The flags argument was both MS_ASYNC and
  // MS_INVALIDATE. Only one of these flags is allowed." which makes
  // following the POSIX recommendation somewhat difficult.
  if (sysflags == (MS_ASYNC | MS_INVALIDATE)) {
    sysflags = MS_INVALIDATE;
  }
#endif
  return sysflags;
}

static int SysMsync(struct Machine *m, i64 virt, u64 size, int flags) {
  if (size > NUMERIC_MAX(size_t)) return eoverflow();
  if ((flags = XlatMsyncFlags(flags)) == -1) return -1;
#ifdef OWC_WASM
  // Host Msync() is a no-op under OWC_WASM (map.c); the real sync is
  // writing tracked MAP_SHARED contents back to their files. The flush
  // is synchronous, so MS_ASYNC == MS_SYNC here (owcshm.c).
  if (m->system->owc_shm_maps) {
    OwcShmFlushRange(m, virt, size);
  }
#endif
  return SyncVirtual(m->system, virt, size, flags);
}

static int CheckMlockRange(struct Machine *m, i64 addr, u64 len) {
  i64 end, start, size;
  if (!len) return 0;
  if (len > INT64_MAX) return enomem();
  if (ckd_add(&end, addr, (i64)len)) return enomem();
  start = ROUNDDOWN(addr, 4096);
  if (end > INT64_MAX - 4095) return enomem();
  end = ROUNDUP(end, 4096);
  size = end - start;
  if (!IsValidAddrSize(start, size)) return enomem();
  if (!IsFullyMapped(m->system, start, size)) return enomem();
  return 0;
}

static int SysMlock(struct Machine *m, i64 addr, u64 len) {
#ifdef OWC_WASM
  return CheckMlockRange(m, addr, len);
#else
  (void)m;
  (void)addr;
  (void)len;
  return enosys();
#endif
}

static int SysMlock2(struct Machine *m, i64 addr, u64 len, u32 flags) {
#ifdef OWC_WASM
  if (flags & ~1u) return einval();
  return CheckMlockRange(m, addr, len);
#else
  (void)m;
  (void)addr;
  (void)len;
  (void)flags;
  return enosys();
#endif
}

static int SysMunlock(struct Machine *m, i64 addr, u64 len) {
  return SysMlock(m, addr, len);
}

static int SysMlockall(struct Machine *m, i32 flags) {
#ifdef OWC_WASM
  (void)m;
  if (!flags || (flags & ~7)) return einval();
  return 0;
#else
  (void)m;
  (void)flags;
  return enosys();
#endif
}

static int SysMunlockall(struct Machine *m) {
#ifdef OWC_WASM
  (void)m;
  return 0;
#else
  (void)m;
  return enosys();
#endif
}

static int SysMembarrier(struct Machine *m, i32 cmd, u32 flags, i32 cpu_id) {
  (void)m;
  (void)cpu_id;
#ifdef OWC_WASM
  if (flags) return einval();
  switch (cmd) {
    case OWC_MEMBARRIER_CMD_QUERY:
      return OWC_MEMBARRIER_SUPPORTED_MASK;
    case OWC_MEMBARRIER_CMD_GLOBAL:
    case OWC_MEMBARRIER_CMD_GLOBAL_EXPEDITED:
    case OWC_MEMBARRIER_CMD_REGISTER_GLOBAL_EXPEDITED:
    case OWC_MEMBARRIER_CMD_PRIVATE_EXPEDITED:
    case OWC_MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED:
    case OWC_MEMBARRIER_CMD_PRIVATE_EXPEDITED_SYNC_CORE:
    case OWC_MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED_SYNC_CORE:
    case OWC_MEMBARRIER_CMD_PRIVATE_EXPEDITED_RSEQ:
    case OWC_MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED_RSEQ:
      return 0;
    default:
      return einval();
  }
#else
  return enosys();
#endif
}

#ifdef OWC_WASM
static bool OwcGuestFdNumberUsedLocked(struct Fds *fds, int fildes) {
  struct Dll *e;
  for (e = dll_first(fds->list); e; e = dll_next(fds->list, e)) {
    if (FdGuestFd(FD_CONTAINER(e)) == fildes) return true;
  }
  return false;
}

static int OwcGuestFindFreeFdLocked(struct System *s, int minfildes) {
  int fildes, lim;
  if ((lim = GetFileDescriptorLimit(s)) <= 0) return emfile();
  if (minfildes < 0) return einval();
  if (minfildes >= lim) return emfile();
  for (fildes = minfildes; fildes < lim; ++fildes) {
    if (!OwcGuestFdNumberUsedLocked(&s->fds, fildes)) return fildes;
  }
  return emfile();
}

// Installs a freshly created VFS fd in the guest fd table. Guest numbers
// normally equal the VFS fd, but per-process dup/dup2 and pty numbering
// can occupy a VFS-free number with no VFS-side reservation, so a later
// VfsOpen may hand out a number this process is already using as a guest
// fd. Duplicate guest numbers are fatal (GetFd lookups flip between the
// entries), so renumber the new descriptor to the lowest free guest
// number instead; fd->fildes always carries the real VFS fd.
struct Fd *OwcAddVfsGuestFdLocked(struct System *s, int vfsfd, int oflags) {
  int guestfd = vfsfd;
  struct Fd *fd;
  if (OwcGuestFdNumberUsedLocked(&s->fds, vfsfd) &&
      (guestfd = OwcGuestFindFreeFdLocked(s, 0)) == -1) {
    return 0;
  }
  if ((fd = AddFd(&s->fds, guestfd, oflags))) fd->fildes = vfsfd;
  return fd;
}

// Resolves a guest fd number to the underlying VFS/system fd for syscalls
// that pass the number straight to the VFS layer. Numbers with no table
// entry pass through unchanged (early-boot fds), preserving errno.
int OwcSysFdToVfs(struct Machine *m, int fildes) {
  int err, rc = fildes;
  struct Fd *fd;
  err = errno;
  LOCK(&m->system->fds.lock);
  if ((fd = GetFd(&m->system->fds, fildes))) {
    rc = fd->fildes;
  } else {
    errno = err;
  }
  UNLOCK(&m->system->fds.lock);
  return rc;
}

static int OwcDupGuestFd(struct Machine *m, int fildes, int minfildes,
                         bool exact, int exactfildes, bool cloexec) {
  int oflags, newfildes;
  struct Fd *fd, *old;
  if (fildes < 0) return ebadf();
  LOCK(&m->system->fds.lock);
  if (!(fd = GetFd(&m->system->fds, fildes))) {
    UNLOCK(&m->system->fds.lock);
    return -1;
  }
  if (exact) {
    if (exactfildes < 0 || exactfildes >= GetFileDescriptorLimit(m->system)) {
      UNLOCK(&m->system->fds.lock);
      return ebadf();
    }
    if (fildes == exactfildes) {
      UNLOCK(&m->system->fds.lock);
      return exactfildes;
    }
    newfildes = exactfildes;
  } else if ((newfildes = OwcGuestFindFreeFdLocked(m->system, minfildes)) ==
             -1) {
    UNLOCK(&m->system->fds.lock);
    return -1;
  }
  oflags = FdOflags(fd) & ~O_CLOEXEC;
  if (cloexec) oflags |= O_CLOEXEC;
  if (exact && (old = GetFd(&m->system->fds, newfildes))) {
    dll_remove(&m->system->fds.list, &old->elem);
#ifdef OWC_SYNTH_FDS
    OwcCloseSyntheticForReplace(old);
#endif
    CloseFd(old);
  }
  if (!ShareFd(&m->system->fds, fd, newfildes, oflags)) {
    UNLOCK(&m->system->fds.lock);
    return enomem();
  }
  UNLOCK(&m->system->fds.lock);
  return newfildes;
}
#endif

static int SysDup1(struct Machine *m, i32 fildes) {
  int lim;
  int oflags;
  int newfildes;
  struct Fd *fd;
#ifdef OWC_WASM
  if (OwcSpawnProbeIsActive(m)) {
    return OwcSpawnProbeDup(m, fildes, 0, false, 0, false);
  }
#endif
  if (fildes < 0) return ebadf();
#ifdef OWC_SYNTH_FDS
  if (OwcFdIsSynthetic(m, fildes)) {
    return OwcDupSynthetic(m, fildes, 0, false, 0, false);
  }
#endif
#ifdef OWC_WASM
  return OwcDupGuestFd(m, fildes, 0, false, 0, false);
#endif
  if (!(lim = GetFileDescriptorLimit(m->system))) return emfile();
  if ((newfildes = VfsDup(fildes)) != -1) {
    if (newfildes >= lim) {
      VfsClose(newfildes);
      return emfile();
    }
    LOCK(&m->system->fds.lock);
    unassert(fd = GetFd(&m->system->fds, fildes));
    oflags = FdOflags(fd) & ~O_CLOEXEC;
    unassert(ForkFd(&m->system->fds, fd, newfildes, oflags));
    UNLOCK(&m->system->fds.lock);
  }
  return newfildes;
}

static int Dup2(struct Machine *m, int fildes, int newfildes) {
  int rc;
  // POSIX.1-2007 lists dup2() as raising EINTR which seems impossible
  // so it'd be wonderful to learn what kernel(s) actually return this
  // noting Linux reproduces that in both its dup(2) and dup(3) manual
  RESTARTABLE(rc = VfsDup2(fildes, newfildes));
  return rc;
}

#ifdef HAVE_DUP3
static int Dup3(struct Machine *m, int fildes, int newfildes, int flags) {
  int rc;
  // The Linux Programmer's Manual also lists this as interruptible.
  RESTARTABLE(rc = VfsDup3(fildes, newfildes, flags));
  return rc;
}
#endif

static int SysDup2(struct Machine *m, i32 fildes, i32 newfildes) {
  int rc, oflags;
  struct Fd *fd;
#ifdef OWC_WASM
  if (OwcSpawnProbeIsActive(m)) {
    if (newfildes < 0) return ebadf();
    return OwcSpawnProbeDup(m, fildes, 0, true, newfildes, false);
  }
#endif
  if (newfildes < 0) {
    LOGF("dup2() ebadf");
    return ebadf();
  }
  if (fildes == newfildes) {
    // no-op system call, but still must validate
    LOCK(&m->system->fds.lock);
    if (GetFd(&m->system->fds, fildes)) {
      rc = fildes;
    } else {
      rc = -1;
    }
    UNLOCK(&m->system->fds.lock);
  } else if (newfildes >= GetFileDescriptorLimit(m->system)) {
    return ebadf();
#ifdef OWC_SYNTH_FDS
  } else if (OwcFdIsSynthetic(m, fildes)) {
    return OwcDupSynthetic(m, fildes, 0, true, newfildes, false);
#endif
#ifdef OWC_WASM
  } else {
    return OwcDupGuestFd(m, fildes, 0, true, newfildes, false);
  }
#else
  } else if ((rc = Dup2(m, fildes, newfildes)) != -1) {
    LOCK(&m->system->fds.lock);
    if ((fd = GetFd(&m->system->fds, newfildes))) {
      dll_remove(&m->system->fds.list, &fd->elem);
#ifdef OWC_SYNTH_FDS
      OwcCloseSyntheticForReplace(fd);
#endif
      FreeFd(fd);
    }
    unassert(fd = GetFd(&m->system->fds, fildes));
    oflags = FdOflags(fd) & ~O_CLOEXEC;
    unassert(ForkFd(&m->system->fds, fd, newfildes, oflags));
    UNLOCK(&m->system->fds.lock);
  }
#endif
  return rc;
}

static int SysDup3(struct Machine *m, i32 fildes, i32 newfildes, i32 flags) {
  int rc;
  int oflags;
  struct Fd *fd;
#ifdef OWC_WASM
  if (OwcSpawnProbeIsActive(m)) {
    if (newfildes < 0) return ebadf();
    if (fildes == newfildes) return einval();
    if (flags & ~O_CLOEXEC_LINUX) return einval();
    return OwcSpawnProbeDup(m, fildes, 0, true, newfildes,
                            !!(flags & O_CLOEXEC_LINUX));
  }
#endif
  if (newfildes < 0) return ebadf();
  if (fildes == newfildes) return einval();
  if (flags & ~O_CLOEXEC_LINUX) return einval();
  if (newfildes >= GetFileDescriptorLimit(m->system)) return ebadf();
#ifdef OWC_SYNTH_FDS
  if (OwcFdIsSynthetic(m, fildes)) {
    return OwcDupSynthetic(m, fildes, 0, true, newfildes,
                           !!(flags & O_CLOEXEC_LINUX));
  }
#endif
#ifdef OWC_WASM
  return OwcDupGuestFd(m, fildes, 0, true, newfildes,
                       !!(flags & O_CLOEXEC_LINUX));
#endif
#ifdef HAVE_DUP3
  if ((rc = Dup3(m, fildes, newfildes, XlatOpenFlags(flags))) != -1) {
#else
  if ((rc = Dup2(m, fildes, newfildes)) != -1) {
    if (flags & O_CLOEXEC_LINUX) {
      unassert(!VfsFcntl(newfildes, F_SETFD, FD_CLOEXEC));
    }
#endif
    LOCK(&m->system->fds.lock);
    if ((fd = GetFd(&m->system->fds, newfildes))) {
      dll_remove(&m->system->fds.list, &fd->elem);
#ifdef OWC_SYNTH_FDS
      OwcCloseSyntheticForReplace(fd);
#endif
      FreeFd(fd);
    }
    unassert(fd = GetFd(&m->system->fds, fildes));
    oflags = FdOflags(fd) & ~O_CLOEXEC;
    if (flags & O_CLOEXEC_LINUX) {
      oflags |= O_CLOEXEC;
    }
    unassert(ForkFd(&m->system->fds, fd, newfildes, oflags));
    UNLOCK(&m->system->fds.lock);
  }
  return rc;
}

static int SysDupf(struct Machine *m, i32 fildes, i32 minfildes, int cmd) {
  struct Fd *fd;
  int lim, oflags, newfildes;
#ifdef OWC_WASM
  if (OwcSpawnProbeIsActive(m)) {
    return OwcSpawnProbeDup(m, fildes, minfildes, false, 0,
                            cmd == F_DUPFD_CLOEXEC);
  }
#endif
  if (minfildes < 0) return einval();
  if (minfildes >= (lim = GetFileDescriptorLimit(m->system))) return emfile();
#ifdef OWC_SYNTH_FDS
  if (OwcFdIsSynthetic(m, fildes)) {
    return OwcDupSynthetic(m, fildes, minfildes, false, 0,
                           cmd == F_DUPFD_CLOEXEC);
  }
#endif
#ifdef OWC_WASM
  return OwcDupGuestFd(m, fildes, minfildes, false, 0,
                       cmd == F_DUPFD_CLOEXEC);
#endif
  if ((newfildes = VfsFcntl(fildes, cmd, minfildes)) != -1) {
    if (newfildes >= lim) {
      VfsClose(newfildes);
      return emfile();
    }
    LOCK(&m->system->fds.lock);
    unassert(fd = GetFd(&m->system->fds, fildes));
    oflags = FdOflags(fd) & ~O_CLOEXEC;
    if (cmd == F_DUPFD_CLOEXEC) {
      oflags |= O_CLOEXEC;
    }
    unassert(ForkFd(&m->system->fds, fd, newfildes, oflags));
    UNLOCK(&m->system->fds.lock);
  }
  return newfildes;
}

static void FixupSock(int fd, int flags) {
  if (flags & SOCK_CLOEXEC_LINUX) {
    unassert(!VfsFcntl(fd, F_SETFD, FD_CLOEXEC));
  }
  if (flags & SOCK_NONBLOCK_LINUX) {
    unassert(!VfsFcntl(fd, F_SETFL, O_NDELAY));
  }
}

#ifndef BUILD_TIMESTAMP
#define BUILD_TIMESTAMP __TIMESTAMP__
#endif
#ifndef BLINK_VERSION
#define BLINK_VERSION "BLINK_VERSION_UNKNOWN"
#warning "-DBLINK_VERSION=... should be passed to blink/syscall.c"
#endif
#ifndef LINUX_VERSION
#define LINUX_VERSION "LINUX_VERSION_UNKNOWN"
#warning "-DLINUX_VERSION=... should be passed to blink/syscall.c"
#endif
#ifndef BLINK_COMMITS
#define BLINK_COMMITS "BLINK_COMMITS_UNKNOWN"
#warning "-DBLINK_COMMITS=... should be passed to blink/syscall.c"
#endif
#ifndef BLINK_UNAME_V
#define BLINK_UNAME_V "BLINK_UNAME_V_UNKNOWN"
#warning "-DBLINK_UNAME_V=... should be passed to blink/syscall.c"
#endif

static int SysUname(struct Machine *m, i64 utsaddr) {
  // glibc binaries won't run unless we report blink as a
  // modern linux kernel on top of genuine intel hardware
  struct utsname_linux uts;
  union {
    char host[sizeof(uts.nodename)];
    char domain[sizeof(uts.domainname)];
  } u;
  memset(&uts, 0, sizeof(uts));
  strcpy(uts.machine, "x86_64");
  strcpy(uts.sysname, "Linux");
  strcpy(uts.release, LINUX_VERSION "-blink-" BLINK_VERSION);
  strcpy(uts.version, "#" BLINK_COMMITS " " BLINK_UNAME_V " " BUILD_TIMESTAMP);
  memset(u.host, 0, sizeof(u.host));
  gethostname(u.host, sizeof(u.host) - 1);
  strcpy(uts.nodename, u.host);
#ifdef HAVE_GETDOMAINNAME
  memset(u.domain, 0, sizeof(u.domain));
  if (getdomainname(u.domain, sizeof(u.domain) - 1) != 0 || !*u.domain)
#endif
  {
    strcpy(u.domain, "(none)");
  }
  strcpy(uts.domainname, u.domain);
  return CopyToUser(m, utsaddr, &uts, sizeof(uts));
}

static int SysSocket(struct Machine *m, i32 family, i32 type, i32 protocol) {
  struct Fd *fd;
  int lim, flags, fildes;
  flags = type & (SOCK_NONBLOCK_LINUX | SOCK_CLOEXEC_LINUX);
  type &= ~(SOCK_NONBLOCK_LINUX | SOCK_CLOEXEC_LINUX);
  if ((type = XlatSocketType(type)) == -1) return -1;
  if ((family = XlatSocketFamily(family)) == -1) return -1;
  if ((protocol = XlatSocketProtocol(protocol)) == -1) return -1;
  if (!(lim = GetFileDescriptorLimit(m->system))) return emfile();
  if (flags) LOCK(&m->system->exec_lock);
  if ((fildes = VfsSocket(family, type, protocol)) != -1) {
    if (fildes >= lim) {
      VfsClose(fildes);
      fildes = emfile();
    } else {
      FixupSock(fildes, flags);
      LOCK(&m->system->fds.lock);
#ifdef OWC_WASM
      fd = OwcAddVfsGuestFdLocked(
          m->system, fildes,
          O_RDWR | (flags & SOCK_CLOEXEC_LINUX ? O_CLOEXEC : 0) |
              (flags & SOCK_NONBLOCK_LINUX ? O_NDELAY : 0));
      fildes = FdGuestFd(fd);
#else
      fd = AddFd(&m->system->fds, fildes,
                 O_RDWR | (flags & SOCK_CLOEXEC_LINUX ? O_CLOEXEC : 0) |
                     (flags & SOCK_NONBLOCK_LINUX ? O_NDELAY : 0));
#endif
      fd->socktype = type;
      UNLOCK(&m->system->fds.lock);
    }
  }
  if (flags) UNLOCK(&m->system->exec_lock);
  return fildes;
}

static int SysSocketpair(struct Machine *m, i32 family, i32 type, i32 protocol,
                         i64 pipefds_addr) {
  struct Fd *fd;
  u8 fds_linux[2][4];
  int rc, lim, flags, sysflags, fds[2];
  flags = type & (SOCK_NONBLOCK_LINUX | SOCK_CLOEXEC_LINUX);
  type &= ~(SOCK_NONBLOCK_LINUX | SOCK_CLOEXEC_LINUX);
  if ((type = XlatSocketType(type)) == -1) return -1;
  if ((family = XlatSocketFamily(family)) == -1) return -1;
  if ((protocol = XlatSocketProtocol(protocol)) == -1) return -1;
  if (!IsValidMemory(m, pipefds_addr, sizeof(fds_linux), PROT_WRITE)) return -1;
  if (!(lim = GetFileDescriptorLimit(m->system))) return emfile();
  if (flags) LOCK(&m->system->exec_lock);
  if ((rc = VfsSocketpair(family, type, protocol, fds)) != -1) {
    if (fds[0] >= lim || fds[1] >= lim) {
      VfsClose(fds[0]);
      VfsClose(fds[1]);
      rc = emfile();
    } else {
      FixupSock(fds[0], flags);
      FixupSock(fds[1], flags);
      LOCK(&m->system->fds.lock);
      sysflags = O_RDWR;
      if (flags & SOCK_CLOEXEC_LINUX) sysflags |= O_CLOEXEC;
      if (flags & SOCK_NONBLOCK_LINUX) sysflags |= O_NDELAY;
#ifdef OWC_WASM
      unassert(fd = OwcAddVfsGuestFdLocked(m->system, fds[0], sysflags));
      fds[0] = FdGuestFd(fd);
      fd->socktype = type;
      unassert(fd = OwcAddVfsGuestFdLocked(m->system, fds[1], sysflags));
      fds[1] = FdGuestFd(fd);
      fd->socktype = type;
#else
      unassert(fd = AddFd(&m->system->fds, fds[0], sysflags));
      fd->socktype = type;
      unassert(fd = AddFd(&m->system->fds, fds[1], sysflags));
      fd->socktype = type;
#endif
      UNLOCK(&m->system->fds.lock);
      Write32(fds_linux[0], fds[0]);
      Write32(fds_linux[1], fds[1]);
      unassert(!CopyToUserWrite(m, pipefds_addr, fds_linux, sizeof(fds_linux)));
    }
  }
  if (flags) UNLOCK(&m->system->exec_lock);
  return rc;
}

static u32 LoadAddrSize(struct Machine *m, i64 asa) {
  const u8 *p;
  if (asa && (p = (const u8 *)SchlepR(m, asa, 4))) {
    return Read32(p);
  } else {
    return 0;
  }
}

static int StoreAddrSize(struct Machine *m, i64 asa, socklen_t len) {
  u8 buf[4];
  if (!asa) return 0;
  Write32(buf, len);
  return CopyToUserWrite(m, asa, buf, sizeof(buf));
}

static int LoadSockaddr(struct Machine *m, i64 sockaddr_addr, u32 sockaddr_size,
                        struct sockaddr_storage *out_sockaddr) {
  const struct sockaddr_linux *sockaddr_linux;
  if ((sockaddr_linux = (const struct sockaddr_linux *)SchlepR(
           m, sockaddr_addr, sockaddr_size))) {
    return XlatSockaddrToHost(out_sockaddr, sockaddr_linux, sockaddr_size);
  } else {
    return -1;
  }
}

static int CheckSockaddr(struct Machine *m, i64 sockaddr_addr,
                         i64 sockaddr_size_addr) {
  const u8 *size;
  if (!sockaddr_size_addr) return 0;
  if (!(size = (const u8 *)SchlepRW(m, sockaddr_size_addr, 4))) return -1;
  if ((i32)Read32(size) < 0) return einval();
  return 0;
}

static int StoreSockaddr(struct Machine *m, i64 sockaddr_addr,
                         i64 sockaddr_size_addr, const struct sockaddr *sa,
                         socklen_t salen) {
  int got;
  u32 avail;
  struct sockaddr_storage_linux ss;
  if (!sockaddr_addr) return 0;
  if (!sockaddr_size_addr) return 0;
  avail = LoadAddrSize(m, sockaddr_size_addr);
  if ((got = XlatSockaddrToLinux(&ss, sa, salen)) == -1) return -1;
  if (StoreAddrSize(m, sockaddr_size_addr, got) == -1) return -1;
  return CopyToUserWrite(m, sockaddr_addr, &ss, MIN(got, avail));
}

static int SysSocketName(struct Machine *m, i32 fildes, i64 sockaddr_addr,
                         i64 sockaddr_size_addr,
                         int SocketName(int, struct sockaddr *, socklen_t *)) {
  int rc;
  socklen_t addrlen;
  struct sockaddr_storage addr;
  addrlen = sizeof(addr);
  rc = SocketName(OwcSysFdToVfs(m, fildes), (struct sockaddr *)&addr,
                  &addrlen);
  if (rc != -1) {
    if (StoreSockaddr(m, sockaddr_addr, sockaddr_size_addr,
                      (struct sockaddr *)&addr, addrlen) == -1) {
      rc = -1;
    }
  }
  return rc;
}

static int SysGetsockname(struct Machine *m, int fd, i64 aa, i64 asa) {
  return SysSocketName(m, fd, aa, asa, VfsGetsockname);
}

static int SysGetpeername(struct Machine *m, int fd, i64 aa, i64 asa) {
  return SysSocketName(m, fd, aa, asa, VfsGetpeername);
}

static int GetNoRestart(struct Machine *m, int fildes, bool *norestart) {
  struct Fd *fd;
  LOCK(&m->system->fds.lock);
  if ((fd = GetFd(&m->system->fds, fildes))) {
    *norestart = fd->norestart;
  }
  UNLOCK(&m->system->fds.lock);
  if (!fd) return ebadf();
  return 0;
}

static int SysAccept4(struct Machine *m, i32 fildes, i64 sockaddr_addr,
                      i64 sockaddr_size_addr, i32 flags) {
  struct Fd *fd;
  socklen_t addrlen;
  bool restartable = false;
  int lim, newfd, socktype;
  struct sockaddr_storage addr;
  if (flags & ~(SOCK_CLOEXEC_LINUX | SOCK_NONBLOCK_LINUX)) return einval();
  LOCK(&m->system->fds.lock);
  if ((fd = GetFd(&m->system->fds, fildes))) {
    socktype = fd->socktype;
    restartable = !fd->norestart;
  }
  UNLOCK(&m->system->fds.lock);
  if (!fd) {
    return -1;
  }
  if (!socktype) {
    errno = ENOTSOCK;
    return -1;
  }
  if (socktype != SOCK_STREAM) {
    // POSIX.1 and Linux require EOPNOTSUPP when called on a file
    // descriptor that doesn't support accepting, i.e. SOCK_STREAM,
    // but FreeBSD incorrectly returns EINVAL.
    return eopnotsupp();
  }
  if (!(lim = GetFileDescriptorLimit(m->system))) return emfile();
  addrlen = sizeof(addr);
  INTERRUPTIBLE(restartable,
                newfd = VfsAccept(OwcSysFdToVfs(m, fildes),
                                  (struct sockaddr *)&addr, &addrlen));
  if (newfd != -1) {
    if (newfd >= lim) {
      VfsClose(newfd);
      newfd = emfile();
    } else {
      FixupSock(newfd, flags);
      LOCK(&m->system->fds.lock);
#ifdef OWC_WASM
      {
        int guestfd = newfd;
        struct Fd *acceptfd = 0;
        if (OwcGuestFdNumberUsedLocked(&m->system->fds, newfd)) {
          guestfd = OwcGuestFindFreeFdLocked(m->system, 0);
        }
        if (guestfd == -1 || !(fd = GetFd(&m->system->fds, fildes)) ||
            !(acceptfd = ForkFd(&m->system->fds, fd, guestfd,
                                O_RDWR |
                                    (flags & SOCK_CLOEXEC_LINUX ? O_CLOEXEC
                                                                : 0) |
                                    (flags & SOCK_NONBLOCK_LINUX ? O_NDELAY
                                                                 : 0)))) {
          VfsClose(newfd);
          newfd = -1;
        } else {
          acceptfd->fildes = newfd;
          newfd = guestfd;
        }
      }
#else
      if (!(fd = GetFd(&m->system->fds, fildes)) ||
          !ForkFd(&m->system->fds, fd, newfd,
                  O_RDWR | (flags & SOCK_CLOEXEC_LINUX ? O_CLOEXEC : 0) |
                      (flags & SOCK_NONBLOCK_LINUX ? O_NDELAY : 0))) {
        VfsClose(newfd);
        newfd = -1;
      }
#endif
      UNLOCK(&m->system->fds.lock);
      if (newfd != -1) {
        StoreSockaddr(m, sockaddr_addr, sockaddr_size_addr,
                      (struct sockaddr *)&addr, addrlen);
      }
    }
  }
  return newfd;
}

static int XlatSendFlags(int flags, int socktype) {
  int supported, hostflags;
  supported = MSG_OOB_LINUX |        //
              MSG_DONTROUTE_LINUX |  //
              MSG_NOSIGNAL_LINUX |   //
#ifdef MSG_EOR
              MSG_EOR_LINUX |
#endif
              MSG_DONTWAIT_LINUX;
  if (flags & ~supported) {
    LOGF("unsupported %s flags %#x", "send", flags & ~supported);
    return einval();
  }
  hostflags = 0;
  if (flags & MSG_OOB_LINUX) {
    if (socktype != SOCK_STREAM) {
      return eopnotsupp();
    }
    hostflags |= MSG_OOB;
  }
  if (flags & MSG_DONTROUTE_LINUX) hostflags |= MSG_DONTROUTE;
  if (flags & MSG_DONTWAIT_LINUX) hostflags |= MSG_DONTWAIT;
#ifdef MSG_EOR
  if (flags & MSG_EOR_LINUX) hostflags |= MSG_EOR;
#endif
  return hostflags;
}

static int XlatRecvFlags(int flags) {
  int supported, hostflags;
  supported = MSG_OOB_LINUX |    //
              MSG_PEEK_LINUX |   //
              MSG_TRUNC_LINUX |  //
#ifndef DISABLE_NONPOSIX
              MSG_DONTWAIT_LINUX |      //
              MSG_CMSG_CLOEXEC_LINUX |  //
#endif
              MSG_WAITALL_LINUX;
  if (flags & ~supported) {
    LOGF("unsupported %s flags %#x", "recv", flags & ~supported);
    return einval();
  }
  hostflags = 0;
  if (flags & MSG_OOB_LINUX) hostflags |= MSG_OOB;
  if (flags & MSG_PEEK_LINUX) hostflags |= MSG_PEEK;
  if (flags & MSG_TRUNC_LINUX) hostflags |= MSG_TRUNC;
  if (flags & MSG_WAITALL_LINUX) hostflags |= MSG_WAITALL;
  if (flags & MSG_DONTWAIT_LINUX) hostflags |= MSG_DONTWAIT;
#ifdef MSG_CMSG_CLOEXEC
  if (flags & MSG_CMSG_CLOEXEC_LINUX) hostflags |= MSG_CMSG_CLOEXEC;
#endif
  return hostflags;
}

static int UnXlatMsgFlags(int flags) {
  int guestflags = 0;
  if (flags & MSG_OOB) {
    guestflags |= MSG_OOB_LINUX;
    flags &= ~MSG_OOB;
  }
  if (flags & MSG_PEEK) {
    guestflags |= MSG_PEEK_LINUX;
    flags &= ~MSG_PEEK;
  }
  if (flags & MSG_TRUNC) {
    guestflags |= MSG_TRUNC_LINUX;
    flags &= ~MSG_TRUNC;
  }
  if (flags & MSG_CTRUNC) {
    guestflags |= MSG_CTRUNC_LINUX;
    flags &= ~MSG_CTRUNC;
  }
  if (flags & MSG_WAITALL) {
    guestflags |= MSG_WAITALL_LINUX;
    flags &= ~MSG_WAITALL;
  }
  if (flags & MSG_DONTROUTE) {
    guestflags |= MSG_DONTROUTE_LINUX;
    flags &= ~MSG_DONTROUTE;
  }
#ifdef MSG_EOR
  if (flags & MSG_EOR) {
    guestflags |= MSG_EOR_LINUX;
    flags &= ~MSG_EOR;
  }
#endif
#ifdef MSG_CMSG_CLOEXEC
#ifndef DISABLE_NONPOSIX
  if (flags & MSG_CMSG_CLOEXEC) {
    guestflags |= MSG_CMSG_CLOEXEC_LINUX;
    flags &= ~MSG_CMSG_CLOEXEC;
  }
#endif
#endif
  if (flags) {
    LOGF("unsupported %s flags %#x", "msg", flags);
  }
  return guestflags;
}

// we need to handle any shutdown via pipeline explicitly
// because blink always puts SIGPIPE in the SIG_IGN state
static i64 HandleSigpipe(struct Machine *m, i64 rc, int flags) {
#ifndef __linux
  // TODO(jart): Should we just intercept shutdown() state instead?
  if (rc == -1 && errno == ENOTCONN) {
    errno = EPIPE;
  }
#endif
  if (rc == -1 && errno == EPIPE &&
      !((flags & MSG_NOSIGNAL_LINUX) ||
        (m->sigmask & ((u64)1 << (SIGPIPE_LINUX - 1))))) {
    LOCK(&m->system->sig_lock);
    switch (Read64(m->system->hands[SIGPIPE_LINUX - 1].handler)) {
      case SIG_IGN_LINUX:
        break;
      case SIG_DFL_LINUX:
        TerminateSignal(m, SIGPIPE_LINUX, 0);
        errno = EPIPE;
        break;
      default:
        m->interrupted = true;
        Put64(m->ax, -EPIPE_LINUX);
        DeliverSignal(m, SIGPIPE_LINUX, SI_KERNEL_LINUX);
        break;
    }
    UNLOCK(&m->system->sig_lock);
  }
  return rc;
}

static bool IsSockAddrEmpty(const struct sockaddr *sa) {
  return (sa->sa_family == AF_INET &&
          !((const struct sockaddr_in *)sa)->sin_addr.s_addr) ||
         (sa->sa_family == AF_INET6 &&
          !Read64(((u8 *)&((struct sockaddr_in6 *)sa)->sin6_addr) + 0) &&
          !Read64(((u8 *)&((struct sockaddr_in6 *)sa)->sin6_addr) + 8));
}

// Operating systems like Linux let you sendmsg(buf, dest=0.0.0.0) where
// the empty destination address implies the source address. Other OSes,
// e.g. OpenBSD, do not implement this behavior. See also this Stack
// Exchange question: https://unix.stackexchange.com/a/419881/451352
static void EnsureSockAddrHasDestination(struct Machine *m, int fildes,
                                         struct sockaddr_storage *ss) {
#ifndef HAVE_SENDTO_ZERO
  struct Fd *fd;
  if (!IsSockAddrEmpty((const struct sockaddr *)ss)) return;
  LOCK(&m->system->fds.lock);
  if ((fd = GetFd(&m->system->fds, fildes))) {
    if (ss->ss_family == fd->saddr.sa.sa_family) {
      if (ss->ss_family == AF_INET) {
        memcpy(&((struct sockaddr_in *)ss)->sin_addr, &fd->saddr.sin.sin_addr,
               sizeof(fd->saddr.sin.sin_addr));
      } else if (ss->ss_family == AF_INET6) {
        memcpy(&((struct sockaddr_in6 *)ss)->sin6_addr,
               &fd->saddr.sin6.sin6_addr, sizeof(fd->saddr.sin6.sin6_addr));
      } else {
        unassert(!"inconsistent code");
        __builtin_unreachable();
      }
    } else if (ss->ss_family == AF_INET) {
      // if we do socket() followed by connect(0.0.0.0) assume 127.0.0.1
      ((struct sockaddr_in *)ss)->sin_addr.s_addr =
          Read32((const u8 *)"\177\0\0\1");
    }
  }
  UNLOCK(&m->system->fds.lock);
#endif
}

static i64 SysSendto(struct Machine *m,  //
                     i32 fildes,         //
                     i64 bufaddr,        //
                     u64 buflen,         //
                     i32 flags,          //
                     i64 sockaddr_addr,  //
                     i32 sockaddr_size) {
  ssize_t rc;
  int socktype;
  struct Fd *fd;
  struct Iovs iv;
  bool norestart;
  struct msghdr msg;
  int len, hostflags;
  struct sockaddr_storage ss;
  LOCK(&m->system->fds.lock);
  if ((fd = GetFd(&m->system->fds, fildes))) {
    socktype = fd->socktype;
    norestart = fd->norestart;
  } else {
    socktype = 0;
    norestart = false;
  }
  UNLOCK(&m->system->fds.lock);
  if (!fd) return ebadf();
  if (sockaddr_size < 0) return einval();
  if ((hostflags = XlatSendFlags(flags, socktype)) == -1) return -1;
  memset(&msg, 0, sizeof(msg));
  // "If sendto() is used on a connection-mode socket, the arguments
  // dest_addr and addrlen are ignored." ──Quoth the Linux Programmer's
  // Manual § send(2). However FreeBSD behaves differently.
  if (socktype != SOCK_STREAM && sockaddr_size) {
    if ((len = LoadSockaddr(m, sockaddr_addr, sockaddr_size, &ss)) != -1) {
      msg.msg_namelen = len;
      EnsureSockAddrHasDestination(m, fildes, &ss);
    } else {
      return -1;
    }
    msg.msg_name = &ss;
  }
  InitIovs(&iv);
  if ((rc = AppendIovsReal(m, &iv, bufaddr, buflen, PROT_READ)) != -1) {
    msg.msg_iov = iv.p;
    msg.msg_iovlen = iv.i;
    INTERRUPTIBLE(!norestart, rc = VfsSendmsg(OwcSysFdToVfs(m, fildes), &msg, hostflags));
  }
  FreeIovs(&iv);
  return HandleSigpipe(m, rc, flags);
}

static i64 SysRecvfrom(struct Machine *m,  //
                       i32 fildes,         //
                       i64 bufaddr,        //
                       u64 buflen,         //
                       i32 flags,          //
                       i64 sockaddr_addr,  //
                       i64 sockaddr_size_addr) {
  ssize_t rc;
  int hostflags;
  struct Iovs iv;
  struct msghdr msg;
  bool norestart = false;
  struct sockaddr_storage addr;
  if ((hostflags = XlatRecvFlags(flags)) == -1) return -1;
  if (GetNoRestart(m, fildes, &norestart) == -1) return -1;
  if (CheckSockaddr(m, sockaddr_addr, sockaddr_size_addr) == -1) return -1;
  memset(&msg, 0, sizeof(msg));
  if (sockaddr_addr && sockaddr_size_addr) {
    msg.msg_name = &addr;
    msg.msg_namelen = sizeof(addr);
  }
  InitIovs(&iv);
  if ((rc = AppendIovsReal(m, &iv, bufaddr, buflen, PROT_WRITE)) != -1) {
    msg.msg_iov = iv.p;
    msg.msg_iovlen = iv.i;
    INTERRUPTIBLE(!norestart, rc = VfsRecvmsg(OwcSysFdToVfs(m, fildes), &msg, hostflags));
    if (rc != -1) {
      StoreSockaddr(m, sockaddr_addr, sockaddr_size_addr,
                    (struct sockaddr *)msg.msg_name, msg.msg_namelen);
    }
  }
  FreeIovs(&iv);
  return rc;
}

static i64 SysSendmsg(struct Machine *m, i32 fildes, i64 msgaddr, i32 flags) {
  i32 len;
  u64 iovlen;
  ssize_t rc;
  i64 iovaddr;
  int socktype;
  struct Fd *fd;
  struct Iovs iv;
  bool norestart;
  struct msghdr msg;
  struct sockaddr_storage ss;
  const struct msghdr_linux *gm;
  LOCK(&m->system->fds.lock);
  if ((fd = GetFd(&m->system->fds, fildes))) {
    socktype = fd->socktype;
    norestart = fd->norestart;
  } else {
    socktype = 0;
    norestart = false;
  }
  UNLOCK(&m->system->fds.lock);
  if (!fd) return ebadf();
  if ((flags = XlatSendFlags(flags, socktype)) == -1) return -1;
  if (!(gm = (const struct msghdr_linux *)SchlepR(m, msgaddr, sizeof(*gm)))) {
    return -1;
  }
  memset(&msg, 0, sizeof(msg));
  if (socktype != SOCK_STREAM && (len = Read32(gm->namelen)) > 0) {
    if ((len = LoadSockaddr(m, Read64(gm->name), len, &ss)) == -1) {
      return -1;
    }
    EnsureSockAddrHasDestination(m, fildes, &ss);
    msg.msg_name = &ss;
    msg.msg_namelen = len;
  }
#ifndef DISABLE_ANCILLARY
  if (SendAncillary(m, &msg, gm) == -1) {
    return -1;
  }
#else
  if (Read64(gm->controllen)) {
    LOGF("ancillary support disabled");
    return einval();
  }
#endif
  iovaddr = Read64(gm->iov);
  iovlen = Read64(gm->iovlen);
  if (!iovlen || iovlen > IOV_MAX_LINUX) {
    errno = EMSGSIZE;
    return -1;
  }
  InitIovs(&iv);
  if ((rc = AppendIovsGuest(m, &iv, iovaddr, iovlen, PROT_READ)) != -1) {
    msg.msg_iov = iv.p;
    msg.msg_iovlen = iv.i;
    INTERRUPTIBLE(!norestart, rc = VfsSendmsg(OwcSysFdToVfs(m, fildes), &msg, flags));
  }
  FreeIovs(&iv);
  return HandleSigpipe(m, rc, flags);
}

static i64 SysRecvmsgImpl(struct Machine *m, i32 fildes, i64 msgaddr,
                          i32 flags, bool park) {
  i32 linuxflags = flags;
  ssize_t rc;
  u64 iovlen;
  i64 iovaddr;
  struct Iovs iv;
  struct msghdr msg;
  bool norestart = false;
#ifdef OWC_WASM
  bool nonblock = false;
  struct Fd *fd;
#endif
  struct msghdr_linux gm;
  struct sockaddr_storage addr;
  if ((flags = XlatRecvFlags(flags)) == -1) return -1;
  if (GetNoRestart(m, fildes, &norestart) == -1) return -1;
#ifdef OWC_WASM
  LOCK(&m->system->fds.lock);
  if ((fd = GetFd(&m->system->fds, fildes))) {
    nonblock = (FdOflags(fd) & O_NDELAY) != 0;
  }
  UNLOCK(&m->system->fds.lock);
  if (!fd) return ebadf();
#endif
  if (CopyFromUserRead(m, &gm, msgaddr, sizeof(gm)) == -1) return -1;
  memset(&msg, 0, sizeof(msg));
  iovaddr = Read64(gm.iov);
  iovlen = Read64(gm.iovlen);
  if (!iovlen || iovlen > IOV_MAX_LINUX) {
    errno = EMSGSIZE;
    return -1;
  }
  if (Read64(gm.controllen)) {
#ifndef DISABLE_ANCILLARY
    msg.msg_control = AddToFreeList(m, calloc(1, kMaxAncillary));
    msg.msg_controllen = kMaxAncillary;
#else
    LOGF("ancillary support disabled");
    return einval();
#endif
  }
  InitIovs(&iv);
  if ((rc = AppendIovsGuest(m, &iv, iovaddr, iovlen, PROT_WRITE)) != -1) {
    msg.msg_iov = iv.p;
    msg.msg_iovlen = iv.i;
    if (Read64(gm.name)) {
      memset(&addr, 0, sizeof(addr));
      msg.msg_name = &addr;
      msg.msg_namelen = sizeof(addr);
    }
    INTERRUPTIBLE(!norestart, rc = VfsRecvmsg(OwcSysFdToVfs(m, fildes), &msg, flags));
    if (rc != -1) {
      Write32(gm.flags, UnXlatMsgFlags(msg.msg_flags));
      unassert(CopyToUserWrite(m, msgaddr, &gm, sizeof(gm)) != -1);
#ifndef DISABLE_ANCILLARY
      if (ReceiveAncillary(m, &gm, &msg, flags) == -1) {
        return -1;
      }
#endif
      if (Read64(gm.name)) {
        StoreSockaddr(m, Read64(gm.name),
                      msgaddr + offsetof(struct msghdr_linux, namelen),
                      (struct sockaddr *)&addr, msg.msg_namelen);
      }
    }
  }
  FreeIovs(&iv);
#ifdef OWC_WASM
  if (park && rc == -1 && errno == EAGAIN && !nonblock &&
      !(flags & MSG_DONTWAIT) && OwcSchedIsActive()) {
    return OwcSchedRecvmsgWait(m, fildes, msgaddr, linuxflags);
  }
#endif
  return rc;
}

static i64 SysRecvmsg(struct Machine *m, i32 fildes, i64 msgaddr, i32 flags) {
  return SysRecvmsgImpl(m, fildes, msgaddr, flags, true);
}

#ifdef OWC_WASM
int OwcRecvmsgFinishWait(struct Machine *m, int fildes, i64 msgaddr,
                         int flags, i64 *out_rc) {
  i64 rc = SysRecvmsgImpl(m, fildes, msgaddr, flags, false);
  if (rc == -1 && errno == EAGAIN) return 0;
  *out_rc = rc == -1 ? -(XlatErrno(errno) & 0xfff) : rc;
  return 1;
}
#endif

static i64 SysSendmmsg(struct Machine *m, i32 fildes, i64 msgsaddr, u32 msgcnt,
                       i32 flags) {
  u32 i;
  i64 rc;
  u8 word[4];
  const struct mmsghdr_linux *msgs;
  if (!(msgs = (const struct mmsghdr_linux *)SchlepRW(
            m, msgsaddr, msgcnt * sizeof(*msgs)))) {
    return -1;
  }
  for (i = 0; i < msgcnt; ++i) {
    if ((rc = SysSendmsg(m, fildes, msgsaddr + i * sizeof(*msgs), flags)) !=
        -1) {
      Write32(word, rc);
      unassert(CopyToUserWrite(m,
                               msgsaddr + i * sizeof(*msgs) +
                                   offsetof(struct mmsghdr_linux, len),
                               word, 4) != -1);
    } else {
      if (!i) return -1;
      if (errno == EINTR || errno == EWOULDBLOCK) break;
      LOGF("%s raised %s after doing work", "sendmmsg",
           DescribeHostErrno(errno));
      break;
    }
  }
  return i;
}

static i64 SysRecvmmsg(struct Machine *m, i32 fildes, i64 msgsaddr, u32 msgcnt,
                       i32 flags, i64 timeoutaddr) {
  u32 i;
  i64 rc;
  u8 word[4];
  i32 flags2;
  struct timespec_linux gt;
  const struct mmsghdr_linux *msgs;
  struct timespec ts, now, remain, deadline = {0};
  if (!(msgs = (const struct mmsghdr_linux *)SchlepRW(
            m, msgsaddr, msgcnt * sizeof(*msgs)))) {
    return -1;
  }
  if (timeoutaddr) {
    if (LoadTimespecR(m, timeoutaddr, &ts) == -1) return -1;
    deadline = AddTime(GetTime(), ts);
  }
  for (i = 0; i < msgcnt; ++i) {
    flags2 = flags & ~MSG_WAITFORONE_LINUX;
    if ((flags & MSG_WAITFORONE_LINUX) && i) {
      flags2 |= MSG_DONTWAIT_LINUX;
    }
    if ((rc = SysRecvmsg(m, fildes, msgsaddr + i * sizeof(*msgs), flags2)) !=
        -1) {
      Write32(word, rc);
      unassert(CopyToUserWrite(m,
                               msgsaddr + i * sizeof(*msgs) +
                                   offsetof(struct mmsghdr_linux, len),
                               word, 4) != -1);
    } else {
      if (!i) return -1;
      if (errno == EAGAIN || errno == EWOULDBLOCK) break;
      // If an error occurs after at least one message has been
      // received, the call succeeds, and returns the number of messages
      // received. The error code is expected to be returned on a
      // subsequent call to recvmmsg(). In the current implementation,
      // however, the error code can be overwritten in the meantime by
      // an unrelated network event on a socket, for example an incoming
      // ICMP packet. ──Quoth the Linux Programmer's Manual § recvmmsg()
      LOGF("%s raised %s after doing work", "recvmmsg",
           DescribeHostErrno(errno));
      break;
    }
    // The timeout argument does not work as intended. The timeout is
    // checked only after the receipt of each datagram, so that if up to
    // vlen-1 datagrams are received before the timeout expires, but
    // then no further datagrams are received, the call will block
    // forever. ──Quoth the Linux Programmer's Manual § recvmmsg()
    if (timeoutaddr && CompareTime(GetTime(), deadline) >= 0) {
      break;
    }
  }
  if (timeoutaddr) {
    now = GetTime();
    if (CompareTime(now, deadline) >= 0) {
      remain = GetZeroTime();
    } else {
      remain = SubtractTime(deadline, now);
    }
    Write64(gt.sec, remain.tv_sec);
    Write64(gt.nsec, remain.tv_nsec);
    CopyToUserWrite(m, timeoutaddr, &gt, sizeof(gt));
  }
  return i;
}

static int SysConnectBind(struct Machine *m, i32 fildes, i64 sockaddr_addr,
                          u32 sockaddr_size,
                          int impl(int, const struct sockaddr *, socklen_t)) {
  int rc, len;
  struct Fd *fd;
  socklen_t addrlen;
  bool norestart = false;
  struct sockaddr_storage addr;
  if (GetNoRestart(m, fildes, &norestart) == -1) return -1;
  if ((len = LoadSockaddr(m, sockaddr_addr, sockaddr_size, &addr)) != -1) {
    addrlen = len;
    if (impl == VfsConnect) {
      EnsureSockAddrHasDestination(m, fildes, &addr);
    }
  } else {
    return -1;
  }
  INTERRUPTIBLE(!norestart, (rc = impl(OwcSysFdToVfs(m, fildes),
                                       (const struct sockaddr *)&addr,
                                       addrlen)));
  if (rc != -1 && impl == VfsBind) {
    LOCK(&m->system->fds.lock);
    if ((fd = GetFd(&m->system->fds, fildes))) {
      memcpy(&fd->saddr, &addr, sizeof(fd->saddr));
    }
    UNLOCK(&m->system->fds.lock);
  }
  return rc;
}

static int SysBind(struct Machine *m, int fd, i64 aa, u32 as) {
  return SysConnectBind(m, fd, aa, as, VfsBind);
}

static int SysConnect(struct Machine *m, int fd, i64 aa, u32 as) {
  return SysConnectBind(m, fd, aa, as, VfsConnect);
}

static int UnXlatSocketType(int x) {
  if (x == SOCK_STREAM) return SOCK_STREAM_LINUX;
  if (x == SOCK_DGRAM) return SOCK_DGRAM_LINUX;
  LOGF("%s %d not supported yet", "socket type", x);
  return einval();
}

static int GetsockoptInt32(struct Machine *m, i32 fd, int level, int optname,
                           i64 optvaladdr, i64 optvalsizeaddr, int xlat(int)) {
  u8 *psize;
  u8 gval[4];
  int rc, val;
  socklen_t optvalsize;
  u32 optvalsize_linux;
  if (!(psize = (u8 *)SchlepRW(m, optvalsizeaddr, 4))) return -1;
  optvalsize_linux = Read32(psize);
  if (!IsValidMemory(m, optvaladdr, optvalsize_linux, PROT_WRITE)) return -1;
  optvalsize = sizeof(val);
  if ((rc = VfsGetsockopt(OwcSysFdToVfs(m, fd), level, optname, &val,
                          &optvalsize)) != -1) {
    if ((val = xlat(val)) == -1) return -1;
    Write32(gval, val);
    CopyToUserWrite(m, optvaladdr, &gval, MIN(sizeof(gval), optvalsize_linux));
    Write32(psize, sizeof(gval));
  }
  return rc;
}

static int SetsockoptLinger(struct Machine *m, i32 fildes, i64 optvaladdr,
                            u32 optvalsize) {
  struct linger hl;
  const struct linger_linux *gl;
  if (optvalsize < sizeof(*gl)) return einval();
  if (!(gl =
            (const struct linger_linux *)SchlepR(m, optvaladdr, sizeof(*gl)))) {
    return -1;
  }
  hl.l_onoff = (i32)Read32(gl->onoff);
  hl.l_linger = (i32)Read32(gl->linger);
  return VfsSetsockopt(OwcSysFdToVfs(m, fildes), SOL_SOCKET, SO_LINGER_,
                       &hl, sizeof(hl));
}

static int GetsockoptLinger(struct Machine *m, i32 fd, i64 optvaladdr,
                            i64 optvalsizeaddr) {
  int rc;
  u8 *psize;
  struct linger hl;
  socklen_t optvalsize;
  u32 optvalsize_linux;
  struct linger_linux gl;
  if (!(psize = (u8 *)SchlepRW(m, optvalsizeaddr, 4))) return -1;
  optvalsize_linux = Read32(psize);
  if (!IsValidMemory(m, optvaladdr, optvalsize_linux, PROT_WRITE)) return -1;
  optvalsize = sizeof(hl);
  if ((rc = VfsGetsockopt(OwcSysFdToVfs(m, fd), SOL_SOCKET, SO_LINGER_,
                          &hl, &optvalsize)) !=
      -1) {
    Write32(gl.onoff, hl.l_onoff);
    Write32(gl.linger, hl.l_linger);
    CopyToUserWrite(m, optvaladdr, &gl, MIN(sizeof(gl), optvalsize_linux));
    Write32(psize, sizeof(gl));
  }
  return rc;
}

#ifdef OWC_WASM
static int OwcValidateSocketFd(struct Machine *m, int fildes, int *socktype) {
  int type;
  bool found;
  struct Fd *fd;
  found = false;
  type = 0;
  LOCK(&m->system->fds.lock);
  if ((fd = GetFd(&m->system->fds, fildes))) {
    found = true;
    type = fd->socktype;
  }
  UNLOCK(&m->system->fds.lock);
  if (!found) return ebadf();
  if (!type) {
    errno = ENOTSOCK;
    return -1;
  }
  if (socktype) *socktype = type;
  return 0;
}

static bool OwcIsSyntheticSockopt(i32 level, i32 optname) {
  switch (level) {
    case SOL_SOCKET_LINUX:
      switch (optname) {
        case SO_DEBUG_LINUX:
        case SO_REUSEADDR_LINUX:
        case SO_DONTROUTE_LINUX:
        case SO_SNDBUF_LINUX:
        case SO_RCVBUF_LINUX:
        case SO_BROADCAST_LINUX:
        case SO_KEEPALIVE_LINUX:
        case SO_LINGER_LINUX:
        case SO_REUSEPORT_LINUX:
        case SO_RCVLOWAT_LINUX:
        case SO_SNDLOWAT_LINUX:
        case SO_RCVTIMEO_LINUX:
        case SO_SNDTIMEO_LINUX:
        case SO_TYPE_LINUX:
        case SO_ERROR_LINUX:
        case 17: /* SO_PEERCRED_LINUX */
          return true;
        default:
          return false;
      }
    case SOL_IP_LINUX:
      switch (optname) {
        case IP_TOS_LINUX:
        case IP_TTL_LINUX:
        case IP_HDRINCL_LINUX:
        case IP_OPTIONS_LINUX:
        case IP_RETOPTS_LINUX:
        case IP_RECVERR_LINUX:
        case IP_RECVTTL_LINUX:
        case OWC_IP_MTU_LINUX:
          return true;
        default:
          return false;
      }
    case SOL_IPV6_LINUX:
      switch (optname) {
        case IPV6_RECVERR_LINUX:
        case OWC_IPV6_V6ONLY_LINUX:
          return true;
        default:
          return false;
      }
    case SOL_TCP_LINUX:
      switch (optname) {
        case TCP_NODELAY_LINUX:
        case TCP_MAXSEG_LINUX:
        case TCP_CORK_LINUX:
        case TCP_KEEPIDLE_LINUX:
        case TCP_KEEPINTVL_LINUX:
        case TCP_KEEPCNT_LINUX:
        case TCP_SYNCNT_LINUX:
        case TCP_DEFER_ACCEPT_LINUX:
        case TCP_WINDOW_CLAMP_LINUX:
        case TCP_FASTOPEN_LINUX:
        case TCP_NOTSENT_LOWAT_LINUX:
        case TCP_FASTOPEN_CONNECT_LINUX:
        case TCP_QUICKACK_LINUX:
        case TCP_SAVE_SYN_LINUX:
          return true;
        default:
          return false;
      }
    default:
      return false;
  }
}

static bool OwcSockoptNeedsLinger(i32 level, i32 optname) {
  return level == SOL_SOCKET_LINUX && optname == SO_LINGER_LINUX;
}

static bool OwcSockoptNeedsTimeval(i32 level, i32 optname) {
  return level == SOL_SOCKET_LINUX &&
         (optname == SO_RCVTIMEO_LINUX || optname == SO_SNDTIMEO_LINUX);
}

static int OwcSockoptDefaultInt(i32 level, i32 optname, int socktype) {
  if (level == SOL_SOCKET_LINUX) {
    switch (optname) {
      case SO_TYPE_LINUX:
        return UnXlatSocketType(socktype);
      case SO_ERROR_LINUX:
        return 0;
      case SO_SNDBUF_LINUX:
      case SO_RCVBUF_LINUX:
        return 131072;
      case SO_RCVLOWAT_LINUX:
      case SO_SNDLOWAT_LINUX:
        return 1;
      default:
        return 0;
    }
  }
  if (level == SOL_IP_LINUX) {
    switch (optname) {
      case IP_TTL_LINUX:
        return 64;
      case OWC_IP_MTU_LINUX:
        return 1500;
      default:
        return 0;
    }
  }
  if (level == SOL_TCP_LINUX) {
    switch (optname) {
      case TCP_MAXSEG_LINUX:
        return 1460;
      case TCP_KEEPIDLE_LINUX:
        return 7200;
      case TCP_KEEPINTVL_LINUX:
        return 75;
      case TCP_KEEPCNT_LINUX:
        return 9;
      case TCP_SYNCNT_LINUX:
        return 6;
      default:
        return 0;
    }
  }
  return 0;
}

static int OwcCopySockopt(struct Machine *m, i64 optvaladdr,
                          i64 optvalsizeaddr, void *val, u32 valsize) {
  u8 *psize;
  u32 cap;
  if (!(psize = (u8 *)SchlepRW(m, optvalsizeaddr, 4))) return -1;
  cap = Read32(psize);
  if (cap > 256) return einval();
  if (!IsValidMemory(m, optvaladdr, cap, PROT_WRITE)) return -1;
  if (CopyToUserWrite(m, optvaladdr, val, MIN(cap, valsize)) == -1) return -1;
  Write32(psize, valsize);
  return 0;
}

static int OwcSetsockopt(struct Machine *m, i32 fildes, i32 level,
                         i32 optname, i64 optvaladdr, u32 optvalsize) {
  const void *optval;
  if (!OwcIsSyntheticSockopt(level, optname)) return einval();
  if (optvalsize > 256) return einval();
  if (OwcValidateSocketFd(m, fildes, 0) == -1) return -1;
  if (OwcSockoptNeedsLinger(level, optname)) {
    if (optvalsize < sizeof(struct linger_linux)) return einval();
  } else if (OwcSockoptNeedsTimeval(level, optname)) {
    if (optvalsize && optvalsize < 4) return einval();
  } else if (optvalsize < 4) {
    return einval();
  }
  if (!(optval = SchlepR(m, optvaladdr, optvalsize))) return -1;
  if (level == SOL_SOCKET_LINUX && optname == SO_RCVTIMEO_LINUX &&
      optvalsize >= 4) {
    struct Fd *fd;
    LOCK(&m->system->fds.lock);
    if ((fd = GetFd(&m->system->fds, fildes))) {
      fd->norestart = !!Read32((const u8 *)optval);
    }
    UNLOCK(&m->system->fds.lock);
  }
  return 0;
}

static int OwcGetsockopt(struct Machine *m, i32 fildes, i32 level,
                         i32 optname, i64 optvaladdr, i64 optvalsizeaddr) {
  int val;
  int socktype;
  u8 word[4];
  struct linger_linux linger;
  struct timeval_linux tv;
  if (level == SOL_SOCKET_LINUX && optname == 17) {
    struct {
      i32 pid;
      u32 uid;
      u32 gid;
    } cred = {OwcImportGetpid(), 0, 0};
    if (OwcValidateSocketFd(m, fildes, &socktype) == -1) return -1;
    return OwcCopySockopt(m, optvaladdr, optvalsizeaddr, &cred, sizeof(cred));
  }
  if (!OwcIsSyntheticSockopt(level, optname)) return einval();
  if (OwcValidateSocketFd(m, fildes, &socktype) == -1) return -1;
  if (OwcSockoptNeedsLinger(level, optname)) {
    memset(&linger, 0, sizeof(linger));
    return OwcCopySockopt(m, optvaladdr, optvalsizeaddr, &linger,
                          sizeof(linger));
  }
  if (OwcSockoptNeedsTimeval(level, optname)) {
    memset(&tv, 0, sizeof(tv));
    return OwcCopySockopt(m, optvaladdr, optvalsizeaddr, &tv, sizeof(tv));
  }
  val = OwcSockoptDefaultInt(level, optname, socktype);
  if (val == -1) return -1;
  Write32(word, val);
  return OwcCopySockopt(m, optvaladdr, optvalsizeaddr, word, sizeof(word));
}
#endif

static int SysSetsockopt(struct Machine *m, i32 fildes, i32 level, i32 optname,
                         i64 optvaladdr, u32 optvalsize) {
  int rc;
  void *optval;
  struct Fd *fd;
  int syslevel, sysoptname;
#ifdef OWC_WASM
  if (OwcIsSyntheticSockopt(level, optname)) {
    return OwcSetsockopt(m, fildes, level, optname, optvaladdr, optvalsize);
  }
#endif
  switch (level) {
    case SOL_SOCKET_LINUX:
      switch (optname) {
        case SO_LINGER_LINUX:
          return SetsockoptLinger(m, fildes, optvaladdr, optvalsize);
        default:
          break;
      }
      break;
    default:
      break;
  }
  if (optvalsize > 256) return einval();
  if (XlatSocketLevel(level, &syslevel) == -1) return -1;
  if ((sysoptname = XlatSocketOptname(level, optname)) == -1) return -1;
  if (!(optval = SchlepR(m, optvaladdr, optvalsize))) return -1;
  rc = VfsSetsockopt(OwcSysFdToVfs(m, fildes), syslevel, sysoptname,
                     optval, optvalsize);
  if (rc != -1 &&                      //
      level == SOL_SOCKET_LINUX &&     //
      optname == SO_RCVTIMEO_LINUX &&  //
      optvalsize >= 4) {
    LOCK(&m->system->fds.lock);
    if ((fd = GetFd(&m->system->fds, fildes))) {
      fd->norestart = !!Read32((u8 *)optval);
    }
    UNLOCK(&m->system->fds.lock);
  }
  return rc;
}

static int SysGetsockopt(struct Machine *m, i32 fildes, i32 level, i32 optname,
                         i64 optvaladdr, i64 optvalsizeaddr) {
  int rc;
  void *optval;
  socklen_t optvalsize;
  u8 optvalsize_linux[4];
  int syslevel, sysoptname;
#ifdef OWC_WASM
  if (OwcIsSyntheticSockopt(level, optname)) {
    return OwcGetsockopt(m, fildes, level, optname, optvaladdr,
                         optvalsizeaddr);
  }
#endif
  switch (level) {
    case SOL_SOCKET_LINUX:
      switch (optname) {
        case SO_TYPE_LINUX:
          return GetsockoptInt32(m, fildes, SOL_SOCKET, SO_TYPE, optvaladdr,
                                 optvalsizeaddr, UnXlatSocketType);
        case SO_ERROR_LINUX:
          return GetsockoptInt32(m, fildes, SOL_SOCKET, SO_ERROR, optvaladdr,
                                 optvalsizeaddr, XlatErrno);
        case SO_LINGER_LINUX:
          return GetsockoptLinger(m, fildes, optvaladdr, optvalsizeaddr);
        default:
          break;
      }
      break;
    default:
      break;
  }
  if (XlatSocketLevel(level, &syslevel) == -1) return -1;
  if ((sysoptname = XlatSocketOptname(level, optname)) == -1) return -1;
  if (CopyFromUserRead(m, optvalsize_linux, optvalsizeaddr,
                       sizeof(optvalsize_linux)) == -1) {
    return -1;
  }
  optvalsize = Read32(optvalsize_linux);
  if (optvalsize > 256) return einval();
  if (!(optval = AddToFreeList(m, calloc(1, optvalsize)))) return -1;
  rc = VfsGetsockopt(OwcSysFdToVfs(m, fildes), syslevel, sysoptname,
                     optval, &optvalsize);
  Write32(optvalsize_linux, optvalsize);
  CopyToUserWrite(m, optvaladdr, optval, optvalsize);
  CopyToUserWrite(m, optvalsizeaddr, optvalsize_linux,
                  sizeof(optvalsize_linux));
  return rc;
}

static i64 OwcReadAttempt(struct Machine *m, i32 fildes, i64 addr, u64 size,
                          int *out_oflags) {
  i64 rc;
  int oflags;
  struct Fd *fd;
  struct Iovs iv;
  ssize_t (*readv_impl)(int, const struct iovec *, int);
  if (size > NUMERIC_MAX(size_t)) return eoverflow();
  LOCK(&m->system->fds.lock);
  if ((fd = GetFd(&m->system->fds, fildes))) {
    unassert(fd->cb);
    unassert(readv_impl = fd->cb->readv);
    oflags = FdOflags(fd);
  } else {
    readv_impl = 0;
    oflags = 0;
  }
  UNLOCK(&m->system->fds.lock);
  if (out_oflags) *out_oflags = oflags;
  if (!fd) return -1;
  if ((oflags & O_ACCMODE) == O_WRONLY) return ebadf();
#ifdef OWC_SYNTH_FDS
  if (OwcFdIsEventfdFd(fd)) {
    return OwcSysEventfdRead(m, fildes, addr, size, oflags);
  }
  if (OwcFdIsTimerfdFd(fd)) {
    return OwcSysTimerfdRead(m, fildes, addr, size, oflags);
  }
  if (OwcFdIsSignalfdFd(fd)) {
    return OwcSysSignalfdRead(m, fildes, addr, size, oflags);
  }
  if (OwcFdIsInotifyFd(fd)) {
    return OwcSysInotifyRead(m, fildes, addr, size, oflags);
  }
#endif
  if (size) {
    InitIovs(&iv);
    if ((rc = AppendIovsReal(m, &iv, addr, size, PROT_WRITE)) != -1) {
      RESTARTABLE(rc = readv_impl(fd->fildes, iv.p, iv.i));
      if (rc != -1) SetWriteAddr(m, addr, rc);
    }
    FreeIovs(&iv);
  } else {
    rc = 0;
  }
  return rc;
}

#ifdef OWC_WASM
int OwcReadFinishWait(struct Machine *m, int fildes, i64 addr, u64 size,
                      i64 *out_rc) {
  int oflags;
  i64 rc = OwcReadAttempt(m, fildes, addr, size, &oflags);
  if (rc == -1 && errno == EAGAIN && !(oflags & O_NDELAY)) return 0;
  if (rc == -1) rc = -(XlatErrno(errno) & 0xfff);
  *out_rc = rc;
  return 1;
}

// re-attempts a write that parked in the scheduler (only pty writes park;
// see SysWrite). returns 0 to keep waiting, 1 with *out_rc set otherwise.
int OwcWriteFinishWait(struct Machine *m, int fildes, i64 addr, u64 size,
                       i64 *out_rc) {
  i64 rc;
  int oflags;
  struct Fd *fd;
  struct Iovs iv;
  ssize_t (*writev_impl)(int, const struct iovec *, int);
  LOCK(&m->system->fds.lock);
  if ((fd = GetFd(&m->system->fds, fildes))) {
    unassert(fd->cb);
    writev_impl = fd->cb->writev;
    oflags = FdOflags(fd);
  } else {
    writev_impl = 0;
    oflags = 0;
  }
  UNLOCK(&m->system->fds.lock);
  if (!fd) {
    *out_rc = -EBADF_LINUX;
    return 1;
  }
  if (size) {
    InitIovs(&iv);
    if ((rc = AppendIovsReal(m, &iv, addr, size, PROT_READ)) != -1) {
      rc = writev_impl(fd->fildes, iv.p, iv.i);
      if (rc != -1) SetReadAddr(m, addr, rc);
    }
    FreeIovs(&iv);
  } else {
    rc = 0;
  }
  if (rc == -1 && errno == EAGAIN && !(oflags & O_NDELAY)) return 0;
  if (rc == -1) rc = -(XlatErrno(errno) & 0xfff);
  *out_rc = rc;
  return 1;
}
#endif

static i64 SysRead(struct Machine *m, i32 fildes, i64 addr, u64 size) {
  int oflags;
  i64 rc = OwcReadAttempt(m, fildes, addr, size, &oflags);
#ifdef OWC_WASM
  if (rc == -1 && errno == EAGAIN && !(oflags & O_NDELAY) &&
      OwcSchedIsActive()) {
    return OwcSchedReadWait(m, fildes, addr, size);
  }
#endif
  return rc;
}

static i64 SysWrite(struct Machine *m, i32 fildes, i64 addr, u64 size) {
  i64 rc;
  int oflags;
  struct Fd *fd;
  struct Iovs iv;
  ssize_t (*writev_impl)(int, const struct iovec *, int);
  if (size > NUMERIC_MAX(size_t)) return eoverflow();
  LOCK(&m->system->fds.lock);
  if ((fd = GetFd(&m->system->fds, fildes))) {
    unassert(fd->cb);
    unassert(writev_impl = fd->cb->writev);
    oflags = FdOflags(fd);
  } else {
    writev_impl = 0;
    oflags = 0;
  }
  UNLOCK(&m->system->fds.lock);
  if (!fd) return -1;
  if ((oflags & O_ACCMODE) == O_RDONLY) return ebadf();
#ifdef OWC_SYNTH_FDS
  if (OwcFdIsEventfdFd(fd)) {
    rc = OwcSysEventfdWrite(m, fildes, addr, size);
#ifdef OWC_WASM
    if (rc == -1 && errno == EAGAIN && !(oflags & O_NDELAY) &&
        OwcSchedIsActive()) {
      return OwcSchedWriteWait(m, fildes, addr, size);
    }
#endif
    return rc;
  }
#endif
  if (size) {
    InitIovs(&iv);
    if ((rc = AppendIovsReal(m, &iv, addr, size, PROT_READ)) != -1) {
      RESTARTABLE(rc = writev_impl(fd->fildes, iv.p, iv.i));
      if (rc != -1) SetReadAddr(m, addr, rc);
    }
    FreeIovs(&iv);
  } else {
    rc = 0;
  }
#ifdef OWC_WASM
  // a full pty queue behaves like a blocked pipe: park in the scheduler
  // and re-attempt from OwcWriteFinishWait until the peer drains it.
  if (rc == -1 && errno == EAGAIN && OwcPtyIsCb(fd->cb) &&
      !(oflags & O_NDELAY) && OwcSchedIsActive()) {
    return OwcSchedWriteWait(m, fildes, addr, size);
  }
#endif
  return HandleSigpipe(m, rc, 0);
}

// FreeBSD doesn't do access mode check on read/write to pipes.
// Cygwin generally doesn't do access checks or is inconsistent.
static long CheckFdAccess(struct Machine *m, i32 fildes, bool writable,
                          int errno_if_check_fails) {
  int oflags;
  int hostfildes;
  struct Fd *fd;
  LOCK(&m->system->fds.lock);
  if ((fd = GetFd(&m->system->fds, fildes))) {
    oflags = FdOflags(fd);
    hostfildes = fd->fildes;
  } else {
    oflags = 0;
    hostfildes = -1;
  }
  UNLOCK(&m->system->fds.lock);
  if (!fd) return -1;
  if ((writable && ((oflags & O_ACCMODE) == O_RDONLY)) ||
      (!writable && ((oflags & O_ACCMODE) == O_WRONLY))) {
    errno = errno_if_check_fails;
    return -1;
  }
  return hostfildes;
}

static i64 SysPread(struct Machine *m, i32 fildes, i64 addr, u64 size,
                    u64 offset) {
  ssize_t rc;
  int hostfildes;
  struct Iovs iv;
  if (size > NUMERIC_MAX(size_t)) return eoverflow();
  if ((hostfildes = CheckFdAccess(m, fildes, false, EBADF)) == -1) return -1;
  if (size) {
    InitIovs(&iv);
    if ((rc = AppendIovsReal(m, &iv, addr, size, PROT_WRITE)) != -1) {
      RESTARTABLE(rc = VfsPreadv(hostfildes, iv.p, iv.i, offset));
      if (rc != -1) SetWriteAddr(m, addr, rc);
    }
    FreeIovs(&iv);
  } else {
    rc = 0;
  }
  return rc;
}

static i64 SysPwrite(struct Machine *m, i32 fildes, i64 addr, u64 size,
                     u64 offset) {
  ssize_t rc;
  int hostfildes;
  struct Iovs iv;
  if (size > NUMERIC_MAX(size_t)) return eoverflow();
  if ((hostfildes = CheckFdAccess(m, fildes, true, EBADF)) == -1) return -1;
  if (size) {
    InitIovs(&iv);
    if ((rc = AppendIovsReal(m, &iv, addr, size, PROT_READ)) != -1) {
      RESTARTABLE(rc = VfsPwritev(hostfildes, iv.p, iv.i, offset));
      if (rc != -1) SetReadAddr(m, addr, rc);
    }
    FreeIovs(&iv);
  } else {
    rc = 0;
  }
  return rc;
}

#ifdef OWC_WASM
// finds the first non-empty guest iovec so a blocked pty readv/writev can
// park on a contiguous (addr, size) chunk; waking with a short transfer
// of just that chunk is valid POSIX readv/writev behavior.
static int OwcFirstIovGuest(struct Machine *m, i64 iovaddr, u32 iovlen,
                            i64 *out_addr, u64 *out_size) {
  u32 i;
  const struct iovec_linux *giov;
  for (i = 0; i < iovlen; ++i) {
    if (!(giov = (const struct iovec_linux *)SchlepR(
              m, iovaddr + i * sizeof(*giov), sizeof(*giov)))) {
      return -1;
    }
    if (Read64(giov->len)) {
      *out_addr = Read64(giov->base);
      *out_size = Read64(giov->len);
      return 0;
    }
  }
  return -1;
}
#endif

static i64 SysPreadv2(struct Machine *m, i32 fildes, i64 iovaddr, u32 iovlen,
                      i64 offset, i32 flags) {
  i64 rc;
  int oflags;
  struct Fd *fd;
  struct Iovs iv;
  ssize_t (*readv_impl)(int, const struct iovec *, int);
  // RWF_NOWAIT = never block: perform the read and let EAGAIN surface
  // instead of parking in the cooperative scheduler. Bun's stdin reader
  // issues preadv2(0, ..., RWF_NOWAIT) after epoll readiness; rejecting
  // the flag broke its whole stdin path with EINVAL.
  if (flags & ~RWF_NOWAIT_LINUX) {
    LOGF("%s flags not supported yet: %#" PRIx32, "preadv2", flags);
    return einval();
  }
  if (iovlen > IOV_MAX_LINUX) return einval();
  LOCK(&m->system->fds.lock);
  if ((fd = GetFd(&m->system->fds, fildes))) {
    unassert(fd->cb);
    unassert(readv_impl = fd->cb->readv);
    oflags = FdOflags(fd);
  } else {
    readv_impl = 0;
    oflags = 0;
  }
  UNLOCK(&m->system->fds.lock);
  if (!fd) return -1;
  if ((oflags & O_ACCMODE) == O_WRONLY) return ebadf();
  if (iovlen) {
#ifdef OWC_WASM
    bool owc_park = false;
#endif
    InitIovs(&iv);
    if ((rc = AppendIovsGuest(m, &iv, iovaddr, iovlen, PROT_WRITE)) != -1) {
      if (iv.i) {
        if (offset == -1) {
          RESTARTABLE(rc = readv_impl(fd->fildes, iv.p, iv.i));
#ifdef OWC_WASM
          // Blocking readv on an empty fd must park in the scheduler like
          // SysRead does — musl stdio reads ttys/pipes via readv, and a
          // leaked EAGAIN sets the stream's error flag (fgets goes dead).
          // RWF_NOWAIT explicitly requests the EAGAIN instead of blocking.
          owc_park = rc == -1 && errno == EAGAIN && !(oflags & O_NDELAY) &&
                     !(flags & RWF_NOWAIT_LINUX) && OwcSchedIsActive();
#endif
        } else if (offset < 0) {
          return einval();
        } else if (offset > NUMERIC_MAX(off_t)) {
          return eoverflow();
        } else {
          RESTARTABLE(rc = VfsPreadv(fd->fildes, iv.p, iv.i, offset));
        }
      } else {
        rc = 0;
      }
    }
    FreeIovs(&iv);
#ifdef OWC_WASM
    if (owc_park) {
      // Park on the first guest iovec; the retry completes as a plain
      // read into it (a short readv result, which is valid semantics).
      i64 park_addr;
      u64 park_size;
      if (OwcFirstIovGuest(m, iovaddr, iovlen, &park_addr, &park_size) != -1) {
        return OwcSchedReadWait(m, fildes, park_addr, park_size);
      }
      errno = EAGAIN;
    }
#endif
  } else {
    rc = 0;
  }
  return rc;
}

static i64 SysPwritev2(struct Machine *m, i32 fildes, i64 iovaddr, u32 iovlen,
                       i64 offset, i32 flags) {
  i64 rc;
  int oflags;
  struct Fd *fd;
  struct Iovs iv;
  ssize_t (*writev_impl)(int, const struct iovec *, int);
  // RWF_NOWAIT: writev EAGAIN already surfaces to the guest (no coop park
  // on the write path), which is exactly the requested semantics.
  // RWF_NOAPPEND requests true positional-write semantics even when the open
  // file description carries O_APPEND. VfsPwritev is positional already, so
  // accepting the flag is sufficient here. SQLite 3.53 uses it for rollback
  // journal headers and treats EINVAL here as SQLITE_IOERR_WRITE.
  if (flags & ~(RWF_NOWAIT_LINUX | RWF_NOAPPEND_LINUX)) {
    LOGF("%s flags not supported yet: %#" PRIx32, "pwritev2", flags);
    return einval();
  }
  if (iovlen > IOV_MAX_LINUX) return einval();
  LOCK(&m->system->fds.lock);
  if ((fd = GetFd(&m->system->fds, fildes))) {
    unassert(fd->cb);
    unassert(writev_impl = fd->cb->writev);
    oflags = FdOflags(fd);
  } else {
    writev_impl = 0;
    oflags = 0;
  }
  UNLOCK(&m->system->fds.lock);
  if (!fd) return -1;
  if ((oflags & O_ACCMODE) == O_RDONLY) return ebadf();
  if (iovlen) {
    InitIovs(&iv);
    if ((rc = AppendIovsGuest(m, &iv, iovaddr, iovlen, PROT_READ)) != -1) {
      if (iv.i) {
        if (offset == -1) {
          RESTARTABLE(rc = writev_impl(fd->fildes, iv.p, iv.i));
          rc = HandleSigpipe(m, rc, 0);
        } else if (offset < 0) {
          return einval();
        } else if (offset > NUMERIC_MAX(off_t)) {
          return eoverflow();
        } else {
          RESTARTABLE(rc = VfsPwritev(fd->fildes, iv.p, iv.i, offset));
        }
      } else {
        rc = 0;
      }
    }
    FreeIovs(&iv);
  } else {
    rc = 0;
  }
#ifdef OWC_WASM
  // blocking pty writev (musl stdio writes via writev): park on the first
  // non-empty iovec; a short write of just that chunk on wake is valid.
  if (rc == -1 && errno == EAGAIN && offset == -1 && OwcPtyIsCb(fd->cb) &&
      !(oflags & O_NDELAY) && OwcSchedIsActive()) {
    i64 park_addr;
    u64 park_size;
    if (OwcFirstIovGuest(m, iovaddr, iovlen, &park_addr, &park_size) != -1) {
      return OwcSchedWriteWait(m, fildes, park_addr, park_size);
    }
  }
#endif
  return rc;
}

static i64 SysReadv(struct Machine *m, i32 fildes, i64 iovaddr, u32 iovlen) {
  return SysPreadv2(m, fildes, iovaddr, iovlen, -1, 0);
}

static i64 SysWritev(struct Machine *m, i32 fildes, i64 iovaddr, u32 iovlen) {
  return SysPwritev2(m, fildes, iovaddr, iovlen, -1, 0);
}

static i64 SysPreadv(struct Machine *m, i32 fildes, i64 iovaddr, u32 iovlen,
                     i64 offset) {
  if (offset < 0) return einval();
  return SysPreadv2(m, fildes, iovaddr, iovlen, offset, 0);
}

// The raw preadv2/pwritev2 ABI splits the offset across two registers
// (r10 = pos_l, r8 = pos_h) with flags in r9. The old 5-arity dispatch fed
// pos_h into `flags`, so every call with offset -1 (pos_h == -1, "use file
// position" — how Bun reads stdin) came back EINVAL, and real flags were
// silently dropped for small offsets.
static i64 SysPreadv2Abi(struct Machine *m, i32 fildes, i64 iovaddr,
                         u32 iovlen, i64 pos_l, i64 pos_h, i32 flags) {
  i64 offset = (i64)(((u64)pos_h << 32) | (u32)pos_l);
  return SysPreadv2(m, fildes, iovaddr, iovlen, offset, flags);
}

static i64 SysPwritev2Abi(struct Machine *m, i32 fildes, i64 iovaddr,
                          u32 iovlen, i64 pos_l, i64 pos_h, i32 flags) {
  i64 offset = (i64)(((u64)pos_h << 32) | (u32)pos_l);
  return SysPwritev2(m, fildes, iovaddr, iovlen, offset, flags);
}

static i64 SysPwritev(struct Machine *m, i32 fildes, i64 iovaddr, u32 iovlen,
                      i64 offset) {
  if (offset < 0) return einval();
  return SysPwritev2(m, fildes, iovaddr, iovlen, offset, 0);
}

static i64 SysSendfile(struct Machine *m, i32 out_fd, i32 in_fd, i64 offsetaddr,
                       u64 count) {
  u64 toto, offset;
  ssize_t got, wrote;
  u8 *buf, *offsetp = 0;
  size_t chunk, maxchunk = 16384;
  if ((out_fd = CheckFdAccess(m, out_fd, true, EBADF)) == -1) return -1;
  if ((in_fd = CheckFdAccess(m, in_fd, false, EBADF)) == -1) return -1;
  if (offsetaddr && !(offsetp = (u8 *)SchlepRW(m, offsetaddr, 8))) return -1;
  if (!(buf = (u8 *)AddToFreeList(m, malloc(maxchunk)))) return -1;
  if (offsetp) {
    offset = Read64(offsetp);
    if ((i64)offset < 0) return einval();
    if (Read64(offsetp) + count < count ||
        Read64(offsetp) + count > NUMERIC_MAX(off_t)) {
      return eoverflow();
    }
  }
  for (toto = 0; toto < count;) {
    chunk = MIN(count - toto, maxchunk);
    if (offsetp) {
      got = VfsPread(in_fd, buf, chunk, offset + toto);
    } else {
      got = VfsRead(in_fd, buf, chunk);
    }
    if (got == -1) goto OnFailure;
    if (offsetp) Write64(offsetp, offset + toto + got);
    if (got == 0) break;
    while (got > 0) {
      if ((wrote = VfsWrite(out_fd, buf, got)) == -1) goto OnFailure;
      toto += wrote;
      got -= wrote;
    }
  }
  return toto;
OnFailure:
  if (toto) {
    LOGF("sendfile() partial failure: %s", DescribeHostErrno(errno));
    return toto;
  } else {
    return -1;
  }
}

static int UnXlatDt(int x) {
#ifndef DT_UNKNOWN
  return DT_UNKNOWN_LINUX;
#else
  switch (x) {
    XLAT(DT_UNKNOWN, DT_UNKNOWN_LINUX);
    XLAT(DT_FIFO, DT_FIFO_LINUX);
    XLAT(DT_CHR, DT_CHR_LINUX);
    XLAT(DT_DIR, DT_DIR_LINUX);
    XLAT(DT_BLK, DT_BLK_LINUX);
    XLAT(DT_REG, DT_REG_LINUX);
    XLAT(DT_LNK, DT_LNK_LINUX);
    XLAT(DT_SOCK, DT_SOCK_LINUX);
    default:
      __builtin_unreachable();
  }
#endif
}

static i64 Getdents(struct Machine *m, i32 fildes, i64 addr, i64 size,
                    struct Fd *fd) {
  i64 i;
  int type;
  off_t off;
  int reclen;
  size_t len;
  struct stat st;
  struct dirent *ent;
  struct dirent_linux rec;
  if (size < sizeof(rec) - sizeof(rec.name)) return einval();
  if ((FdOflags(fd) & O_DIRECTORY) != O_DIRECTORY) return enotdir();
  if (!IsValidMemory(m, addr, size, PROT_WRITE)) return -1;
  if (VfsFstat(fd->fildes, &st) || !st.st_nlink) return enoent();
  if (!fd->dirstream && !(fd->dirstream = VfsOpendir(fd->fildes))) {
    return -1;
  }
  for (i = 0; i + sizeof(rec) <= size; i += reclen) {
    // telldir() can actually return negative on ARM/MIPS/i386
#ifdef HAVE_SEEKDIR
    long tell;
    errno = 0;
    tell = VfsTelldir(fd->dirstream);
    unassert(tell != -1 || errno == 0);
    off = tell;
#else
    off = -1;
#endif
    if (!(ent = VfsReaddir(fd->dirstream))) break;
    len = strlen(ent->d_name);
    if (len + 1 > sizeof(rec.name)) {
      LOGF("ignoring %zu byte d_name: %s", len, ent->d_name);
      reclen = 0;
      continue;
    }
#ifdef DT_UNKNOWN
    type = UnXlatDt(ent->d_type);
#else
    struct stat st;
    if (fstatat(fd->fildes, ent->d_name, &st, AT_SYMLINK_NOFOLLOW) == -1) {
      LOGF("getdents() fstatat(%d, %s) failed: %s", fd->fildes, ent->d_name,
           DescribeHostErrno(errno));
      type = DT_UNKNOWN_LINUX;
    } else {
      if (S_ISDIR(st.st_mode)) {
        type = DT_DIR_LINUX;
      } else if (S_ISCHR(st.st_mode)) {
        type = DT_CHR_LINUX;
      } else if (S_ISBLK(st.st_mode)) {
        type = DT_BLK_LINUX;
      } else if (S_ISFIFO(st.st_mode)) {
        type = DT_FIFO_LINUX;
      } else if (S_ISLNK(st.st_mode)) {
        type = DT_LNK_LINUX;
      } else if (S_ISSOCK(st.st_mode)) {
        type = DT_SOCK_LINUX;
      } else if (S_ISREG(st.st_mode)) {
        type = DT_REG_LINUX;
      } else {
        LOGF("unknown st_mode %d", st.st_mode);
        type = DT_UNKNOWN_LINUX;
      }
    }
#endif
    reclen = ROUNDUP(8 + 8 + 2 + 1 + len + 1, 8);
    memset(&rec, 0, sizeof(rec));
    Write64(rec.ino, ent->d_ino);
    Write64(rec.off, off);
    Write16(rec.reclen, reclen);
    Write8(rec.type, type);
    strcpy(rec.name, ent->d_name);
    CopyToUserWrite(m, addr + i, &rec, reclen);
  }
  return i;
}

static i64 SysGetdents(struct Machine *m, i32 fildes, i64 addr, i64 size) {
  i64 rc;
  struct Fd *fd;
  if (!(fd = GetAndLockFd(m, fildes))) return -1;
  rc = Getdents(m, fildes, addr, size, fd);
  UnlockFd(fd);
  return rc;
}

static int SysSetTidAddress(struct Machine *m, i64 ctid) {
  m->ctid = ctid;
  return m->tid;
}

static int SysFadvise(struct Machine *m, u32 fd, u64 offset, u64 len,
                      i32 advice) {
  struct Fd *f;
  (void)m;
  if (offset > INT64_MAX || len > INT64_MAX) return einval();
  if (advice < 0 || advice > 5) return einval();
  if (!(f = GetAndLockFd(m, fd))) return -1;
  UnlockFd(f);
  return 0;
}

static int CheckSyncable(int);

static int SysSyncFileRange(struct Machine *m, i32 fildes, i64 offset,
                            i64 nbytes, u32 flags) {
  struct Fd *fd;
  if (offset < 0 || nbytes < 0) return einval();
  if (flags & ~7u) return einval();
  if (!(fd = GetAndLockFd(m, fildes))) return -1;
  fildes = fd->fildes;
  UnlockFd(fd);
  if (CheckSyncable(fildes) == -1) return -1;
  return 0;
}

static int SysSyncfs(struct Machine *m, i32 fildes) {
  struct Fd *fd;
  if (!(fd = GetAndLockFd(m, fildes))) return -1;
  UnlockFd(fd);
#ifdef OWC_WASM
  return 0;
#else
  return enosys();
#endif
}

static int SysFallocate(struct Machine *m, i32 fildes, i32 mode, i64 offset,
                        i64 len) {
  i64 end;
  int hostfd;
  struct stat st;
  if (offset < 0 || len <= 0) return einval();
  if (ckd_add(&end, offset, len)) return eoverflow();
  if ((hostfd = CheckFdAccess(m, fildes, true, EBADF)) == -1) return -1;
  if (mode) return eopnotsupp();
  if (VfsFstat(hostfd, &st) == -1) return -1;
  if (end > st.st_size) return VfsFtruncate(hostfd, end);
  return 0;
}

static i64 SysCopyFileRange(struct Machine *m, i32 infd, i64 offinaddr,
                            i32 outfd, i64 offoutaddr, u64 len, u32 flags) {
  i64 offin, offout;
  u8 *offinp, *offoutp;
  u8 *buf;
  u64 copied;
  size_t chunk;
  ssize_t got, wrote, done;
  int hostinfd, hostoutfd;
  if (flags) return einval();
  if ((hostinfd = CheckFdAccess(m, infd, false, EBADF)) == -1) return -1;
  if ((hostoutfd = CheckFdAccess(m, outfd, true, EBADF)) == -1) return -1;
  offinp = 0;
  offoutp = 0;
  offin = 0;
  offout = 0;
  if (offinaddr) {
    if (!(offinp = (u8 *)SchlepRW(m, offinaddr, 8))) return -1;
    offin = Read64(offinp);
    if (offin < 0) return einval();
  }
  if (offoutaddr) {
    if (!(offoutp = (u8 *)SchlepRW(m, offoutaddr, 8))) return -1;
    offout = Read64(offoutp);
    if (offout < 0) return einval();
  }
  if (!(buf = (u8 *)AddToFreeList(m, malloc(16384)))) return -1;
  for (copied = 0; copied < len;) {
    chunk = MIN(len - copied, 16384);
    if (offinp) {
      got = VfsPread(hostinfd, buf, chunk, offin + copied);
    } else {
      got = VfsRead(hostinfd, buf, chunk);
    }
    if (got == -1) goto OnFailure;
    if (!got) break;
    for (done = 0; done < got; done += wrote) {
      if (offoutp) {
        wrote = VfsPwrite(hostoutfd, buf + done, got - done, offout + copied);
      } else {
        wrote = VfsWrite(hostoutfd, buf + done, got - done);
      }
      if (wrote == -1) goto OnFailure;
      if (!wrote) break;
      copied += wrote;
      if (offinp) Write64(offinp, offin + copied);
      if (offoutp) Write64(offoutp, offout + copied);
    }
    if (done < got) break;
  }
  return copied;
OnFailure:
  if (copied) return copied;
  return -1;
}

static i64 SysLseek(struct Machine *m, i32 fildes, i64 offset, int whence) {
  i64 rc;
  struct Fd *fd;
  if (offset > NUMERIC_MAX(off_t)) return eoverflow();
  if (offset < -NUMERIC_MAX(off_t) - 1) return eoverflow();
  if (!(fd = GetAndLockFd(m, fildes))) return -1;
  if (!fd->dirstream) {
    rc = VfsSeek(fd->fildes, offset, XlatWhence(whence));
  } else if (whence == SEEK_SET_LINUX) {
    if (!offset) {
      VfsRewinddir(fd->dirstream);
      rc = 0;
    } else {
#ifdef HAVE_SEEKDIR
      VfsSeekdir(fd->dirstream, offset);
      rc = 0;
#else
      LOGF("host platform doesn't support seekdir()");
      rc = enotsup();
#endif
    }
  } else {
    rc = einval();
  }
  UnlockFd(fd);
  return rc;
}

static i64 SysFtruncate(struct Machine *m, i32 fildes, i64 length) {
  i64 rc;
  long hostfildes;
  if (length < 0) return einval();
  if (length > NUMERIC_MAX(off_t)) return eoverflow();
  // CheckFdAccess already returns the TRANSLATED (vfs) fd — feeding it
  // back through OwcSysFdToVfs double-translated it, silently hitting
  // whatever guest fd happened to carry that number (EBADF for sqlite's
  // -shm ftruncate during codex boot, where the tables don't align).
  if ((hostfildes = CheckFdAccess(m, fildes, true, EINVAL)) == -1) return -1;
  RESTARTABLE(rc = VfsFtruncate(hostfildes, length));
  return rc;
}

static int XlatFaccessatFlags(int x) {
  int res = 0;
  if (x & AT_EACCESS_LINUX) {
#if !defined(__EMSCRIPTEN__) && !defined(__CYGWIN__)
    res |= AT_EACCESS;
#endif
    x &= ~AT_EACCESS_LINUX;
  }
  if (x & AT_SYMLINK_FOLLOW_LINUX) {
    x &= ~AT_SYMLINK_FOLLOW_LINUX;  // default behavior
  }
  if (x & AT_SYMLINK_NOFOLLOW_LINUX) {
    res |= AT_SYMLINK_NOFOLLOW;
    x &= ~AT_SYMLINK_NOFOLLOW_LINUX;
  }
  if (x) {
    LOGF("%s() flags %d not supported", "faccessat", x);
    return -1;
  }
  return res;
}

static int SysFaccessat2(struct Machine *m, i32 dirfd, i64 path, i32 mode,
                         i32 flags) {
  return VfsAccess(GetDirFildes(dirfd), LoadStr(m, path), XlatAccess(mode),
                   XlatFaccessatFlags(flags));
}

static int SysFaccessat(struct Machine *m, i32 dirfd, i64 path, i32 mode) {
  return SysFaccessat2(m, dirfd, path, mode, 0);
}

#ifdef OWC_WASM
// fills a character-device stat for a pty node. rdev: ptmx is (5,2),
// slaves are (136,unit), like Linux.
static void OwcPtyFillStat(struct stat_linux *gst, bool master, int unit) {
  memset(gst, 0, sizeof(*gst));
  Write64(gst->dev, 0x5);
  Write64(gst->ino, master ? 0x1000 : 0x2000 + unit);
  Write64(gst->nlink, 1);
  Write32(gst->mode, 020620);  // S_IFCHR | 0620
  Write64(gst->rdev, master ? (5 << 8 | 2) : (136 << 8 | unit));
  Write64(gst->blksize, 1024);
}

// stat/fstatat interception for pty paths; INT_MIN = not pty-related.
static int OwcPtyStatPath(struct Machine *m, const char *path, i64 staddr) {
  int unit;
  char *end;
  struct stat_linux gst;
  if (!path || strncmp(path, "/dev/pt", 7)) return INT_MIN;
  if (!strcmp(path, "/dev/ptmx")) {
    OwcPtyFillStat(&gst, true, 0);
  } else if (!strcmp(path, "/dev/pts")) {
    memset(&gst, 0, sizeof(gst));
    Write64(gst.dev, 0x5);
    Write64(gst.ino, 0x3000);
    Write64(gst.nlink, 2);
    Write32(gst.mode, 040755);  // S_IFDIR | 0755
    Write64(gst.blksize, 1024);
  } else if (!strncmp(path, "/dev/pts/", 9) && path[9]) {
    unit = (int)strtol(path + 9, &end, 10);
    if (*end || unit < 0) return INT_MIN;
    if (!OwcPtyFindUnit(unit)) return enoent();
    OwcPtyFillStat(&gst, false, unit);
  } else {
    return INT_MIN;
  }
  return CopyToUserWrite(m, staddr, &gst, sizeof(gst));
}
#endif /* OWC_WASM */

static int SysFstat(struct Machine *m, i32 fd, i64 staddr) {
  int rc;
  struct stat st;
  struct stat_linux gst;
#ifdef OWC_WASM
  {
    struct Fd *f;
    struct OwcPtyFd *pfd;
    LOCK(&m->system->fds.lock);
    f = GetFd(&m->system->fds, fd);
    UNLOCK(&m->system->fds.lock);
    if (f && OwcPtyIsCb(f->cb)) {
      if (!(pfd = OwcPtyFindKey(f->fildes))) return ebadf();
      OwcPtyFillStat(&gst, pfd->master, pfd->pty->unit);
      return CopyToUserWrite(m, staddr, &gst, sizeof(gst));
    }
    if (f && OwcDrmIsCb(f->cb)) {
      // render node: char device, rdev = makedev(226, 128).
      memset(&gst, 0, sizeof(gst));
      Write64(gst.dev, 0x6);
      Write64(gst.ino, 0x4000);
      Write64(gst.nlink, 1);
      Write32(gst.mode, 020666);  // S_IFCHR | 0666
      Write64(gst.rdev, (OWC_DRM_RENDER_MAJOR << 8) | OWC_DRM_RENDER_MINOR);
      Write64(gst.blksize, 4096);
      return CopyToUserWrite(m, staddr, &gst, sizeof(gst));
    }
  }
#endif
  if ((rc = VfsFstat(OwcSysFdToVfs(m, fd), &st)) != -1) {
    XlatStatToLinux(&gst, &st);
    if (CopyToUserWrite(m, staddr, &gst, sizeof(gst)) == -1) rc = -1;
  }
  return rc;
}

static int XlatFstatatFlags(int x) {
  int res = 0;
  if (x & AT_SYMLINK_FOLLOW_LINUX) {
    x &= ~AT_SYMLINK_FOLLOW_LINUX;  // default behavior
  }
  if (x & AT_SYMLINK_NOFOLLOW_LINUX) {
    res |= AT_SYMLINK_NOFOLLOW;
    x &= ~AT_SYMLINK_NOFOLLOW_LINUX;
  }
#ifndef DISABLE_NONPOSIX
  if (x & AT_NO_AUTOMOUNT_LINUX) {
#if defined(AT_NO_AUTOMOUNT) && defined(DISABLE_VFS)
    res |= AT_NO_AUTOMOUNT;
#endif
    x &= ~AT_NO_AUTOMOUNT_LINUX;
  }
#endif
  if (x) {
    LOGF("%s() flags %d not supported", "fstatat", x);
    return -1;
  }
  return res;
}

static int SysFstatat(struct Machine *m, i32 dirfd, i64 pathaddr, i64 staddr,
                      i32 flags) {
  int rc;
  struct stat st;
  const char *path;
  struct stat_linux gst;
  if (!(path = LoadStr(m, pathaddr))) return -1;
#ifdef OWC_WASM
  if ((rc = OwcPtyStatPath(m, path, staddr)) != INT_MIN) return rc;
  {
    static char shmbuf[OWC_SHM_REDIRECT_BUF];
    path = OwcShmRedirectPath(path, shmbuf, sizeof(shmbuf));
  }
#endif
#ifndef DISABLE_NONPOSIX
  if (flags & AT_EMPTY_PATH_LINUX) {
    flags &= ~AT_EMPTY_PATH_LINUX;
    if (!*path) {
      if (flags) {
        LOGF("%s() flags %d not supported", "fstatat(AT_EMPTY_PATH)", flags);
        return -1;
      }
      return SysFstat(m, dirfd, staddr);
    }
  }
#endif
  if ((rc = VfsStat(GetDirFildes(dirfd), path, &st, XlatFstatatFlags(flags))) !=
      -1) {
    XlatStatToLinux(&gst, &st);
    if (CopyToUserWrite(m, staddr, &gst, sizeof(gst)) == -1) rc = -1;
  }
  return rc;
}

static u32 LinuxDevMajor(u64 dev) {
  return ((dev >> 8) & 0xfff) | ((dev >> 32) & ~0xfff);
}

static u32 LinuxDevMinor(u64 dev) {
  return (dev & 0xff) | ((dev >> 12) & ~0xff);
}

static void XlatStatxTimestamp(struct statx_timestamp_linux *dst,
                               const struct timespec *src) {
  Write64(dst->sec, src->tv_sec);
  Write32(dst->nsec, src->tv_nsec);
  Write32(dst->reserved, 0);
}

static void XlatStatToStatxLinux(struct statx_linux *dst,
                                 const struct stat *src) {
  memset(dst, 0, sizeof(*dst));
  Write32(dst->mask, STATX_BASIC_STATS_LINUX);
  Write32(dst->blksize, src->st_blksize);
  Write32(dst->nlink, src->st_nlink);
  Write32(dst->uid, src->st_uid);
  Write32(dst->gid, src->st_gid);
  Write16(dst->mode, src->st_mode);
  Write64(dst->ino, src->st_ino);
  Write64(dst->size, src->st_size);
  Write64(dst->blocks, src->st_blocks);
  XlatStatxTimestamp(&dst->atime, &src->st_atim);
  XlatStatxTimestamp(&dst->ctime, &src->st_ctim);
  XlatStatxTimestamp(&dst->mtime, &src->st_mtim);
  Write32(dst->rdev_major, LinuxDevMajor(src->st_rdev));
  Write32(dst->rdev_minor, LinuxDevMinor(src->st_rdev));
  Write32(dst->dev_major, LinuxDevMajor(src->st_dev));
  Write32(dst->dev_minor, LinuxDevMinor(src->st_dev));
}

static int XlatStatxFlags(int x) {
  int res = 0;
  if (x & AT_SYMLINK_NOFOLLOW_LINUX) {
    res |= AT_SYMLINK_NOFOLLOW;
    x &= ~AT_SYMLINK_NOFOLLOW_LINUX;
  }
  if (x & AT_NO_AUTOMOUNT_LINUX) {
    x &= ~AT_NO_AUTOMOUNT_LINUX;
  }
  if (x & 0x6000) {
    x &= ~0x6000;
  }
  if (x) {
    LOGF("%s() flags %#x not supported", "statx", x);
    return -1;
  }
  return res;
}

static int SysStatx(struct Machine *m, i32 dirfd, i64 pathaddr, i32 flags,
                    u32 mask, i64 stxaddr) {
  int rc, statflags;
  struct stat st;
  const char *path;
  struct statx_linux gstx;
  if (mask & STATX_RESERVED_LINUX) return einval();
  if (!(path = LoadStr(m, pathaddr))) return -1;
  if (flags & AT_EMPTY_PATH_LINUX) {
    flags &= ~AT_EMPTY_PATH_LINUX;
    if (!*path) {
      if ((statflags = XlatStatxFlags(flags)) == -1) return -1;
      if (dirfd == AT_FDCWD_LINUX) {
        rc = VfsStat(AT_FDCWD, ".", &st, statflags);
      } else {
        rc = VfsFstat(dirfd, &st);
      }
      if (rc != -1) {
        XlatStatToStatxLinux(&gstx, &st);
        if (CopyToUserWrite(m, stxaddr, &gstx, sizeof(gstx)) == -1) rc = -1;
      }
      return rc;
    }
  }
  if ((statflags = XlatStatxFlags(flags)) == -1) return -1;
  if ((rc = VfsStat(GetDirFildes(dirfd), path, &st, statflags)) != -1) {
    XlatStatToStatxLinux(&gstx, &st);
    if (CopyToUserWrite(m, stxaddr, &gstx, sizeof(gstx)) == -1) rc = -1;
  }
  return rc;
}

static int XlatFchownatFlags(int x) {
  int res = 0;
  if (x & AT_SYMLINK_FOLLOW_LINUX) {
    x &= ~AT_SYMLINK_FOLLOW_LINUX;  // default behavior
  }
  if (x & AT_SYMLINK_NOFOLLOW_LINUX) {
    res |= AT_SYMLINK_NOFOLLOW;
    x &= ~AT_SYMLINK_NOFOLLOW_LINUX;
  }
#ifdef AT_EMPTY_PATH
#ifndef DISABLE_NONPOSIX
  if (x & AT_EMPTY_PATH_LINUX) {
    res |= AT_EMPTY_PATH;
    x &= ~AT_EMPTY_PATH_LINUX;
  }
#endif
#endif
  if (x) {
    LOGF("%s() flags %#x not supported", "fchownat", x);
    return -1;
  }
  return res;
}

static int SysFchown(struct Machine *m, i32 fildes, u32 uid, u32 gid) {
  return VfsFchown(OwcSysFdToVfs(m, fildes), uid, gid);
}

static int SysFchownat(struct Machine *m, i32 dirfd, i64 pathaddr, u32 uid,
                       u32 gid, i32 flags) {
  const char *path;
  if (!(path = LoadStr(m, pathaddr))) return -1;
#ifndef DISABLE_NONPOSIX
  if (flags & AT_EMPTY_PATH_LINUX) {
    flags &= AT_EMPTY_PATH_LINUX;
    if (!*path) {
      if (flags) {
        LOGF("%s() flags %d not supported", "fchownat(AT_EMPTY_PATH)", flags);
        return -1;
      }
      return SysFchown(m, dirfd, uid, gid);
    }
  }
#endif
  return VfsChown(GetDirFildes(dirfd), path, uid, gid,
                  XlatFchownatFlags(flags));
}

static int SysChown(struct Machine *m, i64 pathaddr, u32 uid, u32 gid) {
  return SysFchownat(m, AT_FDCWD_LINUX, pathaddr, uid, gid, 0);
}

static int SysLchown(struct Machine *m, i64 pathaddr, u32 uid, u32 gid) {
  return SysFchownat(m, AT_FDCWD_LINUX, pathaddr, uid, gid,
                     AT_SYMLINK_NOFOLLOW_LINUX);
}

#if !defined(DISABLE_OVERLAYS)
static int SysChroot(struct Machine *m, i64 path) {
  return SetOverlays(LoadStr(m, path), false);
}
#elif !defined(DISABLE_VFS)
static int SysChroot(struct Machine *m, i64 path) {
  return VfsChroot(LoadStr(m, path));
}
#endif

#ifndef DISABLE_VFS
static int SysMount(struct Machine *m, i64 source, i64 target, i64 fstype,
                    i64 mountflags, i64 data) {
  // No xlat, the VFS system will handle raw Linux options.
  return VfsMount(LoadStr(m, source), LoadStr(m, target), LoadStr(m, fstype),
                  mountflags, (void *)(uintptr_t)data);
}
#endif

#ifdef OWC_WASM
static bool OwcNamespaceFlagSupported(u64 flag) {
  switch (flag) {
    case OWC_CLONE_NEWNS_LINUX:
    case CLONE_NEWPID_LINUX:
    case CLONE_NEWNET_LINUX:
    case CLONE_NEWUTS_LINUX:
    case CLONE_NEWUSER_LINUX:
      return true;
    default:
      return false;
  }
}

static int OwcNamespaceFlagsValid(u64 flags) {
  u64 bit;
  while (flags) {
    bit = flags & -flags;
    if (!OwcNamespaceFlagSupported(bit)) return einval();
    flags &= ~bit;
  }
  return 0;
}

static int SysUnshare(struct Machine *m, u64 flags) {
  (void)m;
  if (OwcNamespaceFlagsValid(flags) == -1) return -1;
  return 0;
}

static int SysSetns(struct Machine *m, i32 fildes, i32 nstype) {
  struct Fd *fd;
  if (nstype && !OwcNamespaceFlagSupported(nstype)) return einval();
  if (!(fd = GetAndLockFd(m, fildes))) return -1;
  UnlockFd(fd);
  return 0;
}

static int OwcStatDirectoryPath(struct Machine *m, i64 pathaddr) {
  struct stat st;
  const char *path;
  if (!(path = LoadStr(m, pathaddr))) return -1;
  if (VfsStat(AT_FDCWD, path, &st, 0) == -1) return -1;
  if (!S_ISDIR(st.st_mode)) return enotdir();
  return 0;
}

static int SysPivotRoot(struct Machine *m, i64 newroot, i64 putold) {
  if (OwcStatDirectoryPath(m, newroot) == -1) return -1;
  if (OwcStatDirectoryPath(m, putold) == -1) return -1;
  return 0;
}

static int SysUmount2(struct Machine *m, i64 target, i32 flags) {
  if (flags & ~0xf) return einval();
  return OwcStatDirectoryPath(m, target);
}
#endif

static int SysSync(struct Machine *m) {
#ifdef HAVE_SYNC
  sync();
  return 0;
#else
  // sync() is an xsi extension to posix. not having sync() puts us in a
  // difficult position because the libc wrapper for sync() can't report
  // errors. the best we can do is sync what we know and report an error
  struct Dll *e;
  int *p2, *p = 0;
  size_t i, n = 0;
  LOGF("host platform doesn't support sync()");
  LOCK(&m->system->fds.lock);
  for (e = dll_first(m->system->fds.list); e;
       e = dll_next(m->system->fds.list, e)) {
    if ((p2 = (int *)realloc(p, (n + 1) * sizeof(*p)))) {
      (p = p2)[n++] = FD_CONTAINER(e)->fildes;
    } else {
      break;
    }
  }
  UNLOCK(&m->system->fds.lock);
  for (i = 0; i < n; ++i) {
    VfsFsync(p[i]);
  }
  free(p);
  return enosys();
#endif
}

static int CheckSyncable(int fildes) {
#ifndef __linux
  // FreeBSD doesn't return EINVAL like Linux does when trying to
  // synchronize character devices, e.g. /dev/null. An unresolved
  // question though is if FreeBSD actually does something here.
  struct stat st;
  if (!VfsFstat(fildes, &st) &&  //
      (S_ISCHR(st.st_mode) ||    //
       S_ISFIFO(st.st_mode) ||   //
       S_ISLNK(st.st_mode) ||    //
       S_ISSOCK(st.st_mode))) {
    return einval();
  }
#endif
  return 0;
}

static int SysFsync(struct Machine *m, i32 fildes) {
  struct Fd *fd;
  if (!(fd = GetAndLockFd(m, fildes))) return -1;
  fildes = fd->fildes;
  UnlockFd(fd);
  if (CheckSyncable(fildes) == -1) return -1;
#ifdef F_FULLSYNC
  int rc;
  // MacOS fsync() provides weaker guarantees than Linux fsync()
  // https://mjtsai.com/blog/2022/02/17/apple-ssd-benchmarks-and-f_fullsync/
  if ((rc = VfsFcntl(fildes, F_FULLFSYNC, 0))) {
    // If the FULLFSYNC failed, fall back to attempting an fsync(). It
    // shouldn't be possible for fullfsync to fail on the local file
    // system (on OSX), so failure indicates that FULLFSYNC isn't
    // supported for this file system. So, attempt an fsync and (for
    // now) ignore the overhead of a superfluous fcntl call. It'd be
    // better to detect fullfsync support once and avoid the fcntl call
    // every time sync is called. ──Quoth SQLite (os_unix.c) It's also
    // possible for F_FULLFSYNC to fail on Cosmopolitan Libc when our
    // binary isn't running on MacOS.
    rc = VfsFsync(fildes);
  }
  return rc;
#else
  return VfsFsync(fildes);
#endif
}

static int SysFdatasync(struct Machine *m, i32 fildes) {
  struct Fd *fd;
  if (!(fd = GetAndLockFd(m, fildes))) return -1;
  fildes = fd->fildes;
  UnlockFd(fd);
  if (CheckSyncable(fildes) == -1) return -1;
#ifdef F_FULLSYNC
  int rc;
  if ((rc = VfsFcntl(fildes, F_FULLFSYNC, 0))) {
    rc = VfsFsync(fildes);
  }
  return rc;
#elif defined(__APPLE__)
  // fdatasync() on HFS+ doesn't yet flush the file size if it changed
  // correctly so currently we default to the macro that redefines
  // fdatasync() to fsync(). ──Quoth SQLite (os_unix.c)
  return VfsFsync(fildes);
#elif defined(__HAIKU__)
  // Haiku doesn't have fdatasync() yet
  return VfsFsync(fildes);
#else
  return VfsFdatasync(fildes);
#endif
}

static int SysChdir(struct Machine *m, i64 path) {
#ifdef OWC_WASM
  if (OwcSpawnProbeIsActive(m)) {
    return OwcSpawnProbeChdir(m, LoadStr(m, path));
  }
#endif
  return VfsChdir(LoadStr(m, path));
}

static int SysFchdir(struct Machine *m, i32 fildes) {
#ifdef OWC_WASM
  if (OwcSpawnProbeIsActive(m)) {
    return enosys();
  }
#endif
  return VfsFchdir(fildes);
}

static int XlatLock(int x) {
  switch (x) {
    case LOCK_UN_LINUX:
      return LOCK_UN;
    case LOCK_SH_LINUX:
      return LOCK_SH;
    case LOCK_SH_LINUX | LOCK_NB_LINUX:
      return LOCK_SH | LOCK_NB;
    case LOCK_EX_LINUX:
      return LOCK_EX;
    case LOCK_EX_LINUX | LOCK_NB_LINUX:
      return LOCK_EX | LOCK_NB;
    default:
      LOGF("bad flock() type: %#x", x);
      return einval();
  }
}

static int SysFlock(struct Machine *m, i32 fd, i32 lock) {
  if ((lock = XlatLock(lock)) == -1) return -1;
  return VfsFlock(OwcSysFdToVfs(m, fd), lock);
}

static int SysShutdown(struct Machine *m, i32 fd, i32 how) {
  return VfsShutdown(OwcSysFdToVfs(m, fd), XlatShutdown(how));
}

static int SysListen(struct Machine *m, i32 fd, i32 backlog) {
  return VfsListen(OwcSysFdToVfs(m, fd), backlog);
}

static int SysMkdirat(struct Machine *m, i32 dirfd, i64 path, i32 mode) {
  return VfsMkdir(GetDirFildes(dirfd), LoadStr(m, path), mode);
}

static int SysMkdir(struct Machine *m, i64 path, i32 mode) {
  return SysMkdirat(m, AT_FDCWD_LINUX, path, mode);
}

static int SysFchmod(struct Machine *m, i32 fd, u32 mode) {
  return VfsFchmod(OwcSysFdToVfs(m, fd), mode);
}

static int SysFchmodat(struct Machine *m, i32 dirfd, i64 path, u32 mode) {
  return VfsChmod(GetDirFildes(dirfd), LoadStr(m, path), mode, 0);
}

static int SysFcntlLock(struct Machine *m, int systemfd, int cmd, i64 arg) {
  int rc;
  int whence;
  int syscmd;
  struct flock flock;
  struct flock_linux flock_linux;
  if (CopyFromUserRead(m, &flock_linux, arg, sizeof(flock_linux))) {
    return -1;
  }
  if (cmd == F_SETLK_LINUX) {
    syscmd = F_SETLK;
  } else if (cmd == F_SETLKW_LINUX) {
    syscmd = F_SETLKW;
  } else {
    syscmd = F_GETLK;
  }
  memset(&flock, 0, sizeof(flock));
  if (Read16(flock_linux.type) == F_RDLCK_LINUX) {
    flock.l_type = F_RDLCK;
  } else if (Read16(flock_linux.type) == F_WRLCK_LINUX) {
    flock.l_type = F_WRLCK;
  } else if (Read16(flock_linux.type) == F_UNLCK_LINUX) {
    flock.l_type = F_UNLCK;
  } else {
    return einval();
  }
  if ((whence = XlatWhence(Read16(flock_linux.whence))) == -1) return -1;
  flock.l_whence = whence;
  flock.l_start = Read64(flock_linux.start);
  flock.l_len = Read64(flock_linux.len);
#ifdef OWC_WASM
  // The host VFS has no record-lock primitive (HostfsFcntl only handles
  // F_GETFL/F_SETFL), so serve locks from the instance-local table in
  // owclocks.c. sqlite is the load-bearing consumer: without this, every
  // F_SETLK returned EINVAL and sqlite reported "disk I/O error (3850)"
  // on any database open (codex's ~/.codex/state_5.sqlite among them).
  {
    struct Fd *fd;
    struct stat st;
    struct OwcLockInfo info;
    int vfsfd;
    i64 base, start, len, end;
    if (!(fd = GetAndLockFd(m, systemfd))) return -1;
    vfsfd = fd->fildes;
    UnlockFd(fd);
    if (flock.l_whence == SEEK_SET) {
      base = 0;
    } else if (flock.l_whence == SEEK_CUR) {
      if ((base = VfsSeek(vfsfd, 0, SEEK_CUR)) == -1) return -1;
    } else {
      if (VfsFstat(vfsfd, &st) == -1) return -1;
      base = st.st_size;
    }
    if (VfsFstat(vfsfd, &st) == -1) return -1;
    start = base + flock.l_start;
    len = flock.l_len;
    if (len < 0) {
      start += len;
      len = -len;
    }
    if (start < 0) return einval();
    end = len ? start + len : OWC_LOCK_EOF;
    if (syscmd == F_GETLK) {
      OwcLocksTest(st.st_dev, st.st_ino, m->system->pid, flock.l_type, start,
                   end, &info);
      if (info.type == -1) {
        flock.l_type = F_UNLCK;
      } else {
        flock.l_type = info.type;
        flock.l_whence = SEEK_SET;
        flock.l_start = info.start;
        flock.l_len = info.end == OWC_LOCK_EOF ? 0 : info.end - info.start;
        flock.l_pid = info.pid;
      }
      rc = 0;
    } else {
      // F_SETLKW is served as a non-blocking attempt: a conflict returns
      // EAGAIN and the caller retries (sqlite's busy handler polls).
      // Blocking would need a scheduler park keyed on lock release.
      rc = OwcLocksApply(st.st_dev, st.st_ino, m->system->pid, flock.l_type,
                         start, end);
    }
  }
#else
  RESTARTABLE(rc = VfsFcntl(systemfd, syscmd, &flock));
#endif
  if (rc != -1 && syscmd == F_GETLK) {
    if (flock.l_type == F_RDLCK) {
      Write16(flock_linux.type, F_RDLCK_LINUX);
    } else if (flock.l_type == F_WRLCK) {
      Write16(flock_linux.type, F_WRLCK_LINUX);
    } else {
      Write16(flock_linux.type, F_UNLCK_LINUX);
    }
    if (flock.l_whence == SEEK_END) {
      Write16(flock_linux.whence, SEEK_END_LINUX);
    } else if (flock.l_whence == SEEK_CUR) {
      Write16(flock_linux.whence, SEEK_CUR_LINUX);
    } else {
      Write16(flock_linux.whence, SEEK_SET_LINUX);
    }
    Write64(flock_linux.start, flock.l_start);
    Write64(flock_linux.len, flock.l_len);
    Write32(flock_linux.pid, flock.l_pid);
    CopyToUserWrite(m, arg, &flock_linux, sizeof(flock_linux));
  }
  return rc;
}

#ifdef HAVE_F_GETOWN_EX
static int UnxlatFownerType(int type) {
  if (type == F_OWNER_TID) return F_OWNER_TID_LINUX;
  if (type == F_OWNER_PID) return F_OWNER_PID_LINUX;
  if (type == F_OWNER_PGRP) return F_OWNER_PGRP_LINUX;
  LOGF("unknown f_owner_ex::type %d", type);
  return einval();
}
#endif

#ifdef F_SETOWN
static int SysFcntlSetownEx(struct Machine *m, i32 fildes, i64 addr) {
  const struct f_owner_ex_linux *gowner;
  if (!(gowner = (const struct f_owner_ex_linux *)SchlepR(m, addr,
                                                          sizeof(*gowner)))) {
    return -1;
  }
#ifdef HAVE_F_GETOWN_EX
  struct f_owner_ex howner;
  switch (Read32(gowner->type)) {
    case F_OWNER_TID_LINUX:
      howner.type = F_OWNER_TID;
      howner.pid = (i32)Read32(gowner->pid);
      break;
    case F_OWNER_PID_LINUX:
      howner.type = F_OWNER_PID;
      howner.pid = (i32)Read32(gowner->pid);
      break;
    case F_OWNER_PGRP_LINUX:
      howner.type = F_OWNER_PGRP;
      howner.pid = (i32)Read32(gowner->pid);
      break;
    default:
      LOGF("unknown f_owner_ex::type %" PRId32, Read32(gowner->type));
      return einval();
  }
  return VfsFcntl(fildes, F_SETOWN_EX, &howner);
#else
  pid_t pid;
  switch (Read32(gowner->type)) {
    case F_OWNER_PID_LINUX:
      pid = (i32)Read32(gowner->pid);
      break;
    case F_OWNER_PGRP_LINUX:
      pid = (i32)-Read32(gowner->pid);
      break;
    case F_OWNER_TID_LINUX:
      // POSIX doesn't specify fcntl() as applying per-thread
      if (!(pid = (i32)Read32(gowner->pid)) || pid == m->system->pid) {
        break;
      }
      // fallthrough
    default:
      LOGF("unknown f_owner_ex::type %" PRId32, Read32(gowner->type));
      return einval();
  }
  return VfsFcntl(fildes, F_SETOWN, pid);
#endif
}
#endif

#ifdef F_GETOWN
static int SysFcntlGetownEx(struct Machine *m, i32 fildes, i64 addr) {
  int rc;
  struct f_owner_ex_linux gowner;
  if (!IsValidMemory(m, addr, sizeof(gowner), PROT_WRITE)) return -1;
#ifdef HAVE_F_GETOWN_EX
  int type;
  struct f_owner_ex howner;
  if ((rc = VfsFcntl(fildes, F_GETOWN_EX, &howner)) != -1) {
    if ((type = UnxlatFownerType(howner.type)) != -1) {
      Write32(gowner.type, type);
      Write32(gowner.pid, howner.pid);
      CopyToUserWrite(m, addr, &gowner, sizeof(gowner));
    } else {
      rc = -1;
    }
  }
#else
  if ((rc = VfsFcntl(fildes, F_GETOWN)) != -1) {
    if (rc >= 0) {
      Write32(gowner.type, F_OWNER_PID_LINUX);
      Write32(gowner.pid, rc);
    } else {
      Write32(gowner.type, F_OWNER_PGRP_LINUX);
      Write32(gowner.pid, -rc);
    }
    CopyToUserWrite(m, addr, &gowner, sizeof(gowner));
  }
#endif
  return rc;
}
#endif

static int SysFcntl(struct Machine *m, i32 fildes, i32 cmd, i64 arg) {
  int rc, fl;
  struct Fd *fd;
#ifdef OWC_WASM
  if (OwcSpawnProbeIsActive(m)) {
    return OwcSpawnProbeFcntl(m, fildes, cmd, arg);
  }
#endif
  if (cmd == F_DUPFD_LINUX) {
    return SysDupf(m, fildes, arg, F_DUPFD);
  } else if (cmd == F_DUPFD_CLOEXEC_LINUX) {
    return SysDupf(m, fildes, arg, F_DUPFD_CLOEXEC);
  }
  if (!(fd = GetAndLockFd(m, fildes))) return -1;
  if (cmd == F_GETFD_LINUX) {
    rc = (fd->oflags & O_CLOEXEC) ? FD_CLOEXEC_LINUX : 0;
  } else if (cmd == F_GETFL_LINUX) {
    rc = UnXlatOpenFlags(FdOflags(fd));
  } else if (cmd == F_SETFD_LINUX) {
    if (!(arg & ~FD_CLOEXEC_LINUX)) {
#ifdef OWC_SYNTH_FDS
      if (OwcFdIsSyntheticFd(fd)
#ifdef OWC_WASM
          || OwcPtyIsCb(fd->cb)
#endif
      ) {
        fd->oflags &= ~O_CLOEXEC;
        if (arg) fd->oflags |= O_CLOEXEC;
        rc = 0;
      } else
#endif
      if (VfsFcntl(fd->fildes, F_SETFD, arg ? FD_CLOEXEC : 0) != -1) {
        fd->oflags &= ~O_CLOEXEC;
        if (arg) fd->oflags |= O_CLOEXEC;
        rc = 0;
      } else {
        rc = -1;
      }
    } else {
      rc = einval();
    }
  } else if (cmd == F_SETFL_LINUX) {
    fl = XlatOpenFlags(arg & (O_APPEND_LINUX | O_ASYNC_LINUX | O_DIRECT_LINUX |
                              O_NOATIME_LINUX | O_NDELAY_LINUX));
    if (fl == -1) {
      rc = -1;
    } else
#ifdef OWC_SYNTH_FDS
    if (OwcFdIsSyntheticFd(fd)
#ifdef OWC_WASM
        || OwcPtyIsCb(fd->cb)
#endif
    ) {
      SetFdStatusFlags(fd, SETFL_FLAGS, fl);
      rc = 0;
    } else
#endif
    if (VfsFcntl(fd->fildes, F_SETFL, fl) != -1) {
      SetFdStatusFlags(fd, SETFL_FLAGS, fl);
      rc = 0;
    } else {
      rc = -1;
    }
  } else if (cmd == F_SETLK_LINUX ||   //
             cmd == F_SETLKW_LINUX ||  //
             cmd == F_GETLK_LINUX) {
    UnlockFd(fd);
    return SysFcntlLock(m, fildes, cmd, arg);
#ifdef F_SETOWN
  } else if (cmd == F_SETOWN_LINUX) {
    rc = VfsFcntl(fd->fildes, F_SETOWN, arg);
#endif
#ifdef F_GETOWN
  } else if (cmd == F_GETOWN_LINUX) {
    rc = VfsFcntl(fd->fildes, F_GETOWN);
#endif
#ifndef DISABLE_NONPOSIX
#ifdef HAVE_F_GETOWN_EX
  } else if (cmd == F_SETOWN_EX_LINUX) {
    rc = SysFcntlSetownEx(m, fd->fildes, arg);
#endif
#ifdef HAVE_F_GETOWN_EX
  } else if (cmd == F_GETOWN_EX_LINUX) {
    rc = SysFcntlGetownEx(m, fd->fildes, arg);
#endif
#endif
#ifdef OWC_WASM
  } else if (cmd == F_ADD_SEALS_LINUX || cmd == F_GET_SEALS_LINUX) {
    // memfd sealing, accept-and-ignore: F_ADD_SEALS pretends to apply
    // (weston seals F_SEAL_SHRINK after memfd_create and checks the
    // return value), F_GET_SEALS reports no seals. Files that didn't
    // come from memfd_create get EINVAL like Linux.
    if (fd->path && !strncmp(fd->path, OWC_MEMFD_PATH_PREFIX,
                             strlen(OWC_MEMFD_PATH_PREFIX))) {
      rc = 0;
    } else {
      rc = einval();
    }
#endif
  } else {
    LOGF("missing fcntl() command %" PRId32, cmd);
#ifdef OWC_WASM
    OwcTraceMissing("fcntl cmd", cmd);
#endif
    rc = einval();
  }
  UnlockFd(fd);
  return rc;
}

static ssize_t SysReadlinkat(struct Machine *m, int dirfd, i64 path,
                             i64 bufaddr, i64 bufsiz) {
  char *buf;
  ssize_t rc;
  // This system call raises EINVAL when "bufsiz is not positive."
  // ──Quoth the Linux Programmer's Manual § readlink(2). Some libc
  // implementations (e.g. Musl) consider it to be posixly incorrect.
  if (bufsiz <= 0) return einval();
  if (!(buf = (char *)AddToFreeList(m, malloc(bufsiz)))) return -1;
  if ((rc = VfsReadlink(GetDirFildes(dirfd), LoadStr(m, path), buf, bufsiz)) !=
      -1) {
    if (CopyToUserWrite(m, bufaddr, buf, rc) == -1) rc = -1;
  }
  return rc;
}

static int SysChmod(struct Machine *m, i64 path, u32 mode) {
  return SysFchmodat(m, AT_FDCWD_LINUX, path, mode);
}

static int SysTruncate(struct Machine *m, i64 pathaddr, i64 length) {
  int rc, fd;
  const char *path;
  if (length < 0) return einval();
  if (length > NUMERIC_MAX(off_t)) return eoverflow();
  if (!(path = LoadStr(m, pathaddr))) return -1;
  RESTARTABLE(fd = VfsOpen(AT_FDCWD, path, O_RDWR | O_CLOEXEC, 0));
  if (fd == -1) return -1;
  rc = VfsFtruncate(fd, length);
  VfsClose(fd);
  return rc;
}

static int SysSymlinkat(struct Machine *m, i64 targetpath, i32 newdirfd,
                        i64 linkpath) {
  return VfsSymlink(LoadStr(m, targetpath), GetDirFildes(newdirfd),
                    LoadStr(m, linkpath));
}

static int SysSymlink(struct Machine *m, i64 targetpath, i64 linkpath) {
  return SysSymlinkat(m, targetpath, AT_FDCWD_LINUX, linkpath);
}

static int SysReadlink(struct Machine *m, i64 path, i64 bufaddr, u64 size) {
  return SysReadlinkat(m, AT_FDCWD_LINUX, path, bufaddr, size);
}

static int SysMknodat(struct Machine *m, i32 dirfd, i64 path, i32 mode,
                      u64 dev) {
  _Static_assert(S_IFIFO == 0010000, "");   // pipe
  _Static_assert(S_IFCHR == 0020000, "");   // character device
  _Static_assert(S_IFDIR == 0040000, "");   // directory
  _Static_assert(S_IFBLK == 0060000, "");   // block device
  _Static_assert(S_IFREG == 0100000, "");   // regular file
  _Static_assert(S_IFLNK == 0120000, "");   // symbolic link
  _Static_assert(S_IFSOCK == 0140000, "");  // socket
  _Static_assert(S_IFMT == 0170000, "");    // mask of file types above
  if ((mode & S_IFMT) == S_IFIFO) {
    return VfsMkfifo(GetDirFildes(dirfd), LoadStr(m, path), mode & ~S_IFMT);
  } else {
    LOGF("mknod mode %#o not supported yet", mode);
    return enosys();
  }
}

static int SysMknod(struct Machine *m, i64 path, i32 mode, u64 dev) {
  return SysMknodat(m, AT_FDCWD_LINUX, path, mode, dev);
}

static int XlatPrio(int x) {
#ifdef OWC_WASM
  switch (x) {
    case 0:
    case 1:
    case 2:
      return x;
    default:
      return -1;
  }
#else
  switch (x) {
    XLAT(0, PRIO_PROCESS);
    XLAT(1, PRIO_PGRP);
    XLAT(2, PRIO_USER);
    default:
      return -1;
  }
#endif
}

static int SysGetpriority(struct Machine *m, i32 which, u32 who) {
#ifdef OWC_WASM
  (void)m;
  (void)who;
  if (XlatPrio(which) == -1) return einval();
  return 20;
#else
  int rc;
  errno = 0;
  rc = getpriority(XlatPrio(which), who);
  if (rc == -1 && errno) return -1;
  return MAX(-20, MIN(19, rc)) + 20;
#endif
}

static int SysSetpriority(struct Machine *m, i32 which, u32 who, int prio) {
#ifdef OWC_WASM
  (void)m;
  (void)who;
  (void)prio;
  if (XlatPrio(which) == -1) return einval();
  return 0;
#else
  return setpriority(XlatPrio(which), who, prio);
#endif
}

static int XlatUnlinkatFlags(int x) {
  int res = 0;
  if (x & AT_REMOVEDIR_LINUX) {
    res |= AT_REMOVEDIR;
    x &= ~AT_REMOVEDIR_LINUX;
  }
  if (x) {
    LOGF("%s() flags %#x not supported", "unlinkat", x);
    return einval();
  }
  return res;
}

static int SysUnlinkat(struct Machine *m, i32 dirfd, i64 pathaddr, i32 flags) {
  int rc;
  const char *path;
  dirfd = GetDirFildes(dirfd);
  if ((flags = XlatUnlinkatFlags(flags)) == -1) return -1;
  if (!(path = LoadStr(m, pathaddr))) return -1;
#ifdef OWC_WASM
  {
    static char shmbuf[OWC_SHM_REDIRECT_BUF];
    path = OwcShmRedirectPath(path, shmbuf, sizeof(shmbuf));  // shm_unlink
  }
#endif
  rc = VfsUnlink(dirfd, path, flags);
#if !defined(__linux) && !defined(OWC_WASM)
  // POSIX.1 says unlink(directory) raises EPERM but on Linux
  // it always raises EISDIR, which is so much less ambiguous
  if (rc == -1 && !flags && errno == EPERM) {
    struct stat st;
    if (!fstatat(dirfd, path, &st, 0) && S_ISDIR(st.st_mode)) {
      errno = EISDIR;
    } else {
      errno = EPERM;
    }
  }
#endif
  return rc;
}

static int SysUnlink(struct Machine *m, i64 pathaddr) {
  return SysUnlinkat(m, AT_FDCWD_LINUX, pathaddr, 0);
}

static int SysRmdir(struct Machine *m, i64 path) {
  return SysUnlinkat(m, AT_FDCWD_LINUX, path, AT_REMOVEDIR_LINUX);
}

static int SysRenameat2(struct Machine *m, int srcdirfd, i64 srcpath,
                        int dstdirfd, i64 dstpathaddr, i32 flags) {
  struct stat st;
  i32 unsupported;
  const char *dstpath;
  i32 supported = RENAME_NOREPLACE_LINUX;
  if ((unsupported = flags & ~supported)) {
    LOGF("%s flags not supported yet: %#" PRIx32, "renameat2", unsupported);
    return einval();
  }
  if (!(dstpath = LoadStr(m, dstpathaddr))) return -1;
  // TODO: check for renameat2 in configure script
  if ((flags & RENAME_NOREPLACE_LINUX) &&
      !VfsStat(GetDirFildes(dstdirfd), dstpath, &st, AT_SYMLINK_NOFOLLOW)) {
    errno = EEXIST;
    return -1;
  }
  return VfsRename(GetDirFildes(srcdirfd), LoadStr(m, srcpath),
                   GetDirFildes(dstdirfd), dstpath);
}

static int SysRenameat(struct Machine *m, int srcdirfd, i64 srcpath,
                       int dstdirfd, i64 dstpath) {
  return SysRenameat2(m, srcdirfd, srcpath, dstdirfd, dstpath, 0);
}

static int SysRename(struct Machine *m, i64 src, i64 dst) {
  return SysRenameat(m, AT_FDCWD_LINUX, src, AT_FDCWD_LINUX, dst);
}

static int XlatLinkatFlags(int x) {
  int res = 0;
  if (x & AT_SYMLINK_NOFOLLOW_LINUX) {
    x &= ~AT_SYMLINK_NOFOLLOW_LINUX;  // default behavior
  }
  if (x & AT_SYMLINK_FOLLOW_LINUX) {
    res |= AT_SYMLINK_FOLLOW;
    x &= ~AT_SYMLINK_FOLLOW_LINUX;
  }
  if (x) {
    LOGF("%s() flags %d not supported", "linkat", x);
    return -1;
  }
  return res;
}

static i32 SysLinkat(struct Machine *m,  //
                     i32 olddirfd,       //
                     i64 oldpath,        //
                     i32 newdirfd,       //
                     i64 newpath,        //
                     i32 flags) {
  return VfsLink(GetDirFildes(olddirfd), LoadStr(m, oldpath),
                 GetDirFildes(newdirfd), LoadStr(m, newpath),
                 XlatLinkatFlags(flags));
}

static int SysLink(struct Machine *m, i64 existingpath, i64 newpath) {
  return SysLinkat(m, AT_FDCWD_LINUX, existingpath, AT_FDCWD_LINUX, newpath, 0);
}

static bool IsBlinkSig(struct System *s, int sig) {
  unassert(1 <= sig && sig <= 64);
  return !!(s->blinksigs & ((u64)1 << (sig - 1)));
}

static void ResetTimerDispositions(struct System *s) {
#ifdef OWC_WASM
  (void)s;
#else
  struct itimerval it;
  memset(&it, 0, sizeof(it));
  setitimer(ITIMER_REAL, &it, 0);
#endif
}

static void ResetSignalDispositions(struct System *s) {
  int sig;
  int syssig;
  LOCK(&s->sig_lock);
  for (sig = 1; sig <= 64; ++sig) {
    if (!IsBlinkSig(s, sig) &&
        Read64(s->hands[sig - 1].handler) != SIG_IGN_LINUX &&
        Read64(s->hands[sig - 1].handler) != SIG_DFL_LINUX &&
        (syssig = XlatSignal(sig)) != -1) {
      Write64(s->hands[sig - 1].handler, SIG_DFL_LINUX);
      signal(syssig, SIG_DFL);
    }
  }
  UNLOCK(&s->sig_lock);
}

static void ExecveBlink(struct Machine *m, char *prog, char **argv,
                        char **envp) {
  char *execfn;
  sigset_t block;
  if (m->system->exec) {
    // it's worth blocking signals on the outside of the if statement
    // since open() during the executable check, might possibly EINTR
    // and the same could apply to calling close() on our cloexec fds
    execfn = prog;
    sigfillset(&block);
    unassert(!pthread_sigmask(SIG_BLOCK, &block, &m->system->exec_sigmask));
    if (CanEmulateExecutable(m, &prog, &argv)) {
      // point of no return
      // prog/argv/envp are copied onto the freelist
      m->sysdepth = 0;
      CollectPageLocks(m);
      // TODO(jart): Prevent possibility of stack overflow.
      SYS_LOGF("m->system->exec(%s)", prog);
      SysCloseExec(m->system);
      ResetTimerDispositions(m->system);
      ResetSignalDispositions(m->system);
      _Exit(m->system->exec(execfn, prog, argv, envp));
    }
    unassert(!pthread_sigmask(SIG_SETMASK, &m->system->exec_sigmask, 0));
  }
}

#ifdef OWC_WASM
static void OwcMoveFdTableForExec(struct System *dst, struct System *src) {
  LOCK(&src->fds.lock);
  LOCK(&dst->fds.lock);
  dst->fds.list = src->fds.list;
  src->fds.list = 0;
  UNLOCK(&dst->fds.lock);
  UNLOCK(&src->fds.lock);
}

static void OwcCopyExecSystemState(struct System *dst, struct System *src) {
  int i;
  dst->pid = src->pid;
  dst->owc_sid = OwcSystemSid(src);
  dst->owc_pgid = OwcSystemPgid(src);
  dst->exec = src->exec;
  dst->redraw = src->redraw;
  dst->onfilemap = src->onfilemap;
  dst->onsymbols = src->onsymbols;
  dst->onbinbase = src->onbinbase;
  dst->onlongbranch = src->onlongbranch;
  dst->onromwriteattempt = src->onromwriteattempt;
  memcpy(dst->rlim, src->rlim, sizeof(dst->rlim));
  for (i = 1; i <= 64; ++i) {
    if (Read64(src->hands[i - 1].handler) == SIG_IGN_LINUX) {
      Write64(dst->hands[i - 1].handler, SIG_IGN_LINUX);
    }
  }
  // execve() preserves cwd (unlike the executable identity, which
  // LoadProgram()/ProcfsRegisterExe() will register fresh for dst).
  VfsInheritCwd(dst, src);
}

static void OwcOwnLoadedElfStrings(struct System *s) {
  s->elf.execfn = OwcStrdup(s->elf.execfn);
  s->elf.prog = OwcStrdup(s->elf.prog);
}

static int OwcExecveCoop(struct Machine *m, char *prog, char **argv,
                         char **envp) {
  char *execfn;
  struct System *s2;
  struct Machine *m2;
  execfn = prog;
  if (!CanEmulateExecutable(m, &prog, &argv)) return -1;
  if (!(s2 = NewSystem(XED_MACHINE_MODE_LONG))) return -1;
  OwcCopyExecSystemState(s2, m->system);
  if (OwcSchedSetPpid(s2, OwcSchedGetPpid(m->system)) == -1) {
    FreeSystem(s2);
    return -1;
  }
  if (!(m2 = NewMachine(s2, 0))) {
    OwcSchedForgetSystem(s2);
    FreeSystem(s2);
    return -1;
  }
  m->sysdepth = 0;
  CollectPageLocks(m);
  SysCloseExec(m->system);
  ResetTimerDispositions(m->system);
  ResetSignalDispositions(m->system);
  OwcMoveFdTableForExec(s2, m->system);
  // Past the point of no return (fds moved, LoadProgram exits the process
  // on failure): release the dying System's direct-map partition NOW so
  // the exec'd image's fresh System can claim it back in LoadProgram.
  // Nothing executes the old System after this point; its stale PTEs may
  // keep referencing the partition through g_hostpages slots, but
  // FreeSystem's teardown never writes through them (FreePage's
  // PAGE_DIRECT arm only adjusts accounting). This is what keeps exec
  // churn at a steady-state partition count instead of forcing every
  // exec'd process to run paged (the Phase-1 limitation).
  OwcDmRelease(m->system);
  m2->tid = s2->pid;
  m2->sigmask = m->sigmask;
  LoadProgram(m2, OwcStrdup(execfn), prog, argv, envp, NULL);
  OwcOwnLoadedElfStrings(s2);
  OwcSchedReplaceCurrent(m, m2);
}
#endif

static int SysExecve(struct Machine *m, i64 pa, i64 aa, i64 ea) {
  char *prog, **argv, **envp;
  if (!(prog = CopyStr(m, pa))) return -1;
  if (!(argv = CopyStrList(m, aa))) return -1;
  if (!(envp = CopyStrList(m, ea))) return -1;
#ifdef OWC_WASM
  OWC_DBG("execve(prog=%s) pid=%d tid=%d sched_active=%d\n", prog ? prog : "(null)",
          m->system->pid, m->tid, OwcSchedIsActive());
  if (OwcSpawnProbeIsActive(m)) {
    OwcSpawnProbeExecve(m, prog, argv, envp);
  }
  if (OwcSchedIsActive()) {
    int rc = OwcExecveCoop(m, prog, argv, envp);
    OWC_DBG("execve() OwcExecveCoop -> %d errno=%d\n", rc, rc == -1 ? errno : 0);
    return rc;
  }
#endif
  LOCK(&m->system->exec_lock);
  ExecveBlink(m, prog, argv, envp);
  SYS_LOGF("execve(%s)", prog);
  VfsExecve(prog, argv, envp);
  UNLOCK(&m->system->exec_lock);
  return -1;
}

static int SysWait4(struct Machine *m, int pid, i64 opt_out_wstatus_addr,
                    int options, i64 opt_out_rusage_addr) {
  int rc;
  int wstatus;
  i32 gwstatus;
  u8 gwstatusb[4];
  struct rusage hrusage;
  struct rusage_linux grusage;
  if ((options = XlatWait(options)) == -1) return -1;
  if ((opt_out_wstatus_addr && !IsValidMemory(m, opt_out_wstatus_addr,
                                              sizeof(gwstatusb), PROT_WRITE)) ||
      (opt_out_rusage_addr &&
       !IsValidMemory(m, opt_out_rusage_addr, sizeof(grusage), PROT_WRITE))) {
    return -1;
  }
#ifdef OWC_WASM
  if (OwcWaitSpawnChild(pid, options, &rc, &gwstatus, &hrusage)) {
    if (rc != -1 && rc != 0) {
      if (opt_out_wstatus_addr) {
        Write32(gwstatusb, gwstatus);
        CopyToUserWrite(m, opt_out_wstatus_addr, gwstatusb,
                        sizeof(gwstatusb));
      }
      if (opt_out_rusage_addr) {
        XlatRusageToLinux(&grusage, &hrusage);
        CopyToUserWrite(m, opt_out_rusage_addr, &grusage, sizeof(grusage));
      }
    }
    return rc;
  }
  rc = OwcSchedWaitChild(m, pid, options, opt_out_wstatus_addr,
                         opt_out_rusage_addr);
  if (!(rc == -1 && errno == ENOSYS)) return rc;
  errno = ECHILD;
  return -1;
#else
#ifdef HAVE_WAIT4
  RESTARTABLE(rc = wait4(pid, &wstatus, options, &hrusage));
#else
  memset(&hrusage, 0, sizeof(hrusage));
  if (opt_out_rusage_addr && (!pid || pid == -1)) {
    LOGF("wait4(rusage) with indeterminate pid not possible on this platform");
  } else {
    getrusage(pid < 0 ? -pid : pid, &hrusage);
  }
  RESTARTABLE(rc = waitpid(pid, &wstatus, options));
#endif
#endif
  if (rc != -1 && rc != 0) {
    if (opt_out_wstatus_addr) {
#ifdef WIFCONTINUED
      if (WIFCONTINUED(wstatus)) {
        gwstatus = 0xffff;
        SYS_LOGF("pid %d continued", rc);
      } else
#endif
          if (WIFEXITED(wstatus)) {
        int exitcode;
        exitcode = WEXITSTATUS(wstatus) & 255;
        gwstatus = exitcode << 8;
        SYS_LOGF("pid %d exited %d", rc, exitcode);
      } else if (WIFSTOPPED(wstatus)) {
        int stopsig;
        stopsig = UnXlatSignal(WSTOPSIG(wstatus));
        gwstatus = stopsig << 8 | 127;
        SYS_LOGF("pid %d stopped %s", rc, DescribeSignal(stopsig));
      } else {
        int termsig;
        unassert(WIFSIGNALED(wstatus));
        termsig = UnXlatSignal(WTERMSIG(wstatus));
        SYS_LOGF("pid %d terminated %s", rc, DescribeSignal(termsig));
        gwstatus = termsig & 127;
      }
      Write32(gwstatusb, gwstatus);
      CopyToUserWrite(m, opt_out_wstatus_addr, gwstatusb, sizeof(gwstatusb));
    }
    if (opt_out_rusage_addr) {
      XlatRusageToLinux(&grusage, &hrusage);
      CopyToUserWrite(m, opt_out_rusage_addr, &grusage, sizeof(grusage));
    }
  }
  return rc;
}

static int SysGetrusage(struct Machine *m, i32 resource, i64 rusageaddr) {
  int rc;
  struct rusage hrusage;
  struct rusage_linux grusage;
  if ((rc = getrusage(XlatRusage(resource), &hrusage)) != -1) {
    XlatRusageToLinux(&grusage, &hrusage);
    if (CopyToUserWrite(m, rusageaddr, &grusage, sizeof(grusage)) == -1) {
      rc = -1;
    }
  }
  return rc;
}

static bool IsSupportedResourceLimit(int resource) {
#ifdef OWC_WASM
  return 0 <= resource && resource < RLIM_NLIMITS_LINUX;
#else
  return resource == RLIMIT_AS_LINUX ||    //
         resource == RLIMIT_DATA_LINUX ||  //
         resource == RLIMIT_NOFILE_LINUX;
#endif
}

static void GetResourceLimit_(struct Machine *m, int resource,
                              struct rlimit_linux *lux) {
  LOCK(&m->system->mmap_lock);
  memcpy(lux, m->system->rlim + resource, sizeof(*lux));
  UNLOCK(&m->system->mmap_lock);
}

static int SetResourceLimit(struct Machine *m, int resource,
                            const struct rlimit_linux *lux) {
  int rc;
  LOCK(&m->system->mmap_lock);
  if (Read64(lux->cur) <= Read64(m->system->rlim[resource].max) &&
      Read64(lux->max) <= Read64(m->system->rlim[resource].max)) {
    memcpy(m->system->rlim + resource, lux, sizeof(*lux));
    rc = 0;
  } else {
    rc = eperm();
  }
  UNLOCK(&m->system->mmap_lock);
  return rc;
}

static int SysGetrlimit(struct Machine *m, i32 resource, i64 rlimitaddr) {
#ifdef OWC_WASM
  struct rlimit_linux lux;
  if (IsSupportedResourceLimit(resource)) {
    GetResourceLimit_(m, resource, &lux);
    return CopyToUserWrite(m, rlimitaddr, &lux, sizeof(lux));
  }
  return einval();
#else
  int rc;
  struct rlimit rlim;
  struct rlimit_linux lux;
  if (IsSupportedResourceLimit(resource)) {
    GetResourceLimit_(m, resource, &lux);
    return CopyToUserWrite(m, rlimitaddr, &lux, sizeof(lux));
  }
  if ((rc = getrlimit(XlatResource(resource), &rlim)) != -1) {
    XlatRlimitToLinux(&lux, &rlim);
    if (CopyToUserWrite(m, rlimitaddr, &lux, sizeof(lux)) == -1) rc = -1;
  }
  return rc;
#endif
}

static int SysSetrlimit(struct Machine *m, i32 resource, i64 rlimitaddr) {
#ifdef OWC_WASM
  const struct rlimit_linux *lux;
  if (!(lux = (const struct rlimit_linux *)SchlepR(m, rlimitaddr,
                                                   sizeof(*lux)))) {
    return -1;
  }
  if (IsSupportedResourceLimit(resource)) {
    return SetResourceLimit(m, resource, lux);
  }
  return einval();
#else
  int sysresource;
  struct rlimit rlim;
  const struct rlimit_linux *lux;
  if (!(lux = (const struct rlimit_linux *)SchlepR(m, rlimitaddr,
                                                   sizeof(*lux)))) {
    return -1;
  }
  if (IsSupportedResourceLimit(resource)) {
    return SetResourceLimit(m, resource, lux);
  }
  if ((sysresource = XlatResource(resource)) == -1) return -1;
  XlatLinuxToRlimit(sysresource, &rlim, lux);
  return setrlimit(sysresource, &rlim);
#endif
}

static int SysPrlimit(struct Machine *m, i32 pid, i32 resource,
                      i64 new_rlimit_addr, i64 old_rlimit_addr) {
  if (pid && pid != m->system->pid) {
    return eperm();
  }
#ifndef TINY
  if ((old_rlimit_addr &&
       !IsValidMemory(m, old_rlimit_addr, sizeof(struct rlimit_linux),
                      PROT_WRITE)) &&
      (new_rlimit_addr &&
       !IsValidMemory(m, new_rlimit_addr, sizeof(struct rlimit_linux),
                      PROT_READ))) {
    return -1;
  }
#endif
  if ((old_rlimit_addr && SysGetrlimit(m, resource, old_rlimit_addr) == -1) ||
      (new_rlimit_addr && SysSetrlimit(m, resource, new_rlimit_addr) == -1)) {
    return -1;
  }
  return 0;
}

static int SysSysinfo(struct Machine *m, i64 siaddr) {
  struct sysinfo_linux si;
  if (sysinfo_linux(&si) == -1) return -1;
  CopyToUserWrite(m, siaddr, &si, sizeof(si));
  return 0;
}

static i64 SysGetcwd(struct Machine *m, i64 bufaddr, i64 size) {
  i64 res;
  size_t n;
  char buf[PATH_MAX + 1];
  if (size < 0) return enomem();
  if (VfsGetcwd(buf, sizeof(buf))) {
    n = strlen(buf) + 1;
    if (size < n) {
      res = erange();
    } else if (CopyToUserWrite(m, bufaddr, buf, n) != -1) {
      res = n;
    } else {
      res = -1;
    }
  } else {
    res = -1;
  }
  return res;
}

static ssize_t SysGetrandom(struct Machine *m, i64 a, size_t n, int f) {
  char *p;
  ssize_t rc;
  int besteffort, unsupported;
  besteffort = GRND_NONBLOCK_LINUX | GRND_RANDOM_LINUX;
  if ((unsupported = f & ~besteffort)) {
    LOGF("%s() flags %d not supported", "getrandom", unsupported);
    return einval();
  }
  if (n) {
    if (!(p = (char *)AddToFreeList(m, malloc(n)))) return -1;
    RESTARTABLE(rc = GetRandom(p, n, f));
    if (rc != -1) {
      if (CopyToUserWrite(m, a, p, rc) == -1) {
        rc = -1;
      }
    }
  } else {
    rc = 0;
  }
  return rc;
}

void OnSignal(int sig, siginfo_t *si, void *uc) {
  SIG_LOGF("OnSignal(%s)", DescribeSignal(UnXlatSignal(sig)));
  EnqueueSignal(g_machine, UnXlatSignal(sig));
}

static int SysSigaction(struct Machine *m, int sig, i64 act, i64 old,
                        u64 sigsetsize) {
  int syssig;
  u64 flags = 0;
  i64 handler = 0;
  bool isignored = false;
  struct sigaction syshand;
  struct sigaction_linux hand;
  u32 supported = SA_SIGINFO_LINUX |    //
                  SA_RESTART_LINUX |    //
                  SA_ONSTACK_LINUX |    //
                  SA_NODEFER_LINUX |    //
                  SA_RESTORER_LINUX |   //
                  SA_RESETHAND_LINUX |  //
#ifdef SA_NOCLDWAIT
                  SA_NOCLDWAIT_LINUX |  //
#endif
                  SA_NOCLDSTOP_LINUX;
  if (sigsetsize != 8) return einval();
  if (!(1 <= sig && sig <= 64)) return einval();
  if (sig == SIGKILL_LINUX || sig == SIGSTOP_LINUX) return einval();
  if (old && !IsValidMemory(m, old, sizeof(hand), PROT_WRITE)) return -1;
#ifdef OWC_WASM
  if (OwcSpawnProbeIsActive(m)) {
    if (act && CopyFromUserRead(m, &hand, act, sizeof(hand)) == -1) return -1;
    if (old) CopyToUserWrite(m, old, &m->system->hands[sig - 1], sizeof(hand));
    return 0;
  }
#endif
  memset(&hand, 0, sizeof(hand));
  if (act) {
    if (CopyFromUserRead(m, &hand, act, sizeof(hand)) == -1) return -1;
    flags = Read64(hand.flags);
    handler = Read64(hand.handler);
    if (handler == SIG_IGN_LINUX) {
      flags &= ~SA_NOCLDWAIT_LINUX;
    }
    if (flags & ~supported) {
      LOGF("unrecognized sigaction() flags: %#" PRIx64, flags & ~supported);
      return einval();
    }
    switch (handler) {
      case SIG_DFL_LINUX:
        isignored = IsSignalIgnoredByDefault(sig);
        break;
      case SIG_IGN_LINUX:
        isignored = true;
        break;
      default:
        if (!(flags & SA_RESTORER_LINUX)) {
          LOGF("sigaction() flags missing SA_RESTORER");
          return einval();
        }
        if (!IsValidMemory(m, Read64(hand.restorer), 1, PROT_EXEC)) {
          LOGF("sigaction() SA_RESTORER at %" PRIx64 " isn't executable",
               Read64(hand.restorer));
          return -1;
        }
        break;
    }
  }
  LOCK(&m->system->sig_lock);
  if (old) {
    CopyToUserWrite(m, old, &m->system->hands[sig - 1], sizeof(hand));
  }
  if (act) {
    m->system->hands[sig - 1] = hand;
    if (isignored) {
      m->signals &= ~((u64)1 << (sig - 1));
    }
    if ((syssig = XlatSignal(sig)) != -1 && !IsBlinkSig(m->system, sig)) {
      sigfillset(&syshand.sa_mask);
      syshand.sa_flags = SA_SIGINFO;
      if (flags & SA_NOCLDSTOP_LINUX) syshand.sa_flags |= SA_NOCLDSTOP;
#ifdef SA_NOCLDWAIT
      if (flags & SA_NOCLDWAIT_LINUX) syshand.sa_flags |= SA_NOCLDWAIT;
#endif
      switch (handler) {
        case SIG_DFL_LINUX:
          syshand.sa_handler = SIG_DFL;
          break;
        case SIG_IGN_LINUX:
          syshand.sa_handler = SIG_IGN;
          break;
        default:
          syshand.sa_sigaction = OnSignal;
          break;
      }
      if (sigaction(syssig, &syshand, 0)) {
        LOGF("system sigaction(%s) returned %s", DescribeSignal(sig),
             DescribeHostErrno(errno));
      }
    }
  }
  UNLOCK(&m->system->sig_lock);
  return 0;
}

static int SysGetitimer(struct Machine *m, int which, i64 curvaladdr) {
#ifdef OWC_WASM
  struct itimerval_linux git;
  if (UnXlatItimer(which) == -1) return -1;
  memset(&git, 0, sizeof(git));
  return CopyToUserWrite(m, curvaladdr, &git, sizeof(git));
#else
  int rc;
  struct itimerval it;
  struct itimerval_linux git;
  if ((rc = getitimer(UnXlatItimer(which), &it)) != -1) {
    XlatItimervalToLinux(&git, &it);
    CopyToUserWrite(m, curvaladdr, &git, sizeof(git));
  }
  return rc;
#endif
}

static int SysSetitimer(struct Machine *m, int which, i64 neuaddr,
                        i64 oldaddr) {
#ifdef OWC_WASM
  struct itimerval_linux gold;
  if (UnXlatItimer(which) == -1) return -1;
  if (neuaddr && !SchlepR(m, neuaddr, sizeof(gold))) return -1;
  if (oldaddr) {
    memset(&gold, 0, sizeof(gold));
    return CopyToUserWrite(m, oldaddr, &gold, sizeof(gold));
  }
  return 0;
#else
  int rc;
  struct itimerval_linux gold;
  struct itimerval neu, *neup, old;
  const struct itimerval_linux *git = 0;
  if ((neuaddr && !(git = (const struct itimerval_linux *)SchlepR(
                        m, neuaddr, sizeof(*git)))) ||
      (oldaddr && !IsValidMemory(m, oldaddr, sizeof(gold), PROT_WRITE))) {
    return -1;
  }
  if (git) {
    XlatLinuxToItimerval(&neu, git);
    neup = &neu;
  } else {
    neup = 0;
  }
  if ((rc = setitimer(UnXlatItimer(which), neup, &old)) != -1) {
    if (oldaddr) {
      XlatItimervalToLinux(&gold, &old);
      CopyToUserWrite(m, oldaddr, &gold, sizeof(gold));
    }
  }
  return rc;
#endif
}

static int SysNanosleep(struct Machine *m, i64 req, i64 rem) {
  struct timespec_linux gt;
  const struct timespec_linux *gtp;
  struct timespec ts, now, deadline;
  now = GetTime();
  if ((rem && !IsValidMemory(m, rem, sizeof(gtp), PROT_WRITE)) ||
      !(gtp = (const struct timespec_linux *)SchlepR(m, req, sizeof(*gtp)))) {
    return -1;
  }
  ts.tv_sec = Read64(gtp->sec);
  ts.tv_nsec = Read64(gtp->nsec);
  if (ts.tv_sec < 0) return einval();
  if (!(0 <= ts.tv_nsec && ts.tv_nsec < 1000000000)) return einval();
#ifdef OWC_COOP_SCHED
  if (OwcSchedIsActive()) {
    deadline = AddTime(GetMonotonic(), ts);
    OwcSchedSleep(m, &deadline, CLOCK_MONOTONIC_LINUX);
  }
#endif
  deadline = AddTime(now, ts);
  for (;;) {
    if (CompareTime(now, deadline) >= 0) return 0;
    ts = SubtractTime(deadline, now);
    if (nanosleep(&ts, 0)) {
      unassert(errno == EINTR);
      // this may run a guest signal handler before returning
      if (CheckInterrupt(m, false)) {
        // a signal was delivered or is about to be delivered
        if (rem) {
          // rem is only updated when -1 w/ eintr is returned
          now = GetTime();
          if (CompareTime(now, deadline) < 0) {
            ts = SubtractTime(deadline, now);
          } else {
            ts = GetZeroTime();
          }
          Write64(gt.sec, ts.tv_sec);
          Write64(gt.nsec, ts.tv_nsec);
          CopyToUserWrite(m, rem, &gt, sizeof(gt));
        }
        return -1;
      }
    }
    // sleep apis aren't nearly as fast and reliable as time apis
    // even if nanosleep() claims it slept the full time we check
    now = GetTime();
  }
}

static int SysClockNanosleep(struct Machine *m, int clock, int flags,
                             i64 reqaddr, i64 remaddr) {
  int rc;
  clock_t sysclock;
  struct timespec req, rem;
  struct timespec_linux gtimespec;
#ifdef OWC_WASM
  if (OwcXlatClock(clock, &sysclock) == -1) return -1;
#else
  if (XlatClock(clock, &sysclock) == -1) return -1;
#endif
  if (flags & ~TIMER_ABSTIME_LINUX) return einval();
  if (CopyFromUserRead(m, &gtimespec, reqaddr, sizeof(gtimespec)) == -1) {
    return -1;
  }
  req.tv_sec = Read64(gtimespec.sec);
  req.tv_nsec = Read64(gtimespec.nsec);
#ifdef OWC_COOP_SCHED
  if (OwcSchedIsActive()) {
    struct timespec deadline;
    int schedclock;
    if (req.tv_sec < 0) return einval();
    if (!(0 <= req.tv_nsec && req.tv_nsec < 1000000000)) return einval();
#ifdef OWC_WASM
    schedclock = OwcClockIsMonotonicFamily(clock) ? CLOCK_MONOTONIC_LINUX
                                                  : CLOCK_REALTIME_LINUX;
#else
    if (clock != CLOCK_REALTIME_LINUX && clock != CLOCK_MONOTONIC_LINUX) {
      return einval();
    }
    schedclock = clock;
#endif
    if (flags & TIMER_ABSTIME_LINUX) {
      deadline = req;
    } else {
      deadline = AddTime(schedclock == CLOCK_MONOTONIC_LINUX ? GetMonotonic()
                                                              : GetTime(),
                         req);
    }
    OwcSchedSleep(m, &deadline, schedclock);
  }
#endif
TryAgain:
#ifdef OWC_WASM
  if (flags & TIMER_ABSTIME_LINUX) {
    rc = enosys();
  } else {
    rc = nanosleep(&req, &rem);
  }
#else
#if defined(TIMER_ABSTIME) && !defined(__OpenBSD__)
  flags = flags & TIMER_ABSTIME_LINUX ? TIMER_ABSTIME : 0;
  if ((rc = clock_nanosleep(sysclock, flags, &req, &rem))) {
    errno = rc;
    rc = -1;
  }
#else
  if (!flags) {
    if (sysclock == CLOCK_REALTIME) {
      rc = nanosleep(&req, &rem);
    } else {
      rc = einval();
    }
  } else {
    struct timespec now;
    if (!(rc = clock_gettime(sysclock, &now))) {
      if (CompareTime(now, req) < 0) {
        req = SubtractTime(req, now);
        rc = nanosleep(&req, &rem);
      } else {
        rc = 0;
      }
    }
  }
#endif
#endif
  if (rc == -1 && errno == EINTR) {
    if (CheckInterrupt(m, false)) {
      if (!flags && remaddr) {
        Write64(gtimespec.sec, rem.tv_sec);
        Write64(gtimespec.nsec, rem.tv_nsec);
        CopyToUserWrite(m, remaddr, &gtimespec, sizeof(gtimespec));
      }
    } else {
      if (!flags) {
        req = rem;
      }
      goto TryAgain;
    }
  }
  return rc;
}

static int SigsuspendActual(struct Machine *m, u64 mask) {
  int rc;
  u64 oldmask;
  sigset_t block_host, oldmask_host;
  oldmask = m->sigmask;
  unassert(!sigfillset(&block_host));
  unassert(!pthread_sigmask(SIG_BLOCK, &block_host, &oldmask_host));
  m->sigmask = mask;
  SIG_LOGF("sigmask push %" PRIx64, m->sigmask);
  m->issigsuspend = true;
  NORESTART(rc, sigsuspend(&oldmask_host));
  m->issigsuspend = false;
  unassert(!pthread_sigmask(SIG_SETMASK, &oldmask_host, 0));
  m->sigmask = oldmask;
  SIG_LOGF("sigmask pop %" PRIx64, m->sigmask);
  return rc;
}

static int SigsuspendPolyfill(struct Machine *m, u64 mask) {
  long nanos;
  u64 oldmask;
  struct timespec ts;
  oldmask = m->sigmask;
  m->sigmask = mask;
  nanos = 1;
  while (!CheckInterrupt(m, false)) {
    if (nanos > 256) {
      if (nanos < 10 * 1000) {
#ifdef HAVE_SCHED_YIELD
        sched_yield();
#endif
      } else {
        ts = FromNanoseconds(nanos);
        if (nanosleep(&ts, 0)) {
          unassert(errno == EINTR);
          continue;
        }
      }
    }
    if (nanos < 100 * 1000 * 1000) {
      nanos <<= 1;
    }
  }
  m->sigmask = oldmask;
  return -1;
}

static int SysSigsuspend(struct Machine *m, i64 maskaddr, i64 sigsetsize) {
  u8 word[8];
  if (sigsetsize != 8) return einval();
  if (CopyFromUserRead(m, word, maskaddr, 8) == -1) return -1;
#ifdef __EMSCRIPTEN__
  return SigsuspendPolyfill(m, Read64(word));
#else
  return SigsuspendActual(m, Read64(word));
#endif
}

static int SysSigaltstack(struct Machine *m, i64 newaddr, i64 oldaddr) {
  bool isonstack;
  int supported, unsupported;
  const struct sigaltstack_linux *ss = 0;
  supported = SS_ONSTACK_LINUX | SS_DISABLE_LINUX | SS_AUTODISARM_LINUX;
  isonstack =
      (~Read32(m->sigaltstack.flags) & SS_DISABLE_LINUX) &&
      Read64(m->sp) >= Read64(m->sigaltstack.sp) &&
      Read64(m->sp) <= Read64(m->sigaltstack.sp) + Read64(m->sigaltstack.size);
  if (newaddr) {
    if (isonstack) {
      LOGF("can't change sigaltstack whilst on sigaltstack");
      return eperm();
    }
    if (!(ss = (const struct sigaltstack_linux *)SchlepR(m, newaddr,
                                                         sizeof(*ss)))) {
      LOGF("couldn't schlep new sigaltstack: %#" PRIx64, newaddr);
      return -1;
    }
    if ((unsupported = Read32(ss->flags) & ~supported)) {
      LOGF("unsupported %s flags: %#x", "sigaltstack", unsupported);
      return einval();
    }
    if (~Read32(ss->flags) & SS_DISABLE_LINUX) {
      if (Read64(ss->size) < MINSIGSTKSZ_LINUX) {
        LOGF("sigaltstack ss_size=%#" PRIx64 " must be at least %#x",
             Read64(ss->size), MINSIGSTKSZ_LINUX);
        return enomem();
      }
      if (!IsValidMemory(m, Read64(ss->sp), Read64(ss->size),
                         PROT_READ | PROT_WRITE)) {
        LOGF("sigaltstack ss_sp=%#" PRIx64 " ss_size=%#" PRIx64
             " didn't exist with read+write permission",
             Read64(ss->sp), Read64(ss->size));
        return -1;
      }
    }
  }
  if (oldaddr) {
    Write32(m->sigaltstack.flags,
            Read32(m->sigaltstack.flags) & ~SS_ONSTACK_LINUX);
    if (isonstack) {
      Write32(m->sigaltstack.flags,
              Read32(m->sigaltstack.flags) | SS_ONSTACK_LINUX);
    }
    CopyToUserWrite(m, oldaddr, &m->sigaltstack, sizeof(m->sigaltstack));
  }
  if (ss) {
    memcpy(&m->sigaltstack, ss, sizeof(*ss));
  }
  return 0;
}

static int SysClockGettime(struct Machine *m, int clock, i64 ts) {
  int rc;
  clock_t sysclock;
  clockid_t hostclock;
  struct timespec htimespec;
  struct timespec_linux gtimespec;
#ifdef OWC_WASM
  if (OwcXlatClock(clock, &sysclock) == -1) return -1;
  hostclock = OwcHostClockFromLinux(sysclock);
#else
  if (clock == CLOCK_REALTIME_LINUX) {
    sysclock = CLOCK_REALTIME;
  } else if (XlatClock(clock, &sysclock) == -1) {
    return -1;
  }
  hostclock = sysclock;
#endif
  if ((rc = clock_gettime(hostclock, &htimespec)) != -1) {
    if (ts) {
      Write64(gtimespec.sec, htimespec.tv_sec);
      Write64(gtimespec.nsec, htimespec.tv_nsec);
      CopyToUserWrite(m, ts, &gtimespec, sizeof(gtimespec));
    }
  }
  return rc;
}

#ifdef HAVE_CLOCK_SETTIME
static int SysClockSettime(struct Machine *m, int clock, i64 ts) {
  clock_t sysclock;
  struct timespec ht;
  const struct timespec_linux *gt;
  if (XlatClock(clock, &sysclock) == -1) return -1;
  if ((gt = (const struct timespec_linux *)SchlepR(m, ts, sizeof(*gt)))) {
    ht.tv_sec = Read64(gt->sec);
    ht.tv_nsec = Read64(gt->nsec);
  }
  return clock_settime(sysclock, &ht);
}
#endif

static int SysClockGetres(struct Machine *m, int clock, i64 ts) {
  int rc;
  clock_t sysclock;
  clockid_t hostclock;
  struct timespec htimespec;
  struct timespec_linux gtimespec;
#ifdef OWC_WASM
  if (OwcXlatClock(clock, &sysclock) == -1) return -1;
#else
  if (XlatClock(clock, &sysclock) == -1) return -1;
#endif
#ifdef OWC_WASM
  hostclock = OwcHostClockFromLinux(sysclock);
#else
  hostclock = sysclock;
#endif
  if ((rc = clock_getres(hostclock, &htimespec)) != -1) {
    if (ts) {
      Write64(gtimespec.sec, htimespec.tv_sec);
      Write64(gtimespec.nsec, htimespec.tv_nsec);
      CopyToUserWrite(m, ts, &gtimespec, sizeof(gtimespec));
    }
  }
  return rc;
}

static int SysGettimeofday(struct Machine *m, i64 tv, i64 tz) {
  int rc;
  void *htimezonep;
  struct timeval htimeval;
  struct timeval_linux gtimeval;
#ifdef HAVE_STRUCT_TIMEZONE
  struct timezone htimezone;
  struct timezone_linux gtimezone;
  memset(&htimezone, 0, sizeof(htimezone));
  htimezonep = tz ? &htimezone : 0;
#else
  htimezonep = 0;
#endif
  if ((rc = gettimeofday(&htimeval, htimezonep)) != -1) {
    Write64(gtimeval.sec, htimeval.tv_sec);
    Write64(gtimeval.usec, htimeval.tv_usec);
    if (CopyToUserWrite(m, tv, &gtimeval, sizeof(gtimeval)) == -1) {
      return -1;
    }
    // "If tzp is not a null pointer, the behavior is unspecified."
    // ──Quoth the POSIX.1 IEEE Std 1003.1-2017 for gettimeofday().
    if (tz) {
#ifdef HAVE_STRUCT_TIMEZONE
      Write32(gtimezone.minuteswest, htimezone.tz_minuteswest);
      Write32(gtimezone.dsttime, htimezone.tz_dsttime);
      if (CopyToUserWrite(m, tz, &gtimezone, sizeof(gtimezone)) == -1) {
        return -1;
      }
#else
      rc = enotsup();
#endif
    }
  }
  return rc;
}

static i64 SysTime(struct Machine *m, i64 addr) {
  u8 buf[8];
  time_t secs;
  if ((secs = time(0)) == (time_t)-1) return -1;
  if (addr) {
    Write64(buf, secs);
    if (CopyToUserWrite(m, addr, buf, sizeof(buf)) == -1) return -1;
  }
  return secs;
}

static i64 SysTimes(struct Machine *m, i64 bufaddr) {
  // no conversion needed thanks to getauxval(AT_CLKTCK)
  clock_t res;
  struct tms tms;
  struct tms_linux gtms;
  if ((res = times(&tms)) == (clock_t)-1) return -1;
  Write64(gtms.utime, tms.tms_utime);
  Write64(gtms.stime, tms.tms_stime);
  Write64(gtms.cutime, tms.tms_cutime);
  Write64(gtms.cstime, tms.tms_cstime);
  if (CopyToUserWrite(m, bufaddr, &gtms, sizeof(gtms)) == -1) return -1;
  return res;
}

static struct timespec ConvertUtimeTimespec(const struct timespec_linux *tv) {
  struct timespec ts;
  switch (Read64(tv->nsec)) {
    case UTIME_NOW_LINUX:
      ts.tv_sec = 0;
      ts.tv_nsec = UTIME_NOW;
      return ts;
    case UTIME_OMIT_LINUX:
      ts.tv_sec = 0;
      ts.tv_nsec = UTIME_OMIT;
      return ts;
    default:
      ts.tv_sec = Read64(tv->sec);
      ts.tv_nsec = Read64(tv->nsec);
      return ts;
  }
}

static struct timespec ConvertUtimeTimeval(const struct timeval_linux *tv) {
  i64 x;
  struct timespec ts;
  switch ((x = Read64(tv->usec))) {
    case UTIME_NOW_LINUX:
      ts.tv_sec = 0;
      ts.tv_nsec = UTIME_NOW;
      return ts;
    case UTIME_OMIT_LINUX:
      ts.tv_sec = 0;
      ts.tv_nsec = UTIME_OMIT;
      return ts;
    default:
      ts.tv_sec = Read64(tv->sec);
      if (0 <= x && x < 1000000) {
        ts.tv_nsec = x * 1000;
      } else {
        // make sure system call will einval
        // should not overlap with magnums above
        ts.tv_nsec = 1000000666;
      }
      return ts;
  }
}

static void ConvertUtimeTimespecs(struct timespec *ts,
                                  const struct timespec_linux *tv) {
  ts[0] = ConvertUtimeTimespec(tv + 0);
  ts[1] = ConvertUtimeTimespec(tv + 1);
}

static void ConvertUtimeTimevals(struct timespec *ts,
                                 const struct timeval_linux *tv) {
  ts[0] = ConvertUtimeTimeval(tv + 0);
  ts[1] = ConvertUtimeTimeval(tv + 1);
}

static int XlatUtimensatFlags(int x) {
  int res = 0;
  if (x & AT_SYMLINK_FOLLOW_LINUX) {
    x &= ~AT_SYMLINK_FOLLOW_LINUX;  // default behavior
  }
  if (x & AT_SYMLINK_NOFOLLOW_LINUX) {
    res |= AT_SYMLINK_NOFOLLOW;
    x &= ~AT_SYMLINK_NOFOLLOW_LINUX;
  }
  if (x) {
    LOGF("%s() flags %d not supported", "utimensat", x);
    return -1;
  }
  return res;
}

static int SysUtime(struct Machine *m, i64 pathaddr, i64 timesaddr) {
  const char *path;
  struct timespec ts[2];
  const struct utimbuf_linux *t;
  if (!(path = LoadStr(m, pathaddr))) return -1;
  if (!timesaddr) return VfsUtime(AT_FDCWD, path, 0, 0);
  if ((t = (const struct utimbuf_linux *)SchlepR(m, timesaddr, sizeof(*t)))) {
    ts[0].tv_sec = Read64(t->actime);
    ts[0].tv_nsec = 0;
    ts[1].tv_sec = Read64(t->modtime);
    ts[1].tv_nsec = 0;
    return VfsUtime(AT_FDCWD, path, ts, 0);
  } else {
    return -1;
  }
}

static int SysUtimes(struct Machine *m, i64 pathaddr, i64 tvsaddr) {
  const char *path;
  struct timespec ts[2];
  const struct timeval_linux *tv;
  if (!(path = LoadStr(m, pathaddr))) return -1;
  if (!tvsaddr) return VfsUtime(AT_FDCWD, path, 0, 0);
  if ((tv = (const struct timeval_linux *)SchlepR(
           m, tvsaddr, sizeof(struct timeval_linux) * 2))) {
    ConvertUtimeTimevals(ts, tv);
    return VfsUtime(AT_FDCWD, path, ts, 0);
  } else {
    return -1;
  }
}

static int SysFutimesat(struct Machine *m, i32 dirfd, i64 pathaddr,
                        i64 tvsaddr) {
  const char *path;
  struct timespec ts[2];
  const struct timeval_linux *tv;
  if (!(path = LoadStr(m, pathaddr))) return -1;
  if (!tvsaddr) return VfsUtime(GetDirFildes(dirfd), path, 0, 0);
  if ((tv = (const struct timeval_linux *)SchlepR(
           m, tvsaddr, sizeof(struct timeval_linux) * 2))) {
    ConvertUtimeTimevals(ts, tv);
    return VfsUtime(GetDirFildes(dirfd), path, ts, 0);
  } else {
    return -1;
  }
}

static int SysUtimensat(struct Machine *m, i32 fd, i64 pathaddr, i64 tvsaddr,
                        i32 flags) {
  const char *path;
  struct timespec ts[2], *tsp;
  const struct timespec_linux *tv;
  if (!pathaddr) {
    path = 0;
  } else if (!(path = LoadStr(m, pathaddr))) {
    return -1;
  }
  if (tvsaddr) {
    if ((tv = (const struct timespec_linux *)SchlepR(
             m, tvsaddr, sizeof(struct timespec_linux) * 2))) {
      ConvertUtimeTimespecs(ts, tv);
      tsp = ts;
    } else {
      return -1;
    }
  } else {
    tsp = 0;
  }
  if ((flags = XlatUtimensatFlags(flags)) == -1) return -1;
  if (path) {
    return VfsUtime(GetDirFildes(fd), path, tsp, flags);
  } else {
    if (flags) {
      LOGF("%s() flags %d not supported", "utimensat(path=null)", flags);
      return einval();
    }
    return VfsFutime(fd, tsp);
  }
}

static int LoadFdSet(struct Machine *m, int nfds, fd_set *fds, i64 addr) {
  u64 w;
  int fd;
  unsigned o;
  const u64 *p;
  if ((p = (const u64 *)SchlepRW(m, addr, FD_SETSIZE_LINUX / 8))) {
    FD_ZERO(fds);
    for (fd = 0; fd < nfds; fd += 64) {
      w = p[fd >> 6];
      while (w) {
        o = bsr(w);
        w &= ~((u64)1 << o);
        if (fd + o < nfds) {
          FD_SET(fd + o, fds);
        }
      }
    }
    return 0;
  } else {
    return -1;
  }
}

static int SaveFdSet(struct Machine *m, int nfds, const fd_set *fds, i64 addr) {
  int fd;
  u8 p[FD_SETSIZE_LINUX / 8] = {0};
  for (fd = 0; fd < nfds; ++fd) {
    if (FD_ISSET(fd, fds)) {
      p[fd >> 3] |= 1 << (fd & 7);
    }
  }
  return CopyToUserWrite(m, addr, p, FD_SETSIZE_LINUX / 8);
}

#ifdef OWC_WASM
int OwcReadinessEpoch(void);
int OwcIdleWait(int, int);  // host may return early; re-probe after

// Blink-on-wasm has no real nanosleep (owcrt's is a sched_yield no-op), so
// the poll/select probe loops below would busy-spin at 100% CPU between
// zero-timeout fd probes. When the cooperative scheduler confirms nothing
// else can run before `wait` elapses, park the probe interval in the host
// instead (the host wakes early on stdin input or a pending signal; socket/
// pipe/timerfd readiness re-probes on wake, bounded by the scheduler's
// readiness cap). If another task is runnable this is a no-op, preserving
// the previous eager re-probe behavior.
static void OwcPollNap(struct Machine *m, struct timespec wait,
                       bool external_fds) {
  int epoch, ms, park;
  epoch = OwcReadinessEpoch();
  ms = (int)((i64)wait.tv_sec * 1000 + (wait.tv_nsec + 999999) / 1000000);
  (void)external_fds;
  if ((park = OwcSchedIdleParkMs(m, ms)) > 0) OwcIdleWait(epoch, park);
}
#define POLL_NAP(m, wait, ext) OwcPollNap((m), (wait), (ext))
#else
#define POLL_NAP(m, wait, ext) nanosleep(&(wait), 0)
#endif

static i32 Select(struct Machine *m,          //
                  i32 nfds,                   //
                  i64 readfds_addr,           //
                  i64 writefds_addr,          //
                  i64 exceptfds_addr,         //
                  struct timespec *timeoutp,  //
                  const u64 *sigmaskp_guest) {
  int fildes, rc;
  i32 setsize;
  u64 oldmask_guest = 0;
  fd_set readfds, writefds, exceptfds, readyreadfds, readywritefds,
      readyexceptfds;
  struct pollfd hfds[1];
  struct timespec now, wait, remain, deadline = {0};
  struct Fd *fd;
  bool external_fds = false;
  int (*poll_impl)(struct pollfd *, nfds_t, int);
  (void)external_fds;
  if (timeoutp) {
    deadline = AddTime(GetTime(), *timeoutp);
  }
  setsize = MIN(FD_SETSIZE, FD_SETSIZE_LINUX);
  if (nfds < 0 || nfds > setsize) {
    LOGF("select() nfds=%d can't exceed %d on this platform", nfds, setsize);
    return einval();
  }
  if (readfds_addr) {
    if (LoadFdSet(m, nfds, &readfds, readfds_addr) == -1) {
      return -1;
    }
  } else {
    FD_ZERO(&readfds);
  }
  if (writefds_addr) {
    if (LoadFdSet(m, nfds, &writefds, writefds_addr) == -1) {
      return -1;
    }
  } else {
    FD_ZERO(&writefds);
  }
  if (exceptfds_addr) {
    if (LoadFdSet(m, nfds, &exceptfds, exceptfds_addr) == -1) {
      return -1;
    }
  } else {
    FD_ZERO(&exceptfds);
  }
  FD_ZERO(&readyreadfds);
  FD_ZERO(&readywritefds);
  FD_ZERO(&readyexceptfds);
#ifdef OWC_WASM
  {
    int xfd;
    external_fds = false;
    for (xfd = 3; xfd < nfds; ++xfd) {
      if (FD_ISSET(xfd, &readfds) || FD_ISSET(xfd, &writefds) ||
          FD_ISSET(xfd, &exceptfds)) {
        external_fds = true;
        break;
      }
    }
  }
#endif
  if (sigmaskp_guest) {
    oldmask_guest = m->sigmask;
    m->sigmask = *sigmaskp_guest;
    SIG_LOGF("sigmask push %" PRIx64, m->sigmask);
  }
  for (;;) {
    if (CheckInterrupt(m, false)) {
      rc = eintr();
      break;
    }
    rc = 0;
    for (fildes = 0; fildes < nfds; ++fildes) {
      if (!FD_ISSET(fildes, &readfds) && !FD_ISSET(fildes, &writefds) &&
          !FD_ISSET(fildes, &exceptfds)) {
        continue;
      }
    TryAgain:
      if (CheckInterrupt(m, false)) {
        rc = eintr();
        break;
      }
      LOCK(&m->system->fds.lock);
      if ((fd = GetFd(&m->system->fds, fildes))) {
        unassert(fd->cb);
        unassert(poll_impl = fd->cb->poll);
      } else {
        poll_impl = 0;
      }
      UNLOCK(&m->system->fds.lock);
      if (fd) {
        hfds[0].fd = fd->fildes;
        hfds[0].events = ((FD_ISSET(fildes, &readfds) ? POLLIN : 0) |
                          (FD_ISSET(fildes, &writefds) ? POLLOUT : 0) |
                          (FD_ISSET(fildes, &exceptfds) ? POLLPRI : 0));
        switch (poll_impl(hfds, 1, 0)) {
          case 0:
            break;
          case 1:
            if (FD_ISSET(fildes, &readfds) && (hfds[0].revents & POLLIN)) {
              ++rc;
              FD_SET(fildes, &readyreadfds);
              FD_CLR(fildes, &readfds);
            }
            if (FD_ISSET(fildes, &writefds) && (hfds[0].revents & POLLOUT)) {
              ++rc;
              FD_SET(fildes, &readywritefds);
              FD_CLR(fildes, &writefds);
            }
            if (FD_ISSET(fildes, &exceptfds) && (hfds[0].revents & POLLPRI)) {
              ++rc;
              FD_SET(fildes, &readyexceptfds);
              FD_CLR(fildes, &exceptfds);
            }
            break;
          case -1:
            if (errno == EINTR) {
              goto TryAgain;
            }
            rc = -1;
            goto BreakLoop;
        }
      } else {
        rc = ebadf();
        break;
      }
    }
  BreakLoop:
    if (rc || (timeoutp && CompareTime(now = GetTime(), deadline) >= 0)) {
      break;
    }
    if (timeoutp) {
      wait = FromMilliseconds(kPollingMs);
      remain = SubtractTime(deadline, now);
      if (CompareTime(remain, wait) < 0) {
        wait = remain;
      }
    } else {
      wait = FromMilliseconds(kPollingMs);
    }
    POLL_NAP(m, wait, external_fds);
  }
  if (sigmaskp_guest) {
    m->sigmask = oldmask_guest;
    SIG_LOGF("sigmask pop %" PRIx64, m->sigmask);
  }
  if (rc != -1) {
    if ((readfds_addr &&
         SaveFdSet(m, nfds, &readyreadfds, readfds_addr) == -1) ||
        (writefds_addr &&
         SaveFdSet(m, nfds, &readywritefds, writefds_addr) == -1) ||
        (exceptfds_addr &&
         SaveFdSet(m, nfds, &readyexceptfds, exceptfds_addr) == -1)) {
      return -1;
    }
  }
#ifndef DISABLE_NONPOSIX
  if (timeoutp) {
    now = GetTime();
    if (CompareTime(now, deadline) < 0) {
      *timeoutp = SubtractTime(deadline, now);
    } else {
      *timeoutp = GetZeroTime();
    }
  }
#endif
  return rc;
}

static i32 SysSelect(struct Machine *m, i32 nfds, i64 readfds_addr,
                     i64 writefds_addr, i64 exceptfds_addr, i64 timeout_addr) {
  i32 rc;
  struct timespec timeout, *timeoutp;
#ifndef DISABLE_NONPOSIX
  struct timeval_linux timeout_linux;
#endif
  const struct timeval_linux *timeoutp_linux;
  if (timeout_addr) {
    if ((timeoutp_linux = (const struct timeval_linux *)SchlepRW(
             m, timeout_addr, sizeof(*timeoutp_linux)))) {
      timeout.tv_sec = Read64(timeoutp_linux->sec);
      timeout.tv_nsec = Read64(timeoutp_linux->usec);
      if (0 <= timeout.tv_sec &&
          (0 <= timeout.tv_nsec && timeout.tv_nsec < 1000000)) {
        timeout.tv_nsec *= 1000;
        timeoutp = &timeout;
      } else {
        return einval();
      }
    } else {
      return -1;
    }
  } else {
    timeoutp = 0;
    memset(&timeout, 0, sizeof(timeout));
  }
  rc =
      Select(m, nfds, readfds_addr, writefds_addr, exceptfds_addr, timeoutp, 0);
#ifndef DISABLE_NONPOSIX
  if (timeout_addr) {
    Write64(timeout_linux.sec, timeout.tv_sec);
    Write64(timeout_linux.usec, (timeout.tv_nsec + 999) / 1000);
    CopyToUserWrite(m, timeout_addr, &timeout_linux, sizeof(timeout_linux));
  }
#endif
  return rc;
}

static i32 SysPselect(struct Machine *m, i32 nfds, i64 readfds_addr,
                      i64 writefds_addr, i64 exceptfds_addr, i64 timeout_addr,
                      i64 pselect6_addr) {
  i32 rc;
  u64 sigmask, *sigmaskp;
  const struct sigset_linux *sm;
  const struct pselect6_linux *ps;
  struct timespec timeout, *timeoutp;
#ifndef DISABLE_NONPOSIX
  struct timespec_linux timeout_linux;
#endif
  if (timeout_addr) {
    if (LoadTimespecRW(m, timeout_addr, &timeout) == -1) return -1;
    timeoutp = &timeout;
  } else {
    timeoutp = 0;
    memset(&timeout, 0, sizeof(timeout));
  }
  if (pselect6_addr) {
    if ((ps = (const struct pselect6_linux *)SchlepR(m, pselect6_addr,
                                                     sizeof(*ps)))) {
      if (Read64(ps->sigmaskaddr)) {
        if (Read64(ps->sigmasksize) == 8) {
          if ((sm = (const struct sigset_linux *)SchlepR(
                   m, Read64(ps->sigmaskaddr), sizeof(*sm)))) {
            sigmask = Read64(sm->sigmask);
            sigmaskp = &sigmask;
          } else {
            return -1;
          }
        } else {
          return einval();
        }
      } else {
        sigmaskp = 0;
      }
    } else {
      return -1;
    }
  } else {
    sigmaskp = 0;
  }
  rc = Select(m, nfds, readfds_addr, writefds_addr, exceptfds_addr, timeoutp,
              sigmaskp);
#ifndef DISABLE_NONPOSIX
  if (timeout_addr) {
    Write64(timeout_linux.sec, timeout.tv_sec);
    Write64(timeout_linux.nsec, timeout.tv_nsec);
    CopyToUserWrite(m, timeout_addr, &timeout_linux, sizeof(timeout_linux));
  }
#endif
  return rc;
}

#ifdef OWC_COOP_SCHED
// one zero-timeout pass over a guest pollfd array: translates events,
// probes every fd via its FdCb (using fd->fildes, so pty registry keys
// resolve), writes revents back to guest memory, and returns the number
// of ready fds (POLLNVAL counts, like Linux). -1 with host errno on
// failure. called both from the syscall path and, for parked tasks, from
// the scheduler (OwcPollFinishWait) — so no CheckInterrupt in here.
static int OwcPollProbe(struct Machine *m, i64 fdsaddr, u64 nfds) {
  long i;
  u64 gfdssize;
  struct Fd *fd;
  int fildes, rc, ev;
  struct pollfd hfds[1];
  struct pollfd_linux *gfds;
  int (*poll_impl)(struct pollfd *, nfds_t, int);
  if (ckd_mul(&gfdssize, nfds, sizeof(struct pollfd_linux)) ||
      gfdssize > 0x7ffff000) {
    return einval();
  }
  if (!nfds) return 0;
  if (!(gfds = (struct pollfd_linux *)malloc(gfdssize))) return enomem();
  if (CopyFromUserRead(m, gfds, fdsaddr, gfdssize) == -1) {
    free(gfds);
    return efault();
  }
  rc = 0;
  for (i = 0; i < (long)nfds; ++i) {
    fildes = Read32(gfds[i].fd);
    if (fildes < 0) {  // negative fds are skipped, like Linux
      Write16(gfds[i].revents, 0);
      continue;
    }
    LOCK(&m->system->fds.lock);
    if ((fd = GetFd(&m->system->fds, fildes))) {
      unassert(fd->cb);
      unassert(poll_impl = fd->cb->poll);
      hfds[0].fd = fd->fildes;
    } else {
      poll_impl = 0;
      hfds[0].fd = -1;
    }
    UNLOCK(&m->system->fds.lock);
    if (!fd) {
      Write16(gfds[i].revents, POLLNVAL_LINUX);
      ++rc;
      continue;
    }
    ev = Read16(gfds[i].events);
    hfds[0].events = (((ev & POLLIN_LINUX) ? POLLIN : 0) |
                      ((ev & POLLOUT_LINUX) ? POLLOUT : 0) |
                      ((ev & POLLPRI_LINUX) ? POLLPRI : 0));
    hfds[0].revents = 0;
    switch (poll_impl(hfds, 1, 0)) {
      case 1:
        ev = 0;
        if (hfds[0].revents & POLLIN) ev |= POLLIN_LINUX;
        if (hfds[0].revents & POLLPRI) ev |= POLLPRI_LINUX;
        if (hfds[0].revents & POLLOUT) ev |= POLLOUT_LINUX;
        if (hfds[0].revents & POLLERR) ev |= POLLERR_LINUX;
        if (hfds[0].revents & POLLHUP) ev |= POLLHUP_LINUX;
        if (hfds[0].revents & POLLNVAL) ev |= POLLERR_LINUX;
        if (!ev) ev |= POLLERR_LINUX;
        Write16(gfds[i].revents, ev);
        ++rc;
        break;
      case -1:
        if (errno != EINTR) {
          Write16(gfds[i].revents, POLLERR_LINUX);
          ++rc;
          break;
        }
        // fall through: treat EINTR from a zero-timeout probe as not-ready
      default:
        Write16(gfds[i].revents, 0);
        break;
    }
  }
  CopyToUserWrite(m, fdsaddr, gfds, gfdssize);
  free(gfds);
  return rc;
}

#ifdef OWC_WASM
int OwcPollFinishWait(struct Machine *m, i64 fdsaddr, u64 nfds) {
  int rc = OwcPollProbe(m, fdsaddr, nfds);
  return rc != -1 ? rc : -(XlatErrno(errno) & 0xfff);
}
#endif
#endif /* OWC_COOP_SCHED */

static int Poll(struct Machine *m, i64 fdsaddr, u64 nfds,
                struct timespec deadline, bool restore_sigmask, u64 oldmask) {
  long i;
  u64 gfdssize;
  struct Fd *fd;
  int fildes, rc, ev;
  struct pollfd hfds[1];
  struct pollfd_linux *gfds;
  struct timespec now, wait, remain;
  bool external_fds = false;
  int (*poll_impl)(struct pollfd *, nfds_t, int);
  (void)external_fds;
#ifdef OWC_COOP_SCHED
  // under the cooperative scheduler a not-ready poll() must PARK the task
  // instead of re-probing in a loop: the peer that would make an fd ready
  // (e.g. the process on the other end of a pty or pipe) is a guest task
  // on this same wasm thread, and a spin loop here would starve it
  // forever. the scheduler re-probes via OwcPollFinishWait.
  if (OwcSchedIsActive()) {
    if (CheckInterrupt(m, false)) return -1;
    if ((rc = OwcPollProbe(m, fdsaddr, nfds))) return rc;
    if (CompareTime(GetTime(), deadline) >= 0) return 0;
    // a GetMaxTime() deadline means "no timeout": park without one so the
    // scheduler's remaining-time arithmetic can't overflow.
    return OwcSchedPollWait(
        m, fdsaddr, nfds,
        CompareTime(deadline, GetMaxTime()) >= 0 ? 0 : &deadline,
        0 /* CLOCK_REALTIME */, restore_sigmask, oldmask);
  }
#else
  (void)restore_sigmask;
  (void)oldmask;
#endif
  if (!ckd_mul(&gfdssize, nfds, sizeof(struct pollfd_linux)) &&
      gfdssize <= 0x7ffff000) {
    if ((gfds = (struct pollfd_linux *)AddToFreeList(m, malloc(gfdssize)))) {
      rc = 0;
      CopyFromUserRead(m, gfds, fdsaddr, gfdssize);
#ifdef OWC_WASM
      for (i = 0; i < nfds; ++i) {
        if (Read32(gfds[i].fd) > 2) {
          external_fds = true;
          break;
        }
      }
#endif
      for (;;) {
        for (i = 0; i < nfds; ++i) {
        TryAgain:
          if (CheckInterrupt(m, false)) {
            rc = eintr();
            break;
          }
          fildes = Read32(gfds[i].fd);
          LOCK(&m->system->fds.lock);
          if ((fd = GetFd(&m->system->fds, fildes))) {
            unassert(fd->cb);
            unassert(poll_impl = fd->cb->poll);
          } else {
            poll_impl = 0;
          }
          UNLOCK(&m->system->fds.lock);
          if (fd) {
            hfds[0].fd = fd->fildes;
            ev = Read16(gfds[i].events);
            hfds[0].events = (((ev & POLLIN_LINUX) ? POLLIN : 0) |
                              ((ev & POLLOUT_LINUX) ? POLLOUT : 0) |
                              ((ev & POLLPRI_LINUX) ? POLLPRI : 0));
            switch (poll_impl(hfds, 1, 0)) {
              case 0:
                Write16(gfds[i].revents, 0);
                break;
              case 1:
                ++rc;
                ev = 0;
                if (hfds[0].revents & POLLIN) ev |= POLLIN_LINUX;
                if (hfds[0].revents & POLLPRI) ev |= POLLPRI_LINUX;
                if (hfds[0].revents & POLLOUT) ev |= POLLOUT_LINUX;
                if (hfds[0].revents & POLLERR) ev |= POLLERR_LINUX;
                if (hfds[0].revents & POLLHUP) ev |= POLLHUP_LINUX;
                if (hfds[0].revents & POLLNVAL) ev |= POLLERR_LINUX;
                if (!ev) ev |= POLLERR_LINUX;
                Write16(gfds[i].revents, ev);
                break;
              case -1:
                if (errno == EINTR) {
                  goto TryAgain;
                }
                ++rc;
                Write16(gfds[i].revents, POLLERR_LINUX);
                break;
              default:
                break;
            }
          } else {
            Write16(gfds[i].revents, POLLNVAL_LINUX);
          }
        }
        if (rc || CompareTime((now = GetTime()), deadline) >= 0) {
          break;
        }
        wait = FromMilliseconds(kPollingMs);
        remain = SubtractTime(deadline, now);
        if (CompareTime(remain, wait) < 0) {
          wait = remain;
        }
        POLL_NAP(m, wait, external_fds);
      }
      if (rc != -1) {
        CopyToUserWrite(m, fdsaddr, gfds, nfds * sizeof(*gfds));
      }
    } else {
      rc = enomem();
    }
    return rc;
  } else {
    return einval();
  }
}

static int SysPoll(struct Machine *m, i64 fdsaddr, u64 nfds, i32 timeout_ms) {
  struct timespec deadline;
  if (timeout_ms < 0) {
    deadline = GetMaxTime();
  } else {
    deadline = AddTime(GetTime(), FromMilliseconds(timeout_ms));
  }
  return Poll(m, fdsaddr, nfds, deadline, false, 0);
}

static int SysPpoll(struct Machine *m, i64 fdsaddr, u64 nfds, i64 timeoutaddr,
                    i64 sigmaskaddr, u64 sigsetsize) {
  int rc;
  u64 oldmask = 0;
  const struct sigset_linux *sm;
  struct timespec_linux timeout_linux;
  struct timespec now, timeout, remain, deadline;
  if (sigmaskaddr) {
    if (sigsetsize != 8) return einval();
    if ((sm = (const struct sigset_linux *)SchlepR(m, sigmaskaddr,
                                                   sizeof(*sm)))) {
      oldmask = m->sigmask;
      m->sigmask = Read64(sm->sigmask);
      SIG_LOGF("sigmask push %" PRIx64, m->sigmask);
    } else {
      return -1;
    }
  }
  if (!CheckInterrupt(m, false)) {
    if (timeoutaddr) {
      if (LoadTimespecRW(m, timeoutaddr, &timeout) == -1) return -1;
      deadline = AddTime(GetTime(), timeout);
      rc = Poll(m, fdsaddr, nfds, deadline, sigmaskaddr != 0, oldmask);
      now = GetTime();
      if (CompareTime(now, deadline) >= 0) {
        remain = FromMilliseconds(0);
      } else {
        remain = SubtractTime(deadline, now);
      }
      Write64(timeout_linux.sec, remain.tv_sec);
      Write64(timeout_linux.nsec, remain.tv_nsec);
      CopyToUserWrite(m, timeoutaddr, &timeout_linux, sizeof(timeout_linux));
    } else {
      rc = Poll(m, fdsaddr, nfds, GetMaxTime(), sigmaskaddr != 0, oldmask);
    }
  } else {
    rc = -1;
  }
  if (sigmaskaddr) {
    m->sigmask = oldmask;
    SIG_LOGF("sigmask pop %" PRIx64, m->sigmask);
  }
  return rc;
}

static int SysSigprocmask(struct Machine *m, int how, i64 setaddr,
                          i64 oldsetaddr, u64 sigsetsize) {
  u64 set;
  u8 word[8];
  sigset_t ss;
  const u8 *neu;
  int sig, delivered;
  if (sigsetsize != 8) {
    return einval();
  }
  if (how != SIG_BLOCK_LINUX &&    //
      how != SIG_UNBLOCK_LINUX &&  //
      how != SIG_SETMASK_LINUX) {
    return einval();
  }
  if (setaddr) {
    if (!(neu = (const u8 *)SchlepR(m, setaddr, 8))) {
      return -1;
    }
  } else {
    neu = 0;
  }
  if (oldsetaddr) {
    SIG_LOGF("sigmask read %" PRIx64, m->sigmask);
    Write64(word, m->sigmask);
    if (CopyToUserWrite(m, oldsetaddr, word, 8) == -1) {
      return -1;
    }
  }
  if (setaddr) {
    set = Read64(neu);
    if (how == SIG_BLOCK_LINUX) {
      m->sigmask |= set;
    } else if (how == SIG_UNBLOCK_LINUX) {
      m->sigmask &= ~set;
    } else if (how == SIG_SETMASK_LINUX) {
      m->sigmask = set;
    } else {
      __builtin_unreachable();
    }
    XlatLinuxToSigset(&ss, m->sigmask & ((u64)1 << (SIGTSTP_LINUX - 1) |
                                         (u64)1 << (SIGTTIN_LINUX - 1) |
                                         (u64)1 << (SIGTTOU_LINUX - 1)));
    sigprocmask(SIG_BLOCK, &ss, 0);
  }
  Put64(m->ax, 0);
  do {
    if ((sig = ConsumeSignal(m, &delivered, 0))) {
      TerminateSignal(m, sig, 0);
    }
  } while (delivered && DeliverSignalRecursively(m, delivered));
  return 0;
}

static int SysSigpending(struct Machine *m, i64 setaddr) {
  u8 word[8];
  Write64(word, m->signals);
  return CopyToUserWrite(m, setaddr, word, 8);
}

static int SysKill(struct Machine *m, int pid, int sig) {
#ifdef OWC_WASM
  if (!(0 <= sig && sig <= 64)) return einval();
  if (pid == m->system->pid || pid == -1) {
    // self (or best-effort "everyone": deliver to self, matching the old
    // single-process behavior)
    if (sig) EnqueueSignalInfo(m, sig, SI_USER_LINUX, m->system->pid, 0, 0, 0);
    return 0;
  }
  if (OwcSchedIsActive()) {
    if (pid > 0) return OwcSchedSignalPid(pid, sig);
    if (pid == 0) {
      if (sig && !OwcSchedSignalPgrp(OwcSystemPgid(m->system), sig)) {
        // the caller's group always contains the caller
        EnqueueSignalInfo(m, sig, SI_USER_LINUX, m->system->pid, 0, 0, 0);
      }
      return 0;
    }
    // pid < -1: process group -pid. EnqueueSignal ignores sig 0, so the
    // sig==0 existence probe works through the same scan.
    return OwcSchedSignalPgrp(-pid, sig) ? 0 : esrch();
  }
  if (pid == 0) {
    if (sig) EnqueueSignalInfo(m, sig, SI_USER_LINUX, m->system->pid, 0, 0, 0);
    return 0;
  }
  return esrch();
#else
  return kill(pid, sig ? XlatSignal(sig) : 0);
#endif
}

static bool IsValidThreadId(struct System *s, int tid) {
  return tid == s->pid ||
         (kMinThreadId <= tid && tid < kMinThreadId + kMaxThreadIds);
}

static int SysTkill(struct Machine *m, int tid, int sig) {
#if defined(HAVE_FORK) || defined(HAVE_THREADS)
  bool found;
  int rc, err;
  if (tid < 0) return einval();
  if (!(0 <= sig && sig <= 64)) {
    LOGF("tkill(%d, %d) failed due to bogus signal", tid, sig);
    return einval();
  }
  // trigger signal immediately if possible
  if (tid == m->tid) {
    if (sig == SIGSTOP_LINUX || sig == SIGKILL_LINUX) {
      return raise(XlatSignal(sig));
    } else if (~m->sigmask & ((u64)1 << (sig - 1))) {
      LOCK(&m->system->sig_lock);
      switch (Read64(m->system->hands[sig - 1].handler)) {
        case SIG_DFL_LINUX:
          if (!IsSignalIgnoredByDefault(sig)) {
            UNLOCK(&m->system->sig_lock);
            TerminateSignal(m, sig, 0);
            return 0;
          }
          // fallthrough
        case SIG_IGN_LINUX:
          rc = 0;
          break;
        default:
          Put64(m->ax, 0);
          m->interrupted = true;
          DeliverSignal(m, sig, SI_TKILL_LINUX);
          rc = -1;
          break;
      }
      UNLOCK(&m->system->sig_lock);
      return rc;
    } else {
      EnqueueSignalInfo(m, sig, SI_TKILL_LINUX, m->system->pid, 0, 0, 0);
      return 0;
    }
  }
  if (!IsValidThreadId(m->system, tid)) {
    LOGF("tkill(%d, %d) failed due to bogus thread id", tid, sig);
    return esrch();
  }
  err = 0;
  found = 0;
#ifndef DISABLE_THREADS
  {
    struct Dll *e;
    LOCK(&m->system->machines_lock);
    for (e = dll_first(m->system->machines); e;
         e = dll_next(m->system->machines, e)) {
      struct Machine *m2;
      m2 = MACHINE_CONTAINER(e);
      if (m2->tid == tid) {
        if (sig) {
          EnqueueSignalInfo(m2, sig, SI_TKILL_LINUX, m->system->pid, 0, 0, 0);
          err = pthread_kill(m2->thread, SIGSYS);
        } else {
          err = pthread_kill(m2->thread, 0);
        }
        found = true;
        break;
      }
    }
    UNLOCK(&m->system->machines_lock);
  }
#endif
  if (!found) {
    return SysKill(m, tid, sig);
  }
  if (!err) {
    return 0;
  } else {
    errno = err;
    return -1;
  }
#else
#ifdef OWC_COOP_SCHED
  struct Machine *m2;
  if (tid < 0) return einval();
  if (!(0 <= sig && sig <= 64)) return einval();
  if (tid == m->tid) {
    // thread-directed signal to self: enqueue it on this machine so
    // it's consumed when execution resumes, same as SysKill does for
    // a process-directed self signal under OWC_WASM.
    if (sig) EnqueueSignalInfo(m, sig, SI_TKILL_LINUX, m->system->pid, 0, 0, 0);
    return 0;
  }
  if (OwcSchedIsActive() &&
      (m2 = OwcSchedFindTid(m->system, tid))) {
    if (sig) EnqueueSignalInfo(m2, sig, SI_TKILL_LINUX, m->system->pid, 0, 0, 0);
    return 0;
  }
#endif
  return SysKill(m, tid, sig);
#endif /* HAVE_THREADS */
}

static int SysTgkill(struct Machine *m, int pid, int tid, int sig) {
  if (pid < 1 || tid < 1) return einval();
  if (pid != m->system->pid) return eperm();
#if defined(HAVE_THREADS) || defined(OWC_COOP_SCHED)
  return SysTkill(m, tid, sig);
#else
  if (tid != pid) return esrch();
  return SysKill(m, tid, sig);
#endif
}

static int SysPause(struct Machine *m) {
  int rc;
  NORESTART(rc, pause());
  return rc;
}

static int SysSetsid(struct Machine *m) {
#ifdef OWC_WASM
  if (OwcSpawnProbeIsActive(m)) return m->owc_spawn_probe_pid;
  m->system->owc_sid = m->system->pid;
  m->system->owc_pgid = m->system->pid;
  return m->system->pid;
#endif
  return setsid();
}

static i32 SysGetsid(struct Machine *m, i32 pid) {
#ifdef OWC_WASM
  struct System *s;
  if (!pid || pid == m->system->pid) return OwcSystemSid(m->system);
  if ((s = OwcSchedFindSystemPid(pid))) return OwcSystemSid(s);
  return esrch();
#else
  return getsid(pid);
#endif
}

static int SysGetpid(struct Machine *m) {
#ifdef OWC_WASM
  if (OwcSpawnProbeIsActive(m)) return m->owc_spawn_probe_pid;
#endif
  return m->system->pid;
}

static int SysGettid(struct Machine *m) {
#ifdef OWC_WASM
  if (OwcSpawnProbeIsActive(m)) return m->owc_spawn_probe_pid;
#endif
  return m->tid;
}

static int SysGetppid(struct Machine *m) {
#ifdef OWC_WASM
  return OwcSchedGetPpid(m->system);
#else
  return getppid();
#endif
}

static int SysGetuid(struct Machine *m) {
  return getuid();
}

static int SysGetgid(struct Machine *m) {
  return getgid();
}

static int SysGeteuid(struct Machine *m) {
  return geteuid();
}

static int SysGetegid(struct Machine *m) {
  return getegid();
}

static i32 SysGetgroups(struct Machine *m, i32 size, i64 addr) {
  gid_t *group;
  u8 i32buf[4];
  int i, ngroups;
  long ngroups_max;
  if (!size) {
    return getgroups(0, 0);
  } else {
    // POSIX.1 recommends adding 1 to ngroups_max but the Linux manual
    // says this can result in EINVAL. Apple M1 says NGROUPS_MAX is 16
    // even though it usually returns 18 groups or more...
#ifdef __APPLE__
    ngroups_max = size;
#else
    ngroups_max = sysconf(_SC_NGROUPS_MAX);
#endif
    size = MIN(size, ngroups_max);
    if (!IsValidMemory(m, addr, (size_t)size * 4, PROT_WRITE)) return -1;
    if (!(group = (gid_t *)AddToFreeList(m, malloc(size * sizeof(gid_t))))) {
      return -1;
    }
    if ((ngroups = getgroups(size, group)) != -1) {
      for (i = 0; i < ngroups; ++i) {
        Write32(i32buf, group[i]);
        CopyToUserWrite(m, addr + (size_t)i * 4, i32buf, 4);
      }
    }
    return ngroups;
  }
}

static i32 SysSetgroups(struct Machine *m, i32 size, i64 addr) {
#ifdef OWC_WASM
  if (size < 0) return einval();
  if ((size_t)size > SIZE_MAX / 4) return einval();
  if (size && !SchlepR(m, addr, (size_t)size * 4)) return -1;
  return 0;
#else
#ifdef HAVE_SETGROUPS
  int i;
  gid_t *group;
  const u8 *group_linux;
  if (!(group_linux = (const u8 *)SchlepR(m, addr, (size_t)size * 4)) ||
      !(group = (gid_t *)AddToFreeList(m, malloc(size * sizeof(gid_t))))) {
    return -1;
  }
  for (i = 0; i < size; ++i) {
    group[i] = Read32(group_linux + (size_t)i * 4);
  }
  return setgroups(size, group);
#else
  return enosys();
#endif
#endif
}

static i32 SysSetresuid(struct Machine *m,  //
                        u32 real,           //
                        u32 effective,      //
                        u32 saved) {
#ifdef OWC_WASM
  (void)m;
  (void)real;
  (void)effective;
  (void)saved;
  return 0;
#else
#ifdef HAVE_SETRESUID
  return setresuid(real, effective, saved);
#elif defined(HAVE_SETREUID)
  // we're going to assume "saved uids" don't exist if the platform
  // doesn't provide the api for changing them. this lets us ignore
  // complexity regarding how setruid() vs. setresuid() impact uids
  return setreuid(real, effective);
#else
  if (real == -1 && effective == -1) return 0;
  if (real == -1) return seteuid(effective);
  if (real != effective) return enosys();
  return setuid(real);
#endif
#endif
}

static i32 SysSetresgid(struct Machine *m,  //
                        u32 real,           //
                        u32 effective,      //
                        u32 saved) {
#ifdef OWC_WASM
  (void)m;
  (void)real;
  (void)effective;
  (void)saved;
  return 0;
#else
#ifdef HAVE_SETRESGID
  return setresgid(real, effective, saved);
#elif defined(HAVE_SETREGID)
  // we're going to assume "saved gids" don't exist if the platform
  // doesn't provide the api for changing them. this lets us ignore
  // complexity regarding how setrgid() vs. setresgid() impact gids
  return setregid(real, effective);
#else
  if (real == -1 && effective == -1) return 0;
  if (real == -1) return setegid(effective);
  if (real != effective) return enosys();
  return setgid(real);
#endif
#endif
}

static int SysSetreuid(struct Machine *m, u32 real, u32 effective) {
#ifdef OWC_WASM
  (void)m;
  (void)real;
  (void)effective;
  return 0;
#else
#ifdef HAVE_SETRESUID
  // If the real user ID is set (i.e., ruid is not -1) or the effective
  // user ID is set to a value not equal to the previous real user ID,
  // the saved set-user-ID will be set to the new effective user ID.
  // ──Quoth the Linux Programmer's Manual § setreuid()
  if (real != -1 || (effective != -1 && effective != getuid())) {
    if (effective == -1) effective = geteuid();
    return setresuid(real, effective, effective);
  } else {
    return setresuid(real, effective, -1);
  }
#else
  return SysSetresuid(m, real, effective, -1);
#endif
#endif
}

static int SysSetregid(struct Machine *m, u32 real, u32 effective) {
#ifdef OWC_WASM
  (void)m;
  (void)real;
  (void)effective;
  return 0;
#else
#ifdef HAVE_SETRESUID
  if (real != -1 || (effective != -1 && effective != getgid())) {
    if (effective == -1) effective = getegid();
    return setresgid(real, effective, effective);
  } else {
    return setresgid(real, effective, -1);
  }
#else
  return SysSetresgid(m, real, effective, -1);
#endif
#endif
}

static i32 SysGetresuid(struct Machine *m,  //
                        i64 realaddr,       //
                        i64 effectiveaddr,  //
                        i64 savedaddr) {
  u8 *real = 0;
  u8 *saved = 0;
  u8 *effective = 0;
  uid_t uid, euid, suid;
  if ((realaddr && !(real = (u8 *)SchlepW(m, realaddr, 4))) ||
      (savedaddr && !(saved = (u8 *)SchlepW(m, savedaddr, 4))) ||
      (effectiveaddr && !(effective = (u8 *)SchlepW(m, effectiveaddr, 4)))) {
    return -1;
  }
#ifdef OWC_WASM
  uid = euid = suid = 0;
#else
#ifdef HAVE_SETRESUID
  if (getresuid(&uid, &euid, &suid) == -1) return -1;
#else
  uid = getuid();
  euid = geteuid();
  suid = euid;
#endif
#endif
  if (real) Write32(real, uid);
  if (saved) Write32(saved, suid);
  if (effective) Write32(effective, euid);
  return 0;
}

static i32 SysGetresgid(struct Machine *m,  //
                        i64 realaddr,       //
                        i64 effectiveaddr,  //
                        i64 savedaddr) {
  u8 *real = 0;
  u8 *saved = 0;
  u8 *effective = 0;
  gid_t gid, egid, sgid;
  if ((realaddr && !(real = (u8 *)SchlepW(m, realaddr, 4))) ||
      (savedaddr && !(saved = (u8 *)SchlepW(m, savedaddr, 4))) ||
      (effectiveaddr && !(effective = (u8 *)SchlepW(m, effectiveaddr, 4)))) {
    return -1;
  }
#ifdef OWC_WASM
  gid = egid = sgid = 0;
#else
#ifdef HAVE_SETRESUID
  if (getresgid(&gid, &egid, &sgid) == -1) return -1;
#else
  gid = getgid();
  egid = getegid();
  sgid = egid;
#endif
#endif
  if (real) Write32(real, gid);
  if (saved) Write32(saved, sgid);
  if (effective) Write32(effective, egid);
  return 0;
}

#ifdef OWC_WASM
static int OwcCapDataBytes(u32 version) {
  switch (version) {
    case OWC_CAP_VERSION_1:
      return 12;
    case OWC_CAP_VERSION_2:
    case OWC_CAP_VERSION_3:
      return 24;
    default:
      return 0;
  }
}

static int OwcCapCheckHeader(struct Machine *m, i64 hdraddr, i64 dataaddr,
                             int datamemprot, int *datasize) {
  u8 *hdr;
  u32 version;
  i32 pid;
  int size;
  if (!(hdr = (u8 *)SchlepRW(m, hdraddr, 8))) return -1;
  version = Read32(hdr);
  pid = Read32(hdr + 4);
  if (!(size = OwcCapDataBytes(version))) {
    Write32(hdr, OWC_CAP_VERSION_3);
    return einval();
  }
  if (pid && pid != m->system->pid && pid != m->tid) return eperm();
  if (!IsValidMemory(m, dataaddr, size, datamemprot)) return -1;
  *datasize = size;
  return 0;
}

static int SysCapget(struct Machine *m, i64 hdraddr, i64 dataaddr) {
  int size;
  char zeros[24];
  memset(zeros, 0, sizeof(zeros));
  if (OwcCapCheckHeader(m, hdraddr, dataaddr, PROT_WRITE, &size) == -1) {
    return -1;
  }
  return CopyToUserWrite(m, dataaddr, zeros, size);
}

static int SysCapset(struct Machine *m, i64 hdraddr, i64 dataaddr) {
  int size;
  if (OwcCapCheckHeader(m, hdraddr, dataaddr, PROT_READ, &size) == -1) {
    return -1;
  }
  return 0;
}

static int SysSetfsuid(struct Machine *m, u32 uid) {
  (void)m;
  (void)uid;
  return 0;
}

static int SysSetfsgid(struct Machine *m, u32 gid) {
  (void)m;
  (void)gid;
  return 0;
}
#endif

static int SysSchedYield(struct Machine *m) {
#ifdef OWC_COOP_SCHED
  if (OwcSchedIsActive()) {
    OwcSchedYieldCurrent(m);  // longjmps out when another task is runnable
    return 0;
  }
#endif
#ifdef HAVE_SCHED_YIELD
  return sched_yield();
#else
  return 0;
#endif
}

static int SysUmask(struct Machine *m, int mask) {
  return umask(mask);
}

static int SysSetuid(struct Machine *m, int uid) {
#ifdef OWC_WASM
  (void)m;
  (void)uid;
  return 0;
#else
  return setuid(uid);
#endif
}

static int SysSetgid(struct Machine *m, int gid) {
#ifdef OWC_WASM
  (void)m;
  (void)gid;
  return 0;
#else
  return setgid(gid);
#endif
}

static int SysGetpgid(struct Machine *m, int pid) {
#ifdef OWC_WASM
  struct System *s;
  if (!pid || pid == m->system->pid) return OwcSystemPgid(m->system);
  if ((s = OwcSchedFindSystemPid(pid))) return OwcSystemPgid(s);
  return esrch();
#else
  return getpgid(pid);
#endif
}

static int SysGetpgrp(struct Machine *m) {
#ifdef OWC_WASM
  return OwcSystemPgid(m->system);
#else
  return getpgid(0);
#endif
}

static int SysAlarm(struct Machine *m, unsigned seconds) {
  return alarm(seconds);
}

static int SysSetpgid(struct Machine *m, int pid, int gid) {
#ifdef OWC_WASM
  struct System *s;
  if (pid < 0 || gid < 0) return einval();
  if (!pid || pid == m->system->pid) {
    s = m->system;
  } else if (!(s = OwcSchedFindSystemPid(pid))) {
    return esrch();
  }
  s->owc_pgid = gid ? gid : s->pid;
  return 0;
#endif
  return setpgid(pid, gid);
}

static int SysCreat(struct Machine *m, i64 path, int mode) {
  return SysOpenat(m, AT_FDCWD_LINUX, path,
                   O_WRONLY_LINUX | O_CREAT_LINUX | O_TRUNC_LINUX, mode);
}

static int SysAccess(struct Machine *m, i64 path, int mode) {
  return SysFaccessat(m, AT_FDCWD_LINUX, path, mode);
}

static int SysStat(struct Machine *m, i64 path, i64 st) {
  return SysFstatat(m, AT_FDCWD_LINUX, path, st, 0);
}

static int SysLstat(struct Machine *m, i64 path, i64 st) {
  return SysFstatat(m, AT_FDCWD_LINUX, path, st, AT_SYMLINK_NOFOLLOW_LINUX);
}

static int SysOpen(struct Machine *m, i64 path, int flags, int mode) {
  return SysOpenat(m, AT_FDCWD_LINUX, path, flags, mode);
}

static int SysAccept(struct Machine *m, int fd, i64 sa, i64 sas) {
  return SysAccept4(m, fd, sa, sas, 0);
}

static int SysSchedSetparam(struct Machine *m, int pid, i64 paramaddr) {
  if (pid < 0 || !paramaddr) return einval();
  return 0;
}

static int SysSchedGetparam(struct Machine *m, int pid, i64 paramaddr) {
  u8 param[8];
  if (pid < 0 || !paramaddr) return einval();
  Write32(param, 0);
  CopyToUserWrite(m, paramaddr, param, 8);
  return 0;
}

static int SysSchedSetscheduler(struct Machine *m, int pid, int policy,
                                i64 paramaddr) {
  if (pid < 0 || !paramaddr) return einval();
  return 0;
}

static int SysSchedGetscheduler(struct Machine *m, int pid) {
  if (pid < 0) return einval();
  return SCHED_OTHER_LINUX;
}

static int SysSchedGetPriorityMax(struct Machine *m, int policy) {
  return 0;
}

static int SysSchedGetPriorityMin(struct Machine *m, int policy) {
  return 0;
}

static int SysPipe(struct Machine *m, i64 pipefds_addr) {
  return SysPipe2(m, pipefds_addr, 0);
}

#if !defined(OWC_SYNTH_FDS) && defined(HAVE_EPOLL_PWAIT1)

static i32 SysEpollCreate1(struct Machine *m, i32 flags) {
  int lim, fildes, oflags, sysflags;
  oflags = 0;
  sysflags = 0;
  if (flags & EPOLL_CLOEXEC_LINUX) {
    oflags |= O_CLOEXEC;
    sysflags |= EPOLL_CLOEXEC;
    flags &= ~EPOLL_CLOEXEC_LINUX;
  }
  if (flags) {
    LOGF("unsupported %s flags: %#x", "epoll_create1", flags);
    return einval();
  }
  if (!(lim = GetFileDescriptorLimit(m->system))) return emfile();
  if ((fildes = epoll_create1(sysflags)) != -1) {
    if (fildes >= lim) {
      close(fildes);
      fildes = emfile();
    } else {
      LOCK(&m->system->fds.lock);
      unassert(AddFd(&m->system->fds, fildes, oflags));
      UNLOCK(&m->system->fds.lock);
    }
  }
  return fildes;
}

static i32 SysEpollCreate(struct Machine *m, i32 size) {
  if (size <= 0) return einval();
  return SysEpollCreate1(m, 0);
}

static i32 SysEpollCtl(struct Machine *m, i32 epfd, i32 op, i32 fd,
                       i64 eventaddr) {
  struct epoll_event epe, *pepe;
  const struct epoll_event_linux *gepe;
  switch (op) {
    case EPOLL_CTL_DEL_LINUX:
      pepe = 0;
      break;
    case EPOLL_CTL_ADD_LINUX:
    case EPOLL_CTL_MOD_LINUX:
      if (!(gepe = (const struct epoll_event_linux *)SchlepR(m, eventaddr,
                                                             sizeof(*gepe)))) {
        return -1;
      }
      epe.events = Read32(gepe->events);
      epe.data.u64 = Read64(gepe->data);
      pepe = &epe;
      break;
    default:
      return einval();
  }
  return epoll_ctl(epfd, op, fd, pepe);
}

static i32 EpollPwait(struct Machine *m, i32 epfd, i64 eventsaddr,
                      i32 maxevents, struct timespec deadline, i64 sigmaskaddr,
                      u64 sigsetsize) {
  i32 i, rc;
  u64 oldmask_guest = 0;
  sigset_t block, oldmask;
  struct epoll_event *events;
  struct timespec now, waitfor;
  struct epoll_event_linux *gevents;
  const struct sigset_linux *sigmaskp_guest = 0;
  if (maxevents <= 0) return einval();
  if (sigmaskaddr) {
    if (sigsetsize != 8) return einval();
    if (!(sigmaskp_guest = (const struct sigset_linux *)SchlepR(
              m, sigmaskaddr, sizeof(*sigmaskp_guest)))) {
      return -1;
    }
  }
  if (!IsValidMemory(m, eventsaddr,
                     maxevents * sizeof(struct epoll_event_linux),
                     PROT_WRITE) ||
      !(events = (struct epoll_event *)AddToFreeList(
            m, calloc(maxevents, sizeof(struct epoll_event)))) ||
      !(gevents = (struct epoll_event_linux *)AddToFreeList(
            m, calloc(maxevents, sizeof(struct epoll_event_linux))))) {
    return -1;
  }
  unassert(!sigfillset(&block));
  unassert(!pthread_sigmask(SIG_BLOCK, &block, &oldmask));
  if (sigmaskp_guest) {
    oldmask_guest = m->sigmask;
    m->sigmask = Read64(sigmaskp_guest->sigmask);
    SIG_LOGF("sigmask push %" PRIx64, m->sigmask);
  }
  if (!CheckInterrupt(m, false)) {
    do {
      now = GetTime();
      if (CompareTime(now, deadline) < 0) {
        waitfor = SubtractTime(deadline, now);
      } else {
        waitfor = GetZeroTime();
      }
#if defined(HAVE_EPOLL_PWAIT2) && !defined(MUSL_CROSS_MAKE)
      rc = epoll_pwait2(epfd, events, maxevents, &waitfor, &oldmask);
#else
      rc = epoll_pwait(epfd, events, maxevents,
                       ConvertTimeToInt(ToMilliseconds(waitfor)), &oldmask);
#endif
      if (rc == -1 && errno == EINTR) {
        if (CheckInterrupt(m, false)) {
          break;
        }
      } else {
        break;
      }
    } while (1);
  } else {
    rc = -1;
  }
  if (sigmaskp_guest) {
    m->sigmask = oldmask_guest;
    SIG_LOGF("sigmask pop %" PRIx64, m->sigmask);
  }
  unassert(!pthread_sigmask(SIG_SETMASK, &oldmask, 0));
  if (rc != -1) {
    for (i = 0; i < rc; ++i) {
      Write32(gevents[i].events, events[i].events);
      Write64(gevents[i].data, events[i].data.u64);
    }
    unassert(!CopyToUserWrite(m, eventsaddr, gevents,
                              rc * sizeof(struct epoll_event_linux)));
  }
  return rc;
}

static i32 SysEpollPwait(struct Machine *m, i32 epfd, i64 eventsaddr,
                         i32 maxevents, i32 timeout, i64 sigmaskaddr,
                         u64 sigsetsize) {
  struct timespec deadline;
  if (timeout >= 0) {
    deadline = AddTime(GetTime(), FromMilliseconds(timeout));
  } else {
    deadline = GetMaxTime();
  }
  return EpollPwait(m, epfd, eventsaddr, maxevents, deadline, sigmaskaddr,
                    sigsetsize);
}

static i32 SysEpollPwait2(struct Machine *m, i32 epfd, i64 eventsaddr,
                          i32 maxevents, i64 timeoutaddr, i64 sigmaskaddr,
                          u64 sigsetsize) {
  struct timespec ts, deadline;
  if (timeoutaddr) {
    if (LoadTimespecR(m, timeoutaddr, &ts) == -1) return -1;
    deadline = AddTime(GetTime(), ts);
  } else {
    deadline = GetMaxTime();
  }
  return EpollPwait(m, epfd, eventsaddr, maxevents, deadline, sigmaskaddr,
                    sigsetsize);
}

static int SysEpollWait(struct Machine *m, i32 epfd, i64 eventsaddr,
                        i32 maxevents, i32 timeout) {
  return SysEpollPwait(m, epfd, eventsaddr, maxevents, timeout, 0, 8);
}

#endif /* !OWC_SYNTH_FDS && HAVE_EPOLL_PWAIT1 */

void OpSyscall(P) {
  size_t mark;
  u64 nr, ax, di, si, dx, r0, r8, r9;
  unassert(!m->nofault);
  if (Get64(m->ax) == 0xE4) {
    // clock_gettime() is
    //   1) called frequently,
    //   2) latency sensitive, and
    //   3) usually implemented as a VDSO.
    // Therefore we exempt it from system call tracing.
    ax = SysClockGettime(m, Get64(m->di), Get64(m->si));
    Put64(m->ax, ax != -1 ? ax : -(XlatErrno(errno) & 0xfff));
    return;
  }
  STATISTIC(++syscalls);
  // make sure blinkenlights display is up to date before performing any
  // potentially blocking operations which would otherwise freeze things
  if (m->system->redraw && m->tid == m->system->pid) {
    m->system->redraw(true);
  }
  // unlike pure opcodes where we'll confidently longjmp out of segfault
  // handlers, system calls are too complex to do that safely, and it is
  // therefore of the highest importance that they never crash under any
  // circumstances. in order to do ensure that we need to lock any pages
  // the system call accesses, so the user can't munmap() them away from
  // some other thread. since we don't want to slow down instructions by
  // adding locking logic to the tranlation lookaside buffer, we need to
  // ensure any memory references the system call performs will tlb miss
  m->insyscall = true;
  if (!m->sysdepth++) {
    atomic_store_explicit(&m->invalidated, true, memory_order_relaxed);
  }
  // to make system calls simpler and safer, any temporary memory that's
  // allocated will be added to a free list to be collected later. since
  // OpSyscall() is potentially recursive when SA_RESTART signals happen
  // we need to save the current mark, so we don't collect parent's data
  mark = m->freelist.n;
  m->interrupted = false;
  nr = ax = Get64(m->ax);
  di = Get64(m->di);
  si = Get64(m->si);
  dx = Get64(m->dx);
  r0 = Get64(m->r10);
  r8 = Get64(m->r8);
  r9 = Get64(m->r9);
#ifdef OWC_WASM
  if (OwcSpawnProbeIsActive(m) &&
      !OwcSpawnProbeAllowedSyscall(ax & 0xfff)) {
    OwcSpawnProbeUnsupported(m, ax & 0xfff);
  }
#endif
  switch (ax & 0xfff) {
    SYSCALL(3, 0x000, "read", SysRead, STRACE_READ);
    SYSCALL(3, 0x001, "write", SysWrite, STRACE_WRITE);
    SYSCALL(3, 0x002, "open", SysOpen, STRACE_OPEN);
    SYSCALL(1, 0x003, "close", SysClose, STRACE_CLOSE);
    SYSCALL(2, 0x004, "stat", SysStat, STRACE_STAT);
    SYSCALL(2, 0x005, "fstat", SysFstat, STRACE_FSTAT);
    SYSCALL(2, 0x006, "lstat", SysLstat, STRACE_LSTAT);
    SYSCALL(3, 0x007, "poll", SysPoll, STRACE_3);
    SYSCALL(3, 0x008, "lseek", SysLseek, STRACE_LSEEK);
    SYSCALL(6, 0x009, "mmap", SysMmap, STRACE_MMAP);
    SYSCALL(4, 0x011, "pread", SysPread, STRACE_PREAD);
    SYSCALL(4, 0x012, "pwrite", SysPwrite, STRACE_PWRITE);
    SYSCALL(5, 0x017, "select", SysSelect, STRACE_SELECT);
    SYSCALL(5, 0x019, "mremap", SysMremap, STRACE_5);
    SYSCALL(6, 0x10E, "pselect6", SysPselect, STRACE_6);
    SYSCALL(3, 0x01A, "msync", SysMsync, STRACE_3);
    SYSCALL(3, 0x00A, "mprotect", SysMprotect, STRACE_MPROTECT);
    SYSCALL(2, 0x00B, "munmap", SysMunmap, STRACE_MUNMAP);
    SYSCALL(4, 0x00D, "rt_sigaction", SysSigaction, STRACE_SIGACTION);
    SYSCALL(4, 0x00E, "rt_sigprocmask", SysSigprocmask, STRACE_SIGPROCMASK);
    SYSCALL(3, 0x010, "ioctl", SysIoctl, STRACE_3);
    SYSCALL(3, 0x013, "readv", SysReadv, STRACE_READV);
    SYSCALL(3, 0x014, "writev", SysWritev, STRACE_WRITEV);
    SYSCALL(2, 0x015, "access", SysAccess, STRACE_ACCESS);
    SYSCALL(3, 0x10D, "faccessat", SysFaccessat, STRACE_FACCESSAT);
    SYSCALL(4, 0x1b7, "faccessat2", SysFaccessat2, STRACE_FACCESSAT2);
    SYSCALL(0, 0x018, "sched_yield", SysSchedYield, STRACE_0);
    SYSCALL(3, 0x01C, "madvise", SysMadvise, STRACE_3);
    SYSCALL(1, 0x020, "dup", SysDup1, STRACE_DUP);
    SYSCALL(2, 0x021, "dup2", SysDup2, STRACE_DUP2);
    SYSCALL(0, 0x022, "pause", SysPause, STRACE_PAUSE);
    SYSCALL(2, 0x023, "nanosleep", SysNanosleep, STRACE_NANOSLEEP);
    SYSCALL(2, 0x024, "getitimer", SysGetitimer, STRACE_2);
    SYSCALL(1, 0x025, "alarm", SysAlarm, STRACE_ALARM);
    SYSCALL(3, 0x026, "setitimer", SysSetitimer, STRACE_3);
    SYSCALL(0, 0x027, "getpid", SysGetpid, STRACE_GETPID);
    SYSCALL(0, 0x0BA, "gettid", SysGettid, STRACE_GETTID);
    SYSCALL(1, 0x03F, "uname", SysUname, STRACE_1);
    SYSCALL(3, 0x048, "fcntl", SysFcntl, STRACE_FCNTL);
    SYSCALL(2, 0x049, "flock", SysFlock, STRACE_2);
    SYSCALL(1, 0x04A, "fsync", SysFsync, STRACE_FSYNC);
    SYSCALL(1, 0x04B, "fdatasync", SysFdatasync, STRACE_FDATASYNC);
    SYSCALL(2, 0x04C, "truncate", SysTruncate, STRACE_TRUNCATE);
    SYSCALL(2, 0x04D, "ftruncate", SysFtruncate, STRACE_FTRUNCATE);
    SYSCALL(2, 0x04F, "getcwd", SysGetcwd, STRACE_GETCWD);
    SYSCALL(1, 0x050, "chdir", SysChdir, STRACE_CHDIR);
    SYSCALL(1, 0x051, "fchdir", SysFchdir, STRACE_FCHOWN);
    SYSCALL(2, 0x052, "rename", SysRename, STRACE_RENAME);
    SYSCALL(2, 0x053, "mkdir", SysMkdir, STRACE_MKDIR);
    SYSCALL(1, 0x054, "rmdir", SysRmdir, STRACE_RMDIR);
    SYSCALL(2, 0x055, "creat", SysCreat, STRACE_CREAT);
    SYSCALL(2, 0x056, "link", SysLink, STRACE_LINK);
    SYSCALL(1, 0x057, "unlink", SysUnlink, STRACE_UNLINK);
    SYSCALL(2, 0x058, "symlink", SysSymlink, STRACE_SYMLINK);
    SYSCALL(3, 0x059, "readlink", SysReadlink, STRACE_READLINK);
    SYSCALL(2, 0x05A, "chmod", SysChmod, STRACE_CHMOD);
    SYSCALL(2, 0x05B, "fchmod", SysFchmod, STRACE_FCHOWN);
    SYSCALL(3, 0x05C, "chown", SysChown, STRACE_CHOWN);
    SYSCALL(3, 0x05D, "fchown", SysFchown, STRACE_FCHOWN);
    SYSCALL(3, 0x05E, "lchown", SysLchown, STRACE_LCHOWN);
    SYSCALL(5, 0x104, "fchownat", SysFchownat, STRACE_CHOWNAT);
    SYSCALL(1, 0x05F, "umask", SysUmask, STRACE_UMASK);
    SYSCALL(2, 0x060, "gettimeofday", SysGettimeofday, STRACE_2);
    SYSCALL(2, 0x061, "getrlimit", SysGetrlimit, STRACE_GETRLIMIT);
    SYSCALL(2, 0x062, "getrusage", SysGetrusage, STRACE_2);
    SYSCALL(1, 0x064, "times", SysTimes, STRACE_1);
    SYSCALL(0, 0x06F, "getpgrp", SysGetpgrp, STRACE_GETPGRP);
    SYSCALL(0, 0x070, "setsid", SysSetsid, STRACE_SETSID);
    SYSCALL(2, 0x073, "getgroups", SysGetgroups, STRACE_2);
    SYSCALL(1, 0x079, "getpgid", SysGetpgid, STRACE_GETPGID);
    SYSCALL(1, 0x07C, "getsid", SysGetsid, STRACE_1);
    SYSCALL(1, 0x07F, "rt_sigpending", SysSigpending, STRACE_1);
    SYSCALL(2, 0x089, "statfs", SysStatfs, STRACE_2);
    SYSCALL(2, 0x08A, "fstatfs", SysFstatfs, STRACE_2);
    SYSCALL(2, 0x06D, "setpgid", SysSetpgid, STRACE_2);
    SYSCALL(0, 0x066, "getuid", SysGetuid, STRACE_GETUID);
    SYSCALL(0, 0x068, "getgid", SysGetgid, STRACE_GETGID);
    SYSCALL(1, 0x069, "setuid", SysSetuid, STRACE_SETUID);
    SYSCALL(1, 0x06A, "setgid", SysSetgid, STRACE_SETGID);
    SYSCALL(0, 0x06B, "geteuid", SysGeteuid, STRACE_GETEUID);
    SYSCALL(0, 0x06C, "getegid", SysGetegid, STRACE_GETEGID);
    SYSCALL(0, 0x06E, "getppid", SysGetppid, STRACE_GETPPID);
    SYSCALL(2, 0x071, "setreuid", SysSetreuid, STRACE_SETREUID);
    SYSCALL(2, 0x072, "setregid", SysSetregid, STRACE_SETREGID);
#ifdef OWC_WASM
    SYSCALL(1, 0x07A, "setfsuid", SysSetfsuid, STRACE_SETUID);
    SYSCALL(1, 0x07B, "setfsgid", SysSetfsgid, STRACE_SETGID);
    SYSCALL(2, 0x07D, "capget", SysCapget, STRACE_2);
    SYSCALL(2, 0x07E, "capset", SysCapset, STRACE_2);
#endif
    SYSCALL(2, 0x082, "rt_sigsuspend", SysSigsuspend, STRACE_SIGSUSPEND);
    SYSCALL(2, 0x083, "sigaltstack", SysSigaltstack, STRACE_2);
    SYSCALL(3, 0x085, "mknod", SysMknod, STRACE_3);
    SYSCALL(2, 0x095, "mlock", SysMlock, STRACE_2);
    SYSCALL(2, 0x096, "munlock", SysMunlock, STRACE_2);
    SYSCALL(1, 0x097, "mlockall", SysMlockall, STRACE_1);
    SYSCALL(0, 0x098, "munlockall", SysMunlockall, STRACE_0);
#ifdef OWC_WASM
    SYSCALL(2, 0x09B, "pivot_root", SysPivotRoot, STRACE_2);
#endif
    SYSCALL(2, 0x09E, "arch_prctl", SysArchPrctl, STRACE_2);
    SYSCALL(2, 0x0A0, "setrlimit", SysSetrlimit, STRACE_SETRLIMIT);
    SYSCALL(0, 0x0A2, "sync", SysSync, STRACE_SYNC);
#ifdef OWC_WASM
    SYSCALL(2, 0x0A6, "umount2", SysUmount2, STRACE_2);
#endif
    SYSCALL(3, 0x0D9, "getdents", SysGetdents, STRACE_3);
    SYSCALL(1, 0x0DA, "set_tid_address", SysSetTidAddress, STRACE_1);
    SYSCALL(4, 0x0DD, "fadvise", SysFadvise, STRACE_4);
#ifdef HAVE_CLOCK_SETTIME
    SYSCALL(2, 0x0E3, "clock_settime", SysClockSettime, STRACE_2);
#endif
    SYSCALL(2, 0x0E5, "clock_getres", SysClockGetres, STRACE_2);
    SYSCALL(4, 0x0E6, "clock_nanosleep", SysClockNanosleep, STRACE_CLOCK_SLEEP);
    SYSCALL(2, 0x084, "utime", SysUtime, STRACE_2);
    SYSCALL(2, 0x0EB, "utimes", SysUtimes, STRACE_2);
    SYSCALL(3, 0x105, "futimesat", SysFutimesat, STRACE_3);
    SYSCALL(4, 0x118, "utimensat", SysUtimensat, STRACE_UTIMENSAT);
    SYSCALL(4, 0x101, "openat", SysOpenat, STRACE_OPENAT);
    SYSCALL(3, 0x102, "mkdirat", SysMkdirat, STRACE_MKDIRAT);
    SYSCALL(4, 0x106, "fstatat", SysFstatat, STRACE_FSTATAT);
    SYSCALL(3, 0x107, "unlinkat", SysUnlinkat, STRACE_UNLINKAT);
    SYSCALL(4, 0x108, "renameat", SysRenameat, STRACE_RENAMEAT);
    SYSCALL(5, 0x109, "linkat", SysLinkat, STRACE_LINKAT);
    SYSCALL(3, 0x10A, "symlinkat", SysSymlinkat, STRACE_SYMLINKAT);
    SYSCALL(4, 0x10B, "readlinkat", SysReadlinkat, STRACE_READLINKAT);
    SYSCALL(3, 0x10C, "fchmodat", SysFchmodat, STRACE_FCHMODAT);
    SYSCALL(4, 0x115, "sync_file_range", SysSyncFileRange, STRACE_4);
#ifdef OWC_WASM
    SYSCALL(1, 0x110, "unshare", SysUnshare, STRACE_1);
#endif
    SYSCALL(4, 0x11D, "fallocate", SysFallocate, STRACE_4);
    SYSCALL(1, 0x132, "syncfs", SysSyncfs, STRACE_1);
#ifdef OWC_WASM
    SYSCALL(2, 0x134, "setns", SysSetns, STRACE_2);
    SYSCALL(2, 0x13F, "memfd_create", SysMemfdCreate, STRACE_2);
#endif
#ifndef DISABLE_SOCKETS
    SYSCALL(3, 0x029, "socket", SysSocket, STRACE_SOCKET);
    SYSCALL(3, 0x02A, "connect", SysConnect, STRACE_CONNECT);
    SYSCALL(3, 0x02B, "accept", SysAccept, STRACE_ACCEPT);
    SYSCALL(4, 0x120, "accept4", SysAccept4, STRACE_ACCEPT4);
    SYSCALL(6, 0x02C, "sendto", SysSendto, STRACE_SENDTO);
    SYSCALL(6, 0x02D, "recvfrom", SysRecvfrom, STRACE_RECVFROM);
    SYSCALL(3, 0x02E, "sendmsg", SysSendmsg, STRACE_3);
    SYSCALL(3, 0x02F, "recvmsg", SysRecvmsg, STRACE_3);
#ifndef DISABLE_NONPOSIX
    SYSCALL(4, 0x133, "sendmmsg", SysSendmmsg, STRACE_4);
    SYSCALL(5, 0x12B, "recvmmsg", SysRecvmmsg, STRACE_5);
#endif
    SYSCALL(2, 0x030, "shutdown", SysShutdown, STRACE_2);
    SYSCALL(3, 0x031, "bind", SysBind, STRACE_BIND);
    SYSCALL(2, 0x032, "listen", SysListen, STRACE_LISTEN);
    SYSCALL(3, 0x033, "getsockname", SysGetsockname, STRACE_GETSOCKNAME);
    SYSCALL(3, 0x034, "getpeername", SysGetpeername, STRACE_GETPEERNAME);
    SYSCALL(5, 0x036, "setsockopt", SysSetsockopt, STRACE_5);
    SYSCALL(5, 0x037, "getsockopt", SysGetsockopt, STRACE_5);
#endif /* DISABLE_SOCKETS */
#if defined(HAVE_FORK) || defined(OWC_WASM)
    SYSCALL(0, 0x039, "fork", SysFork, STRACE_FORK);
#ifndef DISABLE_NONPOSIX
    SYSCALL(0, 0x03A, "vfork", SysVfork, STRACE_VFORK);
#endif
    SYSCALL(4, 0x03D, "wait4", SysWait4, STRACE_WAIT4);
    SYSCALL(2, 0x03E, "kill", SysKill, STRACE_KILL);
#endif /* HAVE_FORK || OWC_WASM */
#if defined(HAVE_THREADS) || defined(OWC_COOP_SCHED)
    SYSCALL(6, 0x0CA, "futex", SysFutex, STRACE_FUTEX);
#endif
#if defined(HAVE_FORK) || defined(HAVE_THREADS) || defined(OWC_COOP_SCHED) || \
    defined(OWC_WASM)
    SYSCALL(1, 0x016, "pipe", SysPipe, STRACE_PIPE);
#ifndef DISABLE_NONPOSIX
    SYSCALL(2, 0x125, "pipe2", SysPipe2, STRACE_PIPE2);
#endif
    SYSCALL(6, 0x038, "clone", SysClone, STRACE_CLONE);
    SYSCALL(2, 0x1B3, "clone3", SysClone3, STRACE_2);
    SYSCALL(2, 0x0C8, "tkill", SysTkill, STRACE_TKILL);
    SYSCALL(3, 0x0EA, "tgkill", SysTgkill, STRACE_3);
    SYSCALL(3, 0x03B, "execve", SysExecve, STRACE_3);
    SYSCALL(4, 0x035, "socketpair", SysSocketpair, STRACE_SOCKETPAIR);
    SYSCALL(2, 0x111, "set_robust_list", SysSetRobustList, STRACE_2);
    SYSCALL(3, 0x112, "get_robust_list", SysGetRobustList, STRACE_3);
    SYSCALL(2, 0x08C, "getpriority", SysGetpriority, STRACE_2);
    SYSCALL(3, 0x08D, "setpriority", SysSetpriority, STRACE_3);
    SYSCALL(2, 0x08E, "sched_set_param", SysSchedSetparam, STRACE_2);
    SYSCALL(2, 0x08F, "sched_get_param", SysSchedGetparam, STRACE_2);
    SYSCALL(3, 0x090, "sched_set_scheduler", SysSchedSetscheduler, STRACE_3);
    SYSCALL(1, 0x091, "sched_get_scheduler", SysSchedGetscheduler, STRACE_1);
    SYSCALL(1, 0x092, "sched_get_priority_max", SysSchedGetPriorityMax,
            STRACE_1);
    SYSCALL(1, 0x093, "sched_get_priority_min", SysSchedGetPriorityMin,
            STRACE_1);
#ifndef DISABLE_NONPOSIX
    SYSCALL(3, 0x0CB, "sched_set_affinity", SysSchedSetaffinity, STRACE_3);
#endif
#endif /* HAVE_FORK || HAVE_THREADS || OWC_COOP_SCHED || OWC_WASM */
#ifndef DISABLE_NONPOSIX
    SYSCALL(4, 0x028, "sendfile", SysSendfile, STRACE_4);
    SYSCALL(3, 0x0CC, "sched_get_affinity", SysSchedGetaffinity, STRACE_3);
    SYSCALL(1, 0x00C, "brk", SysBrk, STRACE_1);
    SYSCALL(1, 0x063, "sysinfo", SysSysinfo, STRACE_1);
    SYSCALL(2, 0x074, "setgroups", SysSetgroups, STRACE_2);
    SYSCALL(3, 0x075, "setresuid", SysSetresuid, STRACE_SETRESUID);
    SYSCALL(3, 0x076, "getresuid", SysGetresuid, STRACE_3);
    SYSCALL(3, 0x077, "setresgid", SysSetresgid, STRACE_SETRESGID);
    SYSCALL(3, 0x078, "getresgid", SysGetresgid, STRACE_3);
    SYSCALL(5, 0x09D, "prctl", SysPrctl, STRACE_5);
#if !defined(DISABLE_OVERLAYS) || !defined(DISABLE_VFS)
    SYSCALL(1, 0x0A1, "chroot", SysChroot, STRACE_CHROOT);
#endif
#ifndef DISABLE_VFS
    SYSCALL(5, 0x0A5, "mount", SysMount, STRACE_MOUNT);
#endif
    SYSCALL(3, 0x124, "dup3", SysDup3, STRACE_DUP3);
    SYSCALL(4, 0x103, "mknodat", SysMknodat, STRACE_4);
    SYSCALL(4, 0x127, "preadv", SysPreadv, STRACE_PREADV);
    SYSCALL(4, 0x128, "pwritev", SysPwritev, STRACE_PWRITEV);
    SYSCALL(4, 0x12E, "prlimit", SysPrlimit, STRACE_PRLIMIT);
    SYSCALL(5, 0x10F, "ppoll", SysPpoll, STRACE_5);
    SYSCALL(5, 0x13C, "renameat2", SysRenameat2, STRACE_RENAMEAT2);
    SYSCALL(3, 0x13E, "getrandom", SysGetrandom, STRACE_GETRANDOM);
    SYSCALL(3, 0x144, "membarrier", SysMembarrier, STRACE_3);
    SYSCALL(3, 0x145, "mlock2", SysMlock2, STRACE_3);
    SYSCALL(6, 0x146, "copy_file_range", SysCopyFileRange, STRACE_6);
    SYSCALL(6, 0x147, "preadv2", SysPreadv2Abi, STRACE_PREADV2);
    SYSCALL(6, 0x148, "pwritev2", SysPwritev2Abi, STRACE_PWRITEV2);
    SYSCALL(5, 0x14C, "statx", SysStatx, STRACE_5);
    SYSCALL(3, 0x1B4, "close_range", SysCloseRange, STRACE_3);
#if defined(OWC_SYNTH_FDS) || defined(HAVE_EPOLL_PWAIT1)
    SYSCALL(1, 0x0D5, "epoll_create", SysEpollCreate, STRACE_1);
    SYSCALL(1, 0x123, "epoll_create1", SysEpollCreate1, STRACE_1);
    SYSCALL(4, 0x0E9, "epoll_ctl", SysEpollCtl, STRACE_4);
    SYSCALL(4, 0x0E8, "epoll_wait", SysEpollWait, STRACE_4);
    SYSCALL(6, 0x119, "epoll_pwait", SysEpollPwait, STRACE_6);
    SYSCALL(6, 0x1B9, "epoll_pwait2", SysEpollPwait2, STRACE_6);
#endif /* OWC_SYNTH_FDS || HAVE_EPOLL_PWAIT1 */
#ifdef OWC_SYNTH_FDS
    SYSCALL(0, 0x0FD, "inotify_init", SysInotifyInit, STRACE_0);
    SYSCALL(3, 0x0FE, "inotify_add_watch", SysInotifyAddWatch, STRACE_3);
    SYSCALL(2, 0x0FF, "inotify_rm_watch", SysInotifyRmWatch, STRACE_2);
    SYSCALL(3, 0x11A, "signalfd", SysSignalfd, STRACE_3);
    SYSCALL(2, 0x11B, "timerfd_create", SysTimerfdCreate, STRACE_2);
    SYSCALL(1, 0x11C, "eventfd", SysEventfd, STRACE_1);
    SYSCALL(4, 0x11E, "timerfd_settime", SysTimerfdSettime, STRACE_4);
    SYSCALL(2, 0x11F, "timerfd_gettime", SysTimerfdGettime, STRACE_2);
    SYSCALL(4, 0x121, "signalfd4", SysSignalfd4, STRACE_4);
    SYSCALL(2, 0x122, "eventfd2", SysEventfd2, STRACE_2);
    SYSCALL(1, 0x126, "inotify_init1", SysInotifyInit1, STRACE_1);
#endif
#endif /* DISABLE_NONPOSIX */
    case 0x3C:
      SYS_LOGF("%s(%#" PRIx64 ")", "exit", di);
      SysExit(m, di);
    case 0xE7:
      SYS_LOGF("%s(%#" PRIx64 ")", "exit_group", di);
      SysExitGroup(m, di);
    case 0x00F:
      SigRestore(m);
      m->interrupted = true;  // preevnt ax clobber
      break;
    case 0x1BC:
      // avoid noisy landlock_create_ruleset() feature check in cosmo
    case 0x500:
      // Cosmopolitan uses this number to trigger ENOSYS for testing.
      if (!m->system->iscosmo) goto DefaultCase;
      ax = enosys();
      break;
    case 0x0C9:
      // time() is also noisy in some environments.
      ax = SysTime(m, di);
      break;
    default:
    DefaultCase:
      LOGF("missing syscall 0x%03" PRIx64, ax);
#ifdef OWC_WASM
      OwcTraceMissing("syscall", ax);
#endif
      ax = enosys();
      break;
  }
  if (!m->interrupted) {
#ifdef OWC_WASM
    if (ax == -1) OwcTraceSyscallFail(nr & 0xfff, di, si, errno);
    OwcTraceSyscallAll(nr & 0xfff, di, si, ax);
#endif
    Put64(m->ax, ax != -1 ? ax : -(XlatErrno(errno) & 0xfff));
  }
  unassert(--m->sysdepth >= 0);
  CollectPageLocks(m);
  unassert(!m->pagelocks.i || m->sysdepth);
  CollectGarbage(m, mark);
  m->insyscall = false;
#ifdef OWC_WASM
  OwcRunSpawnProbe(m);
#endif
#ifdef OWC_COOP_SCHED
  OwcSchedAfterSyscall(m);
#endif
}
