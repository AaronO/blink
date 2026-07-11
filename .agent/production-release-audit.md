# Blink `owc-wasm` Production Release Audit

Date: 2026-07-10  
Candidate: branch `owc-wasm`, `HEAD=cf8f0f0`, plus the current uncommitted changes in `blink/owc.h`, `blink/syscall.c`, and `blink/vfs.c`  
Verdict: **NO-GO for the next major production release**

## Executive summary

The candidate has a credible and unusually broad capability base: freestanding wasm32 Blink, x86-64 ELF execution, cooperative threads, real fork/exec, epoll/eventfd, dynamic musl, networking, N-API, AVX/AVX2, and a tier-1 wasm JIT. A fresh full wasm build succeeds, and basic execution plus boot-time cwd work with JIT both off and on through the production TypeScript host.

It is not release-ready. Four independent release blockers were demonstrated against the fresh artifact:

1. A child process's `chdir()` changes the parent's cwd.
2. A child `execve()` changes the parent's `/proc/self/exe`.
3. The realistic `vfork -> dup3(pipe, stdout) -> exec -> parent read` path loses captured output.
4. The host ABI is not consumed atomically: the production host implements the new `chdir_notify` import, but the standalone regression harness cannot instantiate the artifact.

The central pattern is broader than these tests: functionality evolved from one guest process per Blink instance to multiple `struct System` processes in one wasm instance, but several formerly valid globals still represent process-local state. The next release should be organized around a single process-context and kernel-object isolation program, followed by a real OWC release gate. Feature work should pause until those foundations are green.

## Scope and evidence

This audit covers the current working tree, not just `HEAD`. It inspected repository structure, history, build and release scripts, CI, OWC host imports, VFS/process state, scheduler, syscall emulation, JIT policy, test wiring, performance records, documentation, and the current sibling fix branches.

Direct verification performed:

- `git diff --check`: pass.
- Full `gmake -j8 o/owc-wasm/post/blink.wasm`: pass after allowing Zig access to its normal compiler cache.
- Artifact contract: 50 function imports, all in namespace `owc`; 11 exports; memory 64 MiB initial / 2 GiB maximum.
- Production-host `hello`: pass, JIT off and on.
- Production-host boot cwd (`cwd-check`): pass, JIT off and on.
- Fork cwd isolation: fail with exit 7, JIT off and on.
- Fork `/proc/self/exe` isolation: fail with exit 4, JIT off and on.
- Threaded vfork+exec control: pass, JIT off and on.
- Vfork stdout-capture path: fail with exit 4, JIT off and on.
- Basic child-close/parent-read `eventfd` isolation control: pass, JIT off and on; more discriminating fd-number collision cases remain untested.
- Existing native fixture binary: pthread, mutex, condvar, SSE context, pipe, and Go hello pass. Its epoll/eventfd fixture fails `ENOSYS` because that binary was built without `OWC_COOP_TEST`, so it is not valid evidence for the claimed cooperative epoll path.
- `make check` was inspected with `gmake -n`: under `MODE=owc-wasm` it follows native test recipes, attempts to execute wasm outputs as host programs, and includes network downloads. It is not an OWC release gate.

Not verified here:

- Full OWC browser end-to-end behavior, deployment, rootfs composition, or cross-browser support.
- A clean Linux builder or a second independent machine/toolchain.
- The full upstream Blink suite after the OWC changes.
- Sanitizer, fuzzing, long-soak, memory-pressure, or hostile-guest campaigns.
- Production telemetry, rollback, or canary mechanics in the consuming OWC repository.

## Repository and architecture snapshot

- Last tag: `1.1.0` (2024-01-20); current description is `1.1.0-69-gcf8f0f0-dirty`.
- OWC work since upstream base `f006a4f`: 48 commits, 122 changed files, approximately 26,541 added and 389 deleted lines.
- C/H code: approximately 112,363 lines across 402 files.
- Highest-churn files are `blink/syscall.c`, `blink/owc.c`, `blink/owcjit.c`, `blink/owcsched.c`, `blink/machine.*`, and `blink/vfs.c`—the exact files that carry process and runtime invariants.
- The wasm artifact imports a privileged 50-function `owc` host ABI spanning filesystem, process, network, JIT, N-API, clock, entropy, and boot services.
- The wasm build uses a custom freestanding runtime (`blink/owcrt`), a software MMU, a cooperative scheduler, a global hostfs/VFS layer, and optional host-compiled tier-1 blocks.

