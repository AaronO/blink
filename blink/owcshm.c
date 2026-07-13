/*-*- mode:c;indent-tabs-mode:nil;c-basic-offset:2;tab-width:8;coding:utf-8 -*-│
│ vi: set et ft=c ts=2 sts=2 sw=2 fenc=utf-8                               :vi │
╞══════════════════════════════════════════════════════════════════════════════╡
│ memfd_create + MAP_SHARED file-mapping write-back for the OWC build.         │
│ See blink/owcshm.h for the design rationale.                                 │
╚─────────────────────────────────────────────────────────────────────────────*/
#include "blink/owcshm.h"

#ifdef OWC_WASM

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blink/assert.h"
#include "blink/debug.h"
#include "blink/errno.h"
#include "blink/fds.h"
#include "blink/linux.h"
#include "blink/log.h"
#include "blink/machine.h"
#include "blink/macros.h"
#include "blink/syscall.h"
#include "blink/thread.h"
#include "blink/vfs.h"

// Linux: NAME_MAX (255) minus strlen("memfd:").
#define OWC_MEMFD_NAME_MAX 249

// Bytes copied per CopyFromUser+VfsPwrite round when flushing.
#define OWC_SHM_FLUSH_CHUNK (256 * 1024)

////////////////////////////////////////////////////////////////////////////////
// memfd_create(2)

// Monotonic across all coop-scheduled guest processes (they share this
// wasm instance), so paths stay unique even if pids are ever reused.
static u64 g_owc_memfd_counter;

int SysMemfdCreate(struct Machine *m, i64 nameaddr, i32 flags) {
  int i, lim, fildes, sysflags;
  struct Fd *fd;
  const char *name;
  char clean[64];
  char path[VFS_PATH_MAX];
  // MFD_CLOEXEC + MFD_ALLOW_SEALING are honored (sealing itself is
  // accept-and-ignore, see F_ADD_SEALS in SysFcntl); MFD_NOEXEC_SEAL is
  // accepted and ignored (weston passes it and only retries without it
  // on EINVAL). Anything else is EINVAL, per Linux.
  if (flags & ~(MFD_CLOEXEC_LINUX | MFD_ALLOW_SEALING_LINUX |
                MFD_NOEXEC_SEAL_LINUX)) {
    return einval();
  }
  if (!(name = LoadStr(m, nameaddr))) return -1;
  if (strlen(name) > OWC_MEMFD_NAME_MAX) return einval();
  // The name becomes part of a real VFS path, so sanitize path-hostile
  // bytes (Linux allows any bytes in a memfd name, even '/').
  for (i = 0; name[i] && i < (int)sizeof(clean) - 1; ++i) {
    clean[i] = (name[i] == '/' || name[i] <= 0x20 || name[i] == 0x7f)
                   ? '_'
                   : name[i];
  }
  clean[i] = 0;
  // The file must live at a real path: OWC's SCM_RIGHTS fd passing
  // serializes fds as path-based capabilities, and the compositor reads
  // the pool through the OWC kernel VFS by path.
  VfsMkdir(AT_FDCWD, "/tmp", 01777);          // ignore EEXIST
  VfsMkdir(AT_FDCWD, OWC_MEMFD_DIR, 01777);   // ignore EEXIST
  snprintf(path, sizeof(path), OWC_MEMFD_PATH_PREFIX "%s.%d.%" PRIu64, clean,
           m->system->pid, ++g_owc_memfd_counter);
  sysflags = O_RDWR | O_CREAT | O_EXCL;
  if (flags & MFD_CLOEXEC_LINUX) sysflags |= O_CLOEXEC;
  if (!(lim = GetFileDescriptorLimit(m->system))) return emfile();
  fildes = VfsOpen(AT_FDCWD, path, sysflags, 0700);
  if (fildes == -1) return -1;
  if (fildes >= lim) {
    VfsClose(fildes);
    return emfile();
  }
  LOCK(&m->system->fds.lock);
  unassert(fd = OwcAddVfsGuestFdLocked(m->system, fildes, sysflags));
  fildes = FdGuestFd(fd);
  fd->path = strdup(path);
  UNLOCK(&m->system->fds.lock);
  // NOTE: the backing file is intentionally NOT unlinked, and is leaked
  // until OWC_MEMFD_DIR is cleaned externally: the path is the capability
  // that keeps SCM_RIGHTS passing and compositor-side reads working,
  // and dup()/fork()/SCM_RIGHTS make "last close" unknowable here.
  return fildes;
}

