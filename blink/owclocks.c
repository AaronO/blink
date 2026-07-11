/*-*- mode:c;indent-tabs-mode:nil;c-basic-offset:2;tab-width:8;coding:utf-8 -*-│
│ vi: set et ft=c ts=2 sts=2 sw=2 fenc=utf-8                               :vi │
╞══════════════════════════════════════════════════════════════════════════════╡
│ OWC guest-side POSIX record locks (see owclocks.h for the model).            │
╚─────────────────────────────────────────────────────────────────────────────*/
#include "blink/owclocks.h"

#ifdef OWC_WASM

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>

#include "blink/errno.h"
#include "blink/owc.h"  // F_RDLCK/F_WRLCK/F_UNLCK fallbacks for wasi musl

struct OwcLock {
  struct OwcLock *next;
  u64 dev;
  u64 ino;
  int pid;
  int type;   // F_RDLCK / F_WRLCK
  i64 start;  // inclusive
  i64 end;    // exclusive, or OWC_LOCK_EOF
};

static struct OwcLock *g_locks;

static bool Overlaps(const struct OwcLock *l, i64 start, i64 end) {
  return l->start < end && start < l->end;
}

static bool Conflicts(const struct OwcLock *l, int pid, int type, i64 start,
                      i64 end) {
  if (l->pid == pid) return false;
  if (!Overlaps(l, start, end)) return false;
  return type == F_WRLCK || l->type == F_WRLCK;
}

static struct OwcLock *FindConflict(u64 dev, u64 ino, int pid, int type,
                                    i64 start, i64 end) {
  struct OwcLock *l;
  for (l = g_locks; l; l = l->next) {
    if (l->dev == dev && l->ino == ino &&
        Conflicts(l, pid, type, start, end)) {
      return l;
    }
  }
  return 0;
}

// Removes the owner's coverage of [start, end) on (dev, ino), splitting
// segments that straddle the boundary. Returns 0, or -1 on ENOMEM (the
// table is left unchanged in that case for the segment being split).
static int Carve(u64 dev, u64 ino, int pid, i64 start, i64 end) {
  struct OwcLock *l, *tail, **p = &g_locks;
  while ((l = *p)) {
    if (l->dev != dev || l->ino != ino || l->pid != pid ||
        !Overlaps(l, start, end)) {
      p = &l->next;
      continue;
    }
    if (l->start < start && end < l->end) {
      // Split into head [l->start, start) and tail [end, l->end).
      if (!(tail = (struct OwcLock *)malloc(sizeof(*tail)))) return enomem();
      *tail = *l;
      tail->start = end;
      l->end = start;
      tail->next = l->next;
      l->next = tail;
      return 0;  // nothing else can overlap a range one segment contained
    }
    if (l->start < start) {
      l->end = start;  // trim tail
      p = &l->next;
    } else if (end < l->end) {
      l->start = end;  // trim head
      p = &l->next;
    } else {
      *p = l->next;  // fully covered
      free(l);
    }
  }
  return 0;
}

int OwcLocksApply(u64 dev, u64 ino, int pid, int type, i64 start, i64 end) {
  struct OwcLock *l;
  if (type != F_UNLCK && FindConflict(dev, ino, pid, type, start, end)) {
    return eagain();
  }
  if (Carve(dev, ino, pid, start, end) == -1) return -1;
  if (type == F_UNLCK) return 0;
  if (!(l = (struct OwcLock *)malloc(sizeof(*l)))) return enomem();
  l->dev = dev;
  l->ino = ino;
  l->pid = pid;
  l->type = type;
  l->start = start;
  l->end = end;
  l->next = g_locks;
  g_locks = l;
  return 0;
}

void OwcLocksTest(u64 dev, u64 ino, int pid, int type, i64 start, i64 end,
                  struct OwcLockInfo *out) {
  struct OwcLock *l = FindConflict(dev, ino, pid, type, start, end);
  if (!l) {
    out->type = -1;
    return;
  }
  out->type = l->type;
  out->pid = l->pid;
  out->start = l->start;
  out->end = l->end;
}

void OwcLocksDropFile(u64 dev, u64 ino, int pid) {
  struct OwcLock *l, **p = &g_locks;
  while ((l = *p)) {
    if (l->dev == dev && l->ino == ino && l->pid == pid) {
      *p = l->next;
      free(l);
    } else {
      p = &l->next;
    }
  }
}

bool OwcLocksPidHoldsAny(int pid) {
  struct OwcLock *l;
  for (l = g_locks; l; l = l->next) {
    if (l->pid == pid) return true;
  }
  return false;
}

void OwcLocksDropPid(int pid) {
  struct OwcLock *l, **p = &g_locks;
  while ((l = *p)) {
    if (l->pid == pid) {
      *p = l->next;
      free(l);
    } else {
      p = &l->next;
    }
  }
}

#endif /* OWC_WASM */