High-level flow:

```text
guest x86-64 ELF
  -> Blink decoder/interpreter
     -> optional OWC JIT serialization -> host WebAssembly compilation
     -> Linux syscall emulation
        -> guest-internal scheduler / synthetic fds / VFS
        -> 50-function `owc` host ABI
           -> OWC TypeScript VFS, process, socket, JIT, N-API, and runtime services
```

## Readiness scorecard

Scores are 1 (release-blocking) to 5 (production-proven).

| Dimension | Score | Evidence-based assessment |
| --- | ---: | --- |
| Core ELF execution | 3 | Basic static ELF, cwd, threads, Go hello, AVX work, and JIT paths exist; larger workloads have historical evidence. |
| Process correctness and isolation | 1 | Cwd and `/proc/self/exe` isolation fail; vfork pipe capture fails; more process-local globals remain. |
| Test and regression evidence | 1 | Useful fixtures exist but OWC tests are not wired into `make check` or CI; some decisive fixtures live only on another branch. |
| Build and release engineering | 1 | Host-specific absolute tool paths, non-reproducible metadata, no OWC CI/release workflow, and split artifact/host verification. |
| Security and resource safety | 2 | WebAssembly contains host memory faults and Blink has native sanitizer modes, but OWC boundaries lack a dedicated hostile-input/resource gate. |
| Performance and capacity | 2 | Tier-1 JIT helps hot work but regresses some short workloads and remains about 9.4x slower than wasm-native on `compute_mix`. |
| Documentation and compatibility contract | 1 | Root README does not document OWC; notes are stale/contradictory; no versioned ABI or compatibility matrix. |
| Operability and diagnostics | 2 | Host tracing and some counters exist, but production crash packets, stable diagnostics, SLOs, and rollback evidence are absent here. |

## Release-blocking findings

### B1 — Guest cwd is global across guest processes

Severity: Blocker  
Confidence: Proven

`blink/vfs.c` stores cwd in global `g_cwdinfo`; relative traversal, `chdir`, `fchdir`, `getcwd`, and `AT_FDCWD` all use that one pointer. OWC real fork creates another `struct System` in the same wasm instance, so the global is shared across processes.

The current patch correctly applies `boot_info.cwd` for a single process but does not change ownership. A direct fixture established `/cwd_a` in the parent, forked, changed the child to `/cwd_b`, then statted a relative marker in the parent. Both JIT modes returned:

```text
exitCode=7
BUG: parent lost cwd after child chdir: No such file or directory
```

Branch `owc-avx2-sha` at `5002544` already contains a per-`System` cwd design and `fork_cwd_isolation.c`, but it is based before five recent JIT/performance commits and is not merged into the current candidate.

Required resolution:

- Move cwd ownership into a per-guest-process context attached to `struct System`.
- Define fork inheritance, exec preservation, teardown, and reference ownership explicitly.
- Keep a bootstrap cwd only before the first `System` exists.
- Commit the isolation fixture and run it with interpreter, JIT, and strict-JIT verification.

### B2 — `/proc/self/exe` is global across guest processes

Severity: Blocker  
Confidence: Proven

`blink/procfs.c` stores the active executable in global `g_selfexeinfo`; every load overwrites it and `/proc/self/exe` reads it without process identity.

A direct fixture started the parent as `/proc-exe`, forked and exec'd the child as `/other`, then re-read the parent's link. Both JIT modes returned:

```text
exitCode=4
BUG: parent exe changed from /proc-exe to /other
```

Required resolution:

- Move executable identity into the same per-`System` process context.
- Fork inherits the old identity; successful exec replaces only the target process's identity.
- Add parent/child concurrent readlink coverage and deleted-executable semantics.

### B3 — Vfork pipe/stdio capture is broken

Severity: Blocker  
Confidence: Proven