const char *OwcShmRedirectPath(const char *path, char *buf, size_t bufsize) {
  size_t n;
  if (!path || strncmp(path, "/dev/shm/", 9)) return path;
  VfsMkdir(AT_FDCWD, "/tmp", 01777);         // ignore EEXIST
  VfsMkdir(AT_FDCWD, OWC_MEMFD_DIR, 01777);  // ignore EEXIST
  n = snprintf(buf, bufsize, OWC_MEMFD_DIR "/%s", path + 9);
  if (n >= bufsize) return path;  // absurdly long name: let VFS reject it
  return buf;
}

////////////////////////////////////////////////////////////////////////////////
// MAP_SHARED write-back tracking

void OwcShmTrackMapping(struct System *s, i64 virt, i64 size, int fildes,
                        i64 offset) {
  int dupfd;
  struct OwcShmMapping *sm;
  if (size <= 0) return;
  // Our own dup: the guest may (and weston does) close the mapped fd
  // right after mmap, but the mapping outlives it.
  if ((dupfd = VfsDup(fildes)) == -1) {
    LOGF("owcshm: VfsDup(%d) failed (%s); MAP_SHARED write-back disabled "
         "for [%" PRIx64 ",%" PRIx64 ")",
         fildes, DescribeHostErrno(errno), virt, virt + size);
    return;
  }
  if (!(sm = (struct OwcShmMapping *)calloc(1, sizeof(*sm)))) {
    VfsClose(dupfd);
    return;
  }
  sm->virt = virt;
  sm->size = size;
  sm->offset = offset;
  sm->fd = dupfd;
  sm->next = s->owc_shm_maps;
  s->owc_shm_maps = sm;
}

// Guest-memory reads via CopyFromUser record page locks tagged with the
// CURRENT syscall depth, and those locks are only collected when the
// syscall unwinds. That would make FreeVirtual (munmap/mremap paths)
// spin forever in WaitForPageToNotBeLocked on the very pages we just
// flushed. So: tag our locks one level deeper for the duration of the
// copies, then collect them immediately.
static void OwcShmBeginCopies(struct Machine *m) {
  ++m->sysdepth;
}

static void OwcShmEndCopies(struct Machine *m) {
  --m->sysdepth;
  CollectPageLocks(m);
}

// Copies the intersection of [lo, hi) with sm back to sm's file.
static void OwcShmFlushOne(struct Machine *m, struct OwcShmMapping *sm,
                           i64 lo, i64 hi) {
  char *buf;
  ssize_t wrote;
  i64 a, b, p, n, done;
  a = MAX(lo, sm->virt);
  b = MIN(hi, sm->virt + sm->size);
  if (a >= b) return;
  if (!(buf = (char *)malloc(MIN(b - a, (i64)OWC_SHM_FLUSH_CHUNK)))) return;
  for (p = a; p < b; p += n) {
    n = MIN(b - p, (i64)OWC_SHM_FLUSH_CHUNK);
    if (CopyFromUser(m, buf, p, n) == -1) {
      LOGF("owcshm: flush read of guest [%" PRIx64 ",%" PRIx64 ") failed", p,
           p + n);
      break;
    }
    for (done = 0; done < n; done += wrote) {
      wrote = VfsPwrite(sm->fd, buf + done, n - done,
                        sm->offset + (p - sm->virt) + done);
      if (wrote <= 0) {
        LOGF("owcshm: VfsPwrite(fd=%d, off=%" PRIx64 ") failed (%s)", sm->fd,
             sm->offset + (p - sm->virt) + done,
             wrote ? DescribeHostErrno(errno) : "zero write");
        free(buf);
        return;
      }
    }
  }
  free(buf);
}

