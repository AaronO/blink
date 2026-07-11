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
#include "blink/fds.h"

#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

#include "blink/assert.h"
#include "blink/atomic.h"
#include "blink/builtin.h"
#include "blink/errno.h"
#include "blink/log.h"
#include "blink/macros.h"
#include "blink/thread.h"
#include "blink/vfs.h"

#ifdef OWC_WASM
static u64 g_owc_next_ofd_id = 1;

int FdOflags(const struct Fd *fd) {
  return (fd->oflags & O_CLOEXEC) | fd->owc_ofd->status_flags;
}

void SetFdStatusFlags(struct Fd *fd, int clear, int set) {
  fd->owc_ofd->status_flags =
      (fd->owc_ofd->status_flags & ~clear) | set;
}

void OwcRetainOpenFileDescription(struct OwcOpenFileDescription *ofd) {
  unassert(ofd && ofd->refs > 0);
  ++ofd->refs;
}

void OwcReleaseOpenFileDescription(struct OwcOpenFileDescription *ofd) {
  unassert(ofd && ofd->refs > 0);
  if (!--ofd->refs) free(ofd);
}
#endif

void InitFds(struct Fds *fds) {
  fds->list = 0;
  unassert(!pthread_mutex_init(&fds->lock, 0));
}

struct Fd *AddFd(struct Fds *fds, int fildes, int oflags) {
  struct Fd *fd;
  if (fildes >= 0) {
    if ((fd = (struct Fd *)calloc(1, sizeof(*fd)))) {
      dll_init(&fd->elem);
      fd->cb = &kFdCbHost;
      fd->fildes = fildes;
      fd->oflags = oflags;
#ifdef OWC_WASM
      if (!(fd->owc_ofd =
                (struct OwcOpenFileDescription *)calloc(1, sizeof(*fd->owc_ofd)))) {
        free(fd);
        return 0;
      }
      fd->owc_guestfd = fildes;
      fd->owc_ofd->refs = 1;
      fd->owc_ofd->descriptors = 1;
      fd->owc_ofd->status_flags = oflags & ~O_CLOEXEC;
      fd->owc_ofd->id = g_owc_next_ofd_id++;
      fd->owc_ofd->alive = true;
#endif
      unassert(!pthread_mutex_init(&fd->lock, 0));
      dll_make_first(&fds->list, &fd->elem);
    }
    return fd;
  } else {
    einval();
    return 0;
  }
}

struct Fd *ForkFd(struct Fds *fds, struct Fd *fd, int fildes, int oflags) {
  struct Fd *fd2;
  if ((fd2 = AddFd(fds, fildes, oflags))) {
    if (fd) {
      fd2->path = fd->path ? strdup(fd->path) : 0;
      fd2->socktype = fd->socktype;
      fd2->norestart = fd->norestart;
      memcpy(&fd2->saddr, &fd->saddr, sizeof(fd->saddr));
    }
  }
  return fd2;
}

struct Fd *ShareFd(struct Fds *fds, struct Fd *fd, int fildes, int oflags) {
  struct Fd *fd2;
  if (!(fd2 = ForkFd(fds, fd, fildes, oflags))) return 0;
  if (fd) {
    fd2->fildes = fd->fildes;
#ifdef OWC_WASM
    fd2->owc_guestfd = fildes;
#endif
    fd2->cb = fd->cb;
    fd2->dirstream = fd->dirstream;
#ifdef OWC_WASM
    --fd2->owc_ofd->descriptors;
    OwcReleaseOpenFileDescription(fd2->owc_ofd);
    fd2->owc_ofd = fd->owc_ofd;
    OwcRetainOpenFileDescription(fd2->owc_ofd);
    ++fd2->owc_ofd->descriptors;
#endif
  }
  return fd2;
}

