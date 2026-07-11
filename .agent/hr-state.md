# HR State

## Root Contract

- Job to be done: consolidate all relevant Blink/OWC Git work into one clear canonical forward branch without losing uncertain work or rewriting published history.
- User-visible outcome: maintainers can resume from one clean, verified branch and audit every integration, preservation ref, exclusion, and remaining blocker.
- Done means: worktree/refs/branches/worktrees/stashes/reflogs/untracked state are inventoried; uncertain work has explicit safety refs; relevant coherent work is integrated; canonical branch is checked out where safe; native/WASM/OWC checks are run at appropriate depth; final state and residual risk are explicit.
- Non-goals / constraints: no force-push, published-history rewrite, branch/worktree/stash deletion, discarded changes, unauthorized push, secrets/caches/generated or machine-local artifacts in commits, or speculative integration of unverifiable work.
- Quality bar: every integration or exclusion is supported by commit/diff intent and ancestry evidence; preservation precedes mutation; verification distinguishes native, WASM artifact, and OWC host/integration behavior.

## Active Frontier

- Parent claim: `owc-wasm` at `a554d96` is the clean canonical product history and supersedes rejected artifact source `4401af2`.
- Child claim: the reconstructed OFD/epoll/signal-queue behavior restores the two OWC host regressions without losing other consolidated work.
- Current leaf: obtain OWC ABI-v3 execution evidence for `fd_semantics`, `signalfd_records`, then all 282 binfmt tests against stripped artifact `96c71517…`.
- Why this is highest impact now: source, build, stripping, and validation are stable; only the external host can prove the behavioral root claim under the no-touch OWC constraint.
- Acceptance gate: two discriminating fixtures pass, full 282-test binfmt suite passes, artifact hash/size match, and the Blink worktree stays source-clean.
- Proof budget: exact lost-patch replay evidence, native/WASM builds, module validation/ABI inspection, then OWC host results.
- Stop / re-rank condition: either discriminating fixture fails, the copied artifact hash differs, or OWC exposes another consolidation-caused regression.

## Ledger

- Invariant change: prior production-release-audit root -> preservation-first Git consolidation; forcing evidence: delegated user request; prior audit remains evidence for branch relevance and release tests but its no-implementation constraint is stale.
- Existing evidence: `origin/HEAD` is `origin/master`; only `master` tracks origin; current checkout is untracked local `owc-wasm` at `de9e26b`; clone is shallow.
- Existing incident evidence: `.agent/INCIDENT-2026-07-11-reset-hard.md` records destroyed uncommitted fd-event work and recoverable loose objects/tests; no cleanup is allowed before triage.
- Safety proven: 86 refs under `refs/safety/blink-consolidation-20260711/` protect branch/remote/tag tips, stashes, detached/reflog/lost-found commits, Codex trees, root untracked files, and curated hand-authored scratch sources; caches/binaries/rootfs/logs were excluded.
- Canonical decision: retain `owc-wasm` as product canonical; keep `master` equal to `origin/master` as upstream vendor baseline. Advancing `master` would conflate product and only-tracked upstream history; a new final integration branch would preserve ambiguity.
- Integration decision: selective cherry-picks/intent ports beat whole-branch merges (mixed duplicates/diagnostics/obsolete work) and preserve-only (would omit proven missing fixes).
- Concurrent amend reconciled: `owc-wasm` advanced `de9e26b -> 1989c7c -> 9723fff`; `9723fff` adds the required backward-jump chain starvation guard, while both earlier tips have safety refs.
- Integrated canonical history: `3eb13e7`, `4ad0041`, `c3bddbc`, `db52580`, `7bde998`, `1e050e3`, `232eb83`, and `4401af2` capture the selected mmap, TTY/readv, scheduler, OOM/page-lock, memory, freestanding, and regression-fixture work.
- Reset-lost source reconstruction: preserved Codex session patch bodies reproduced the prior shared OFD/status flags, retained epoll targets/FIFO readiness, readiness generations, signalfd record queues, sender metadata, and fork/current-System semantics; `a554d96` commits that recovery plus child-machine queue reset and a native fallback.
- Rejected candidate: OWC measured `4401af2` artifact `de667579…` at 280/282; it is preserved as `refs/safety/blink-consolidation-20260711/rejected/owc-host-280-of-282` and is not canonical.
- Superseding artifact: raw `dc45bd3c…` (829424 bytes), stripped `96c71517…` (431884 bytes); both validate with all WASM features, use 61 `owc` imports, 11 exports, table 954, memory 1024..32768 pages.
- Native evidence: `a554d96` completes a default native build. `gmake check` still aborts at `blink/blink.c:212 m->canhalt` in the pre-existing MapOwcVdso path, independently reproduced at pre-consolidation `9723fff`.
- Safety namespace now contains 93 refs, adding the rejected OWC candidate, five unrelated unreachable bitscan WIP commits, and non-destructive snapshot `b7efa7c` for the dirty `owc-memops` worktree; no branches, worktrees, or stashes were deleted.

## Open Risks

- Shallow boundaries hide older publication history, but every local product branch descends from post-boundary `master`, so local comparisons are complete.
- The reset-destroyed tracked fd-event implementation was not recoverable from Git; exact patch bodies were recovered from a preserved local Codex session and committed, but OWC host execution remains the behavioral provenance gate.
- Remote fetch refspec only tracks `origin/master`, so absence of remote topic refs is not proof they were never published.
- Fused TEST8/Jcc work needs a new descriptor kind plus external host support; preserved, not integrated in this repository-only pass.
- `OWC_COOP_TEST` is not ABI-equivalent and does not compile the OWC-only OFD/signal record types; compiled guest fixtures require the real OWC host for acceptance.
- The native full suite is blocked by a pre-existing vDSO mapping assertion; this is not attributed to consolidation and was not mixed into the urgent OWC recovery commit.

## Next Move

- Receive the OWC run for stripped artifact `96c71517…`; if 282/282 passes, restore the OWC build configuration, recheck refs/status/artifact, and close with a complete consolidation/proof report.