The simple threaded `CLONE_VFORK|CLONE_VM -> exec` control passes. The realistic `os/exec` shape—pipe, child `dup3(write_end, 1)`, close inherited ends, exec, parent read—fails in both JIT modes:

```text
exitCode=4
BUG: captured -1 bytes
```

This affects command output capture, a core primitive for Go tooling, shell pipelines, compilers, package managers, and subprocess APIs. A detailed fixture already exists on branch `5002544` but is explicitly not wired into a check target.

Required resolution:

- Model vfork/exec fd-table sharing and handoff, including `dup3`, close, CLOEXEC, pipe endpoint lifetime, and parent resumption.
- Make the existing failing fixture mandatory.
- Add controls for inherited stdio, separate stdout/stderr, large output, early child failure, and parent cancellation.

### B4 — `chdir_notify` cannot represent multi-process identity

Severity: Blocker  
Confidence: Source-proven protocol gap

The new import is `chdir_notify(path, len)` and `OwcNotifyChdirIfReal(struct Machine *m)` does not pass `m->system->pid`. Once one wasm instance contains multiple guest processes, the host cannot know which guest process changed cwd. A real fork child's `chdir()` is not a spawn probe, so it will emit the same top-level callback as the parent.

Required resolution:

- Either keep all forked-process cwd state internal and notify only the externally represented top-level process, or version the ABI to include guest process identity and define lifecycle mapping.
- Do not merge the current path-only callback as the final multi-process protocol.

### B5 — Host ABI consumers are split and unversioned

Severity: Blocker  
Confidence: Proven

The production TypeScript host contains `chdir_notify`; the standalone `scripts/blink-node-harness.mjs` does not. The fresh artifact fails before `_start` in the standalone harness:

```text
LinkError: import function owc:chdir_notify must be callable
```

There is no machine-readable ABI version, import manifest, optional-import negotiation, or consumer compatibility test in this repository. Every added wasm import is mandatory at instantiation.

Required resolution:

- Create a checked-in ABI manifest with names, signatures, version, ownership, error semantics, blocking behavior, and optionality.
- Generate or validate C declarations and TypeScript host stubs from the same source.
- Snapshot the module import/export surface in CI.
- Require the production host, standalone harness, browser host, and any benchmark harness to pass the same contract test before artifact promotion.

### B6 — No executable OWC release gate

Severity: Blocker  
Confidence: Proven

Only `.github/workflows/cygwin.yml` exists. It targets upstream native Blink on selected branches and never configures `OWC_WASM`. None of `test/owc-*` is wired into `test/test.mk`, `make check`, or CI. `make check` under the OWC configuration follows native recipes and is not a valid wasm-host integration run.

Required resolution:

- Add one canonical `owc-check` entry point that builds the artifact, compiles local fixtures, validates ABI, and runs the release matrix through the production-equivalent host.
- Make it hermetic: no mutable sibling checkout, personal path, or network dependency.
- Run it in CI on every OWC change and before artifact promotion.

## High-priority findings

### H1 — More process-local state remains global

The cwd and exe failures are instances of a wider ownership problem:

- `g_owc_umask`, session id, process group, and tty process-group state are global in `blink/owc.c`.
- synthetic kernel objects are in global `g_owc_synthetic_fds`, and lookup/close uses only the integer fd; separate process fd tables can reuse the same number.
- futex wait/wake/requeue matches only `futex_addr`, not `struct System`/address-space identity; `FUTEX_PRIVATE` is stripped before dispatch.
- spawn-probe and child bookkeeping use global lists and counters.

A basic inherited eventfd child-close control passed because shared file-description refcounting delayed final close. That does not cover independent same-number allocation or cross-process epoll membership. These are high-risk, unproven boundaries.

Next step: define a process-state ownership table for every OWC global: owner (wasm instance, guest process, guest thread, fd description, mount namespace, terminal session), inheritance rule, exec rule, and teardown rule. Refactor by ownership class and attach a discriminating fork/isolation fixture to each move.

### H2 — JIT verification is partial by default

`OWC_JIT_VERIFY` is compiled on, but blocks with memory side effects are now compiled by default and skip the first-run interpreter differential. Only `OWC_JIT_STRICT_VERIFY` restores blacklisting of unverifiable blocks. `vendor-notes.md` says verification applies to every compiled block, which is no longer true.