struct Fd *GetFd(struct Fds *fds, int fildes) {
  bool lru;
  struct Dll *e;
  if (fildes >= 0) {
    lru = false;
    for (e = dll_first(fds->list); e; e = dll_next(fds->list, e)) {
      if (FdGuestFd(FD_CONTAINER(e)) == fildes) {
        if (lru) {
          dll_remove(&fds->list, e);
          dll_make_first(&fds->list, e);
        }
        return FD_CONTAINER(e);
      }
      lru = true;
    }
  }
  ebadf();
  return 0;
}

void LockFd(struct Fd *fd) {
  LOCK(&fd->lock);
}

void UnlockFd(struct Fd *fd) {
  UNLOCK(&fd->lock);
}

int CountFds(struct Fds *fds) {
  int n = 0;
  struct Dll *e;
  for (e = dll_first(fds->list); e; e = dll_next(fds->list, e)) {
    ++n;
  }
  return n;
}

void FreeFd(struct Fd *fd) {
  if (fd) {
#ifdef OWC_WASM
    if (fd->owc_ofd) {
      unassert(fd->owc_ofd->descriptors > 0);
      --fd->owc_ofd->descriptors;
      OwcReleaseOpenFileDescription(fd->owc_ofd);
    }
#endif
    unassert(!pthread_mutex_destroy(&fd->lock));
    free(fd->path);
    free(fd);
  }
}

int CloseFd(struct Fd *fd) {
  int rc = 0;
#ifdef OWC_WASM
  bool last;
  struct OwcOpenFileDescription *ofd;
#endif
  if (!fd) return 0;
#ifdef OWC_WASM
  ofd = fd->owc_ofd;
  unassert(ofd && ofd->descriptors > 0);
  last = !--ofd->descriptors;
  if (!last) {
    fd->owc_ofd = 0;
    OwcReleaseOpenFileDescription(ofd);
    FreeFd(fd);
    return 0;
  }
  ofd->alive = false;
#endif
  unassert(fd->cb);
  if (fd->dirstream) {
    rc = VfsClosedir(fd->dirstream);
  } else {
    rc = fd->cb->close(fd->fildes);
  }
#ifdef OWC_WASM
  fd->owc_ofd = 0;
  OwcReleaseOpenFileDescription(ofd);
#endif
  FreeFd(fd);
  return rc;
}

void DestroyFds(struct Fds *fds) {
  struct Dll *e, *e2;
  for (e = dll_first(fds->list); e; e = e2) {
    e2 = dll_next(fds->list, e);
    dll_remove(&fds->list, e);
#ifdef OWC_WASM
    CloseFd(FD_CONTAINER(e));
#else
    FreeFd(FD_CONTAINER(e));
#endif
  }
  unassert(!fds->list);
  unassert(!pthread_mutex_destroy(&fds->lock));
}

static int GetFdSocketType(int fildes, int *type) {
  socklen_t len = sizeof(*type);
  return VfsGetsockopt(fildes, SOL_SOCKET, SO_TYPE, type, &len);
}

static bool IsNoRestartSocket(int fildes) {
  struct timeval tv = {0};
  socklen_t len = sizeof(tv);
  VfsGetsockopt(fildes, SOL_SOCKET, SO_RCVTIMEO, &tv, &len);
  return tv.tv_sec || tv.tv_usec;
}

void InheritFd(struct Fd *fd) {
#ifndef DISABLE_SOCKETS
  socklen_t addrlen;
  if (!fd) return;
  if (!GetFdSocketType(fd->fildes, &fd->socktype)) {
    fd->norestart = IsNoRestartSocket(fd->fildes);
    addrlen = sizeof(fd->saddr);
    VfsGetsockname(fd->fildes, (struct sockaddr *)&fd->saddr, &addrlen);
  }
#endif
}

void AddStdFd(struct Fds *fds, int fildes) {
  int flags;
  if ((flags = VfsFcntl(fildes, F_GETFL, 0)) >= 0) {
    InheritFd(AddFd(fds, fildes, flags));
  }
}
