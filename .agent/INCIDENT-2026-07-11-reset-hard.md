# INCIDENT: uncommitted working-tree changes destroyed by `git reset --hard` (2026-07-11 ~05:25 JST)

While repairing a `git commit --amend` collision (the stage-3 JIT session's
amend landed on top of a parallel session's fresh cherry-pick `18faa16`),
`git reset --hard d92420a` was run in /Users/aaron/git/blink with the
fd-events session's UNCOMMITTED modifications still in the working tree.

## What was lost

Uncommitted modifications (relative to d92420a) to these tracked files:

- blink/fds.c, blink/fds.h
- blink/ioctl.c
- blink/machine.h
- blink/memorymalloc.c
- blink/signal.c, blink/signal.h
- blink/syscall.c
- test/owc-fdevents/build.sh

## What survived / mitigating facts

- ALL committed work is intact (fd-translation fix 6b752f9, task33
  instrumentation, CPUID/REP MOVSB fixes as cherry-picks 11e034d/d92420a).
- The full fd-events ABI v3 (61 imports, including the six inotify calls)
  is already COMMITTED — a clean build of d92420a has a byte-identical
  import set to the vendored artifact.
- The vendored artifact built FROM the lost tree survives at
  /Users/aaron/git/owc/vendor/blink/blink.wasm (824444 B, sha256 7600acf8…),
  so OWC keeps running the lost behavior; only source for the delta is gone.
- Untracked new files survived: test/owc-fdevents/{eventfd_blocking,
  fd_semantics,signalfd_records,signalfd_fork,timerfd_semantics}.c.
- Compiled delta between the lost tree and clean d92420a is small (~1.5 KB
  of code in an 823 KB artifact, partly attributable to commits the lost
  build predated). The four fd-events node fixtures behave identically on
  both artifacts.

## Recovery pointers (if the delta matters)

- The editing agent's patch history: ~/.codex/sessions/2026/07/11/
  rollout-2026-07-11T02-45-54-*.jsonl and rollout-2026-07-11T02-11-17-*.jsonl
  (heavy fds.c apply_patch activity; earlier legs on 2026/07/10).
- Loose git blobs from stash/index events remain in .git/objects (clusters
  at 03:06:20, 03:28, 04:06, 04:18 on 07-11); `git fsck --lost-found` ran,
  blobs are in .git/lost-found/other.
- The signalfd_fork.c test (untracked, survived) suggests the WIP was
  signalfd-across-fork semantics in signal.c/signal.h.