void OwcFlushSharedMappings(struct Machine *m) {
  struct OwcShmMapping *sm;
  OwcShmBeginCopies(m);
  for (sm = m->system->owc_shm_maps; sm; sm = sm->next) {
    OwcShmFlushOne(m, sm, sm->virt, sm->virt + sm->size);
    // Hostfs keeps ordinary file descriptors write-cached. MAP_SHARED
    // coherence requires the host VFS path to observe these writes before
    // the IPC/device operation that triggered this flush continues.
    VfsFsync(sm->fd);
  }
  OwcShmEndCopies(m);
}

void OwcShmFlushRange(struct Machine *m, i64 virt, i64 size) {
  struct OwcShmMapping *sm;
  if (size <= 0) return;
  OwcShmBeginCopies(m);
  for (sm = m->system->owc_shm_maps; sm; sm = sm->next) {
    OwcShmFlushOne(m, sm, virt, virt + size);
    VfsFsync(sm->fd);
  }
  OwcShmEndCopies(m);
}

// Untracks [virt, virt+size), flushing overlap first when `flush`.
// Removes, shrinks, or splits tracked ranges as needed.
static void OwcShmForgetRange(struct Machine *m, i64 virt, i64 size,
                              bool flush) {
  struct OwcShmMapping *sm, **prev;
  i64 lo, hi, end;
  if (size <= 0) return;
  if (flush) OwcShmBeginCopies(m);
  lo = virt;
  hi = virt + size;
  prev = &m->system->owc_shm_maps;
  while ((sm = *prev)) {
    end = sm->virt + sm->size;
    if (hi <= sm->virt || lo >= end) {  // no overlap
      prev = &sm->next;
      continue;
    }
    if (flush) OwcShmFlushOne(m, sm, lo, hi);
    if (lo <= sm->virt && hi >= end) {
      // fully covered: drop the record
      *prev = sm->next;
      VfsClose(sm->fd);
      free(sm);
      continue;
    }
    if (lo <= sm->virt) {
      // head trimmed
      sm->offset += hi - sm->virt;
      sm->size = end - hi;
      sm->virt = hi;
    } else if (hi >= end) {
      // tail trimmed
      sm->size = lo - sm->virt;
    } else {
      // middle punched: keep head, split off tail
      struct OwcShmMapping *tail;
      int dupfd = VfsDup(sm->fd);
      sm->size = lo - sm->virt;
      if (dupfd != -1 &&
          (tail = (struct OwcShmMapping *)calloc(1, sizeof(*tail)))) {
        tail->virt = hi;
        tail->size = end - hi;
        tail->offset = sm->offset + (hi - sm->virt);
        tail->fd = dupfd;
        tail->next = sm->next;
        sm->next = tail;
        prev = &tail->next;
        continue;
      }
      if (dupfd != -1) VfsClose(dupfd);
      LOGF("owcshm: dropped write-back tracking for [%" PRIx64 ",%" PRIx64
           ") after partial munmap",
           hi, end);
    }
    prev = &sm->next;
  }
  if (flush) OwcShmEndCopies(m);
}

void OwcShmUnmapRange(struct Machine *m, i64 virt, i64 size) {
  OwcShmForgetRange(m, virt, size, true);
}

void OwcShmFreeAll(struct System *s) {
  struct OwcShmMapping *sm, *next;
  for (sm = s->owc_shm_maps; sm; sm = next) {
    next = sm->next;
    VfsClose(sm->fd);
    free(sm);
  }
  s->owc_shm_maps = 0;
}

void OwcShmMaybeFlushForSend(void) {
  struct Machine *m = g_machine;
  if (m && m->system && m->system->owc_shm_maps) {
    OwcFlushSharedMappings(m);
  }
}

#endif /* OWC_WASM */
