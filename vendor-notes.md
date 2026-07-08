# OWC wasm JIT vendor notes

## Tier-1 hotness gate

The OWC wasm tier-1 JIT now gates path creation before OJIT serialization.
`CreatePath()` calls `OwcJitShouldStartPath()` before `StartJit()`, so cold guest
RIPs stay on the interpreter and never allocate an OJIT buffer or call
`owc.jit_compile`.

Hotness is counted in Blink's OWC hook table, keyed by guest RIP. A block becomes
eligible when its count reaches `OWC_JIT_HOT_THRESHOLD_DEFAULT`, currently `50`.
`OWC_JIT_HOT_THRESHOLD=1` restores eager behavior. `OWC_JIT_HOT_THRESHOLD=0`,
`off`, `false`, `disabled`, `inf`, or `infinity` disables OWC JIT at Blink's gate;
`OWC_JIT_DISABLE=1` does the same. The threshold may also be set at build time with
`-DOWC_JIT_HOT_THRESHOLD_DEFAULT=<n>`.

The gate only decides when a path compiles. Interpreter fallback and
`OWC_JIT_VERIFY` still apply to every block that is compiled.

## Measurement

Artifact measured:

- `/Users/aaron/git/blink/o/owc-wasm/post/blink.wasm`
- The final vendorable SHA should be taken after the final commit and rebuild,
  because Blink embeds the git revision in the wasm version metadata.

Harness:

- `node /Users/aaron/git/owc/scripts/blink-node-harness.mjs`
- `BLINK_NODE_HARNESS_JIT_STATS=1` for compile counts
- `BLINK_NODE_HARNESS_JIT=0` for JIT-off timing

One-shot programs, 21 runs each, process-level wall time:

| Program | Mode | p50 wall ms | JIT blocks |
| --- | ---: | ---: | ---: |
| `hello` | eager, threshold 1 | 75.4 | 23 |
| `hello` | default, threshold 50 | 105.6 | 0 |
| `hello` | JIT off | 121.7 | 0 |
| `exit42` | eager, threshold 1 | 89.6 | 22 |
| `exit42` | default, threshold 50 | 77.2 | 0 |
| `exit42` | JIT off | 86.7 | 0 |

Loop-heavy program, 3 runs each, process-level wall time:

| Program | Mode | p50 wall ms | JIT blocks |
| --- | ---: | ---: | ---: |
| `test/owc-jit-hotloop.c` | eager, threshold 1 | 2563.4 | 72 |
| `test/owc-jit-hotloop.c` | default, threshold 50 | 2484.1 | 1 |
| `test/owc-jit-hotloop.c` | JIT off | 2763.9 | 0 |

The recommended default is `50`: short-lived binaries compile zero blocks and match
JIT-off timing, while a hot loop still tiers up and runs at least as fast as eager.

## Verification

The final wasm imports only the `owc` namespace, exports
`__indirect_function_table`, and the table is growable:
`elem=112 min=828 max=none`.

The final artifact passed the OWC node harness for:

- all seven ELF fixtures in `/Users/aaron/git/owc/src/tests/fixtures/elf/`
- BusyBox static: `busybox true`
- static Go hello: `go-hello-ok`
- `@esbuild/linux-x64` binary: `--version` -> `0.28.1`
