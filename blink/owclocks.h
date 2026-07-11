#ifndef BLINK_OWCLOCKS_H_
#define BLINK_OWCLOCKS_H_
#ifdef OWC_WASM
#include <stdbool.h>
#include <stdint.h>

#include "blink/types.h"

// POSIX advisory record locks (fcntl F_SETLK/F_SETLKW/F_GETLK) for the
// OWC_WASM build. The host VFS has no lock primitive, so locks live in a
// per-wasm-instance table keyed by (dev, ino) with the guest pid as the
// lock owner. All guest processes hosted by one blink instance (fork,
// posix_spawn via the coop scheduler) observe each other's locks;
// processes running in a different wasm instance do not. That covers the
// dominant consumer — sqlite serializing its own journal/WAL access —
// which routes every lock through a single fd per inode within one
// process tree.
//
// end == OWC_LOCK_EOF means "to end of file" (l_len == 0).
#define OWC_LOCK_EOF INT64_MAX

struct OwcLockInfo {
  int type;   // F_RDLCK / F_WRLCK
  int pid;    // owner
  i64 start;  // inclusive
  i64 end;    // exclusive, or OWC_LOCK_EOF
};

// Applies (or, for F_UNLCK, removes) a lock over [start, end). Replaces
// any overlapping segments the owner already holds, splitting them as
// needed. Returns 0, or -1 with errno EAGAIN when a conflicting lock held
// by another pid overlaps (F_SETLKW is treated the same way: the caller
// surfaces EAGAIN rather than blocking, matching how sqlite's busy
// handler retries).
int OwcLocksApply(u64 dev, u64 ino, int pid, int type, i64 start, i64 end);

// F_GETLK: fills *out with the first conflicting lock, or sets
// out->type = -1 when the range could be locked (caller reports F_UNLCK).
void OwcLocksTest(u64 dev, u64 ino, int pid, int type, i64 start, i64 end,
                  struct OwcLockInfo *out);

// POSIX close semantics: closing any descriptor of a file drops every
// lock the process holds on it.
void OwcLocksDropFile(u64 dev, u64 ino, int pid);

// Process teardown: drop all locks owned by pid.
void OwcLocksDropPid(int pid);

// Cheap guard so hot paths (close) can skip the identity fstat when the
// process holds no locks at all — the common case.
bool OwcLocksPidHoldsAny(int pid);

#endif /* OWC_WASM */
#endif /* BLINK_OWCLOCKS_H_ */