This is not automatically incorrect—the compiled records call the same C handlers—but it removes the strongest oracle from exactly the paths with external effects.

Release gate:

- Run the full workload matrix in interpreter mode, normal JIT mode, and strict-verify mode.
- Add memory-effect-specific JIT tests, SMC invalidation stress, signal interruption, and repeated compile/free/table-growth stress.
- Treat any interpreter/JIT output, exit, memory, signal, or fd divergence as a blocker.

### H3 — Build output is not reproducible or portable

The OWC configure path defaults to absolute Homebrew paths for Zig 0.14.1 and LLVM tools. Build metadata embeds the current timestamp and git state. During this audit the artifact hash changed from `a890bf...` to `bc79ef...` after a full rebuild with no tracked source change, consistent with embedded build metadata.

Release gate:

- Provide a pinned container or toolchain bootstrap for Linux and macOS.
- Support `SOURCE_DATE_EPOCH` or omit volatile metadata from release bytes.
- Build twice in isolated directories and require identical SHA-256.
- Emit artifact size, hash, source revision, toolchain digest, ABI version, and test-run identifier as promotion metadata.

### H4 — Security assurance does not match the privilege boundary

The wasm module is isolated from host memory, but it is still a privileged interpreter for untrusted guest binaries and calls 50 host functions touching filesystem, process state, sockets, JIT code generation, and N-API. The OWC build uses `NDEBUG` and `-fno-stack-protector`; native sanitizer modes exist but are not wired to OWC-specific state machines. No security policy, fuzz target, CodeQL/static-analysis workflow, SBOM, or OWC threat model is present.

Required before major production:

- Threat-model guest ELF, guest syscall inputs, malicious VFS names/data, malformed host responses, JIT descriptors, N-API callbacks, and resource exhaustion.
- Run OWC cooperative/native proxies under ASan and UBSan; run upstream TSAN where meaningful.
- Fuzz the ELF loader/decoder, VFS path handling, JSON/base64 host-response parsers, OJIT decoder, syscall structure translators, DNS parser, and N-API argument bridge.
- Audit always-on assertions at untrusted boundaries so malformed input yields a guest error or controlled process exit instead of terminating the whole runtime.

### H5 — Resource governance is undefined

The artifact starts at 64 MiB and can grow to 2 GiB. Real fork eagerly copies the real-mode region and every mapped page table leaf. Cooperative scheduling is single-host-threaded, and synchronous host imports can block all guest tasks. No per-process memory, fd, JIT table, fork count, CPU quantum, wall-clock, or output budget is enforced here.

Required before major production:

- Define default and hard caps for wasm memory, guest RSS/VSS, process/thread count, fd count, JIT blocks/table growth, fork depth, output, and execution time.
- Make limit failures deterministic Linux errors where possible.
- Add fork bombs, fd churn, memory pressure, long-running imports, blocked scheduler, and repeated exec stress tests.
- Measure peak memory and event-loop blocking for every release workload.

### H6 — Compatibility and release documentation are stale

The root README documents upstream native Blink and claims broad production worthiness, but does not mention the OWC wasm target, its ABI, supported workloads, security model, or limitations. `vendor-notes.md` mixes historical states: it says the current threshold is 500 but later recommends 50, records 37 imports while the current artifact has 50, and includes resolved and unresolved Go/network blockers. `WRITEUP.md` is a useful incident report tied to another branch, not a current release note.

Required resolution:

- Add an OWC architecture/ABI document, supported-workload matrix, known-limitations page, build/test guide, and troubleshooting guide.
- Add a changelog and choose an explicit product version separate from historical Blink 1.1.0 metadata.
- Generate the capability table from executable tests where practical.

## Performance assessment

The committed post-fix benchmark is useful directional evidence, not a release gate. It depends on personal absolute paths and a sibling OWC checkout, and it predates the current process-state changes.

Key p50 results:

- Startup hello: approximately 79.6 ms wasm/JIT on.
- `compute_mix`: 834.0 ms wasm/JIT versus 88.9 ms direct wasm-native—about 9.4x slower.
- BusyBox grep/sort: JIT improves p50 from 5273.8 ms to 3290.9 ms, but JIT max is 5351.5 ms.
- esbuild transform: JIT improves 1422.7 ms to 1236.5 ms.
- esbuild version: JIT regresses 260.8 ms to 275.0 ms.
- Go hello: JIT regresses 128.8 ms to 130.1 ms.

Production recommendation:

- Define p50/p95, peak memory, artifact-size, and JIT-block budgets for startup, shell pipeline, esbuild transform, Go command, Bun JS, RubyGems, dynamic load, N-API, network, and interactive TTY flows.
- Compare normal JIT, strict JIT, and interpreter for correctness first; select defaults from workload SLOs, not microbenchmarks alone.
- Track compile count and bytes because a faster p50 bought with unbounded table growth is not a production win.

## Release gates and current status

| Gate | Exit criterion | Current |
| --- | --- | --- |
| G0 Candidate integrity | One reviewed source branch, clean generated artifact, no competing unmerged correctness implementation | Red |
| G1 Hermetic build | Clean pinned-toolchain build on CI; two isolated builds have identical hash | Red |
| G2 Host ABI | Versioned manifest; all consumers instantiate; import/export snapshot approved | Red |
| G3 Process semantics | Cwd, exe, fd, pipe, futex, signals, umask, session/pgrp, fork/exec isolation pass | Red |
| G4 Core workloads | Required static/dynamic, shell, Go, Bun, Ruby, esbuild, N-API, network, and TTY flows pass | Red/unknown |
| G5 JIT correctness | Interpreter, normal JIT, and strict-verify outputs match; SMC and table stress pass | Yellow/unknown |
| G6 Security/resources | Threat model complete; sanitizer/fuzz/stress gates green; limits enforced | Red |
| G7 Performance | Agreed p95/memory/size budgets pass on target browsers/hardware | Red/unknown |
| G8 Release supply chain | Automated versioned artifact, checksums, provenance/SBOM, changelog, rollback bundle | Red |
| G9 Operability | Crash packet, counters, diagnostics, canary and rollback drills demonstrated | Red/unknown |

## Recommended roadmap

### Phase 0 — Stop-the-line correctness convergence (days 0–3)

Goal: produce one candidate whose multi-process kernel model is internally coherent.

1. Preserve the current work, then choose one cwd design. Do not merge both the simple `e981e14` global/path-callback patch and the per-System `5002544` patch as independent fixes.
2. Port the per-`System` cwd and `/proc/self/exe` changes from `5002544` onto current `HEAD`, preserving the five newer JIT/performance commits.
3. Redesign `chdir_notify` for multi-process identity or constrain it to the externally represented process.
4. Fix vfork fd-table and pipe endpoint handoff.
5. Inventory and correct remaining ownership globals: umask/session/pgrp, synthetic fds, futex keys, spawn bookkeeping, and relevant VFS/procfs state.
6. Commit the four audit repros plus same-number synthetic-fd and cross-process futex isolation tests.

Exit criteria: B1–B5 pass with JIT off, JIT on, and strict verify; no known failing process primitive is left unwired.

Primary roles: runtime owner, Linux-semantics reviewer, OWC host owner.

### Phase 1 — Make correctness executable (days 3–7)

Goal: one command and one CI workflow answer whether an artifact is promotable.

1. Add `gmake owc-check` or an equivalent checked-in runner.
2. Build the wasm, fixtures, and a minimal production-equivalent host from declared dependencies.
3. Validate all 50 imports and 11 exports against a versioned manifest.
4. Run unit fixtures in interpreter, normal JIT, and strict-verify modes.
5. Add process/fd/futex/signal stress and negative/error-path cases.
6. Keep upstream native `make check` as a separate compatibility gate; do not conflate it with OWC integration.
7. Run on a pinned Linux builder and macOS arm64; cache only immutable toolchain inputs.

Exit criteria: clean checkout to green report with no sibling repo or personal path; every failure names the violated capability.

Primary roles: build/release owner, runtime owner, CI owner.

### Phase 2 — Security, limits, and operability (week 2)

Goal: safely run hostile or buggy guest workloads without taking down the host runtime.

1. Complete the threat model and ownership table.
2. Add native OWC cooperative ASan/UBSan jobs and focused fuzz harnesses.
3. Establish memory/process/fd/JIT/time/output limits and Linux-shaped failure behavior.
4. Add deterministic crash packets: source/artifact hash, ABI version, guest RIP/op bytes, syscall, pid/tid, scheduler state, memory summary, JIT mode, and recent trace ring.
5. Stress fork/exec, fd churn, SMC, signals, N-API callback reentry, malformed host responses, and OOM.

Exit criteria: no high-severity finding open; limit and crash-path tests pass; fuzz/sanitizer campaigns meet agreed duration with zero unresolved failure.

Primary roles: security reviewer, runtime owner, host owner, SRE/operability owner.

### Phase 3 — Workload qualification and performance (weeks 2–3)

Goal: prove the product workflows, not just emulator primitives.

Required matrix:

- static musl fixtures and BusyBox shell/pipelines;
- dynamic musl executable and `dlopen`;
- Go `version`, `env`, build, run, and output capture;
- Bun `--version` and real JavaScript execution;
- Ruby with RubyGems and gem command;
- esbuild version and transform;
- N-API addon load, call, callback, failure, and repeated unload;
- DNS/TCP client, nonblocking I/O, server accept, timeout, and browser egress;
- interactive TTY, job control, signals, resize, EOF, and cancellation.

For each workload record exact artifact/host/rootfs hashes, exit/output contract, p50/p95, peak memory, JIT blocks/bytes, and known unsupported behavior.

Exit criteria: all must-have workflows green in target browsers; performance budgets pass; unsupported behavior is explicit and product-acceptable.

Primary roles: product/runtime owner, performance owner, browser integration owner.

### Phase 4 — Release candidate and supply chain (week 4)

Goal: create a releasable, reversible, auditable artifact.

1. Select the major version and freeze the ABI/capability contract.
2. Produce deterministic wasm, checksum, provenance, SBOM/license inventory, changelog, compatibility matrix, and migration notes.
3. Run RC soak and browser matrix on the exact bytes to be shipped.
4. Canary the artifact with counters for startup failure, guest crash/signal, ENOSYS, OOM, JIT fallback/mismatch, subprocess failure, and latency.
5. Practice rollback to the prior vendored artifact and verify state compatibility.

Exit criteria: G0–G9 green, named sign-offs complete, canary and rollback drills successful.

Primary roles: release owner, security reviewer, product owner, SRE/operability owner.

### Post-release investments

- Replace eager fork copying with copy-on-write or a workload-appropriate process model after correctness and resource accounting are stable.
- Improve the tier-1 representation or add a tier-2 only when production profiles show the call-threaded JIT is the dominant bottleneck.
- Generate ABI bindings and capability documentation from a single schema.
- Upstream separable fixes to Blink where practical, keeping OWC-specific host semantics localized.

## The first ten concrete next actions

1. Freeze feature merges into `owc-wasm` until the process-isolation suite is green.
2. Save the current `e981e14`-equivalent work and port `5002544`'s per-System process state onto current `HEAD`.
3. Add the cwd, exe, and vfork pipe fixtures to the current branch and make failures visible in one command.
4. Decide and document the multi-process `chdir_notify` contract, including pid identity.
5. Fix vfork/pipe fd handoff and add stdout/stderr/CLOEXEC variants.
6. Build the process-global ownership table and address synthetic-fd and futex keying next.
7. Add a minimal checked-in OWC host contract runner and import/export snapshot.
8. Add `owc-check` CI with JIT off/on/strict and a pinned toolchain.
9. Define must-have workload and performance budgets with the consuming OWC product owner.
10. Only after gates 1–8 are green, cut an RC artifact and begin browser/security/soak qualification.

## Final release recommendation

Do not cut the next major release from the current tree. The shortest safe path is not more feature coverage; it is to converge on one process-state model, make the known failures mandatory tests, version the host ABI, and establish a hermetic OWC promotion gate. Once that foundation is green, the existing capability work is substantial enough to justify an RC qualification cycle rather than another broad rewrite.
