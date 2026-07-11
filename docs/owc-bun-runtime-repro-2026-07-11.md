# OWC Bun runtime crash investigation (2026-07-11)

## Scope and identity

This investigates the local OWC fixture used by the existing interactive
test, not an unverified substitute:

- fixture: `/Users/aaron/git/owc/src/tests/fixtures/elf/bun2.bin`
- SHA-256: `500e6edbf321ddf490adcc55a6a01639993a07924616ab67492e1256c15557e2`
- ELF: x86-64, musl dynamic interpreter `/lib/ld-musl-x86_64.so.1`
- observed `--version`: `1.3.14`
- production artifact: OWC `vendor/blink/blink.wasm`, SHA-256
  `74c4e4af94f5e1ca142d71e0da4daef586f910028e9aec8bc503be685a43737d`

The user-reported Claude standalone identifies itself as Bun 1.4.0
(`63bb0ca0d`). That ELF was not available locally. It must be captured by
SHA-256 and tested separately; this fixture cannot prove a 1.4.0-specific
failure.

## Proven bare-harness failure

The bare command in the existing notes passed the fixture under its filename
`bun2.bin`. Blink previously used the suffix to select its flat-image loader
before inspecting ELF magic. It therefore mapped the ELF header as raw x86 at
`0x400000`. The first decoded bytes reached `rip=0x400047` and faulted at
zero, which is header/program-header data rather than Bun or JSC code.

This is distinct from the reported sign-extended JSC fault
`0xffffffffe0e09a6e`: it cannot be evidence for page-pool aliasing,
direct-map pointer width, or JSC cage corruption.

`blink/loader.c` now selects the flat loader only when the file both has the
`.bin` suffix **and does not contain ELF magic**. ELF content is authoritative
over a convenience fixture suffix.

## Discriminating controls

The fixture is dynamically linked. A valid harness root was provisioned with
the fixture's musl loader plus `libstdc++.so.6` and `libgcc_s.so.1`, then the
guest was executed as `/bun2` (an extension-free control) and, after the
fix, as `/bun2.bin`.

The production vendored artifact, with the extension-free control, passed
`bun --version` in every cell:

| Guest JIT | `OWC_DIRECT_MAP` | exit | stdout |
| --- | --- | ---: | --- |
| on | default/on | 0 | `1.3.14` |
| off | default/on | 0 | `1.3.14` |
| on | 0 (paged) | 0 | `1.3.14` |
| off | 0 (paged) | 0 | `1.3.14` |

The locally rebuilt artifact containing the loader correction passed the same
four-cell matrix when invoked as `/bun2.bin`. This rules out Blink's guest
translation JIT and direct-mapped page pool as causes of the fixture's bare
Node-harness exit 139. It does not establish behavior for the unavailable
Bun 1.4.0/Claude ELF.

## Reproduction protocol

The harness must not accidentally change the test condition while making the
dynamic loader work:

1. Create an empty guest root with `/lib/ld-musl-x86_64.so.1`,
   `libstdc++.so.6`, and `libgcc_s.so.1` copied or linked from the same Bun
   distribution as the ELF. Record each SHA-256.
2. Invoke OWC's `scripts/blink-node-harness.mjs` with the host ELF as its
   input, `BLINK_NODE_HARNESS_SANDBOX_ROOT` set to that root, and
   `BLINK_NODE_HARNESS_GUEST_ELF_PATH=/bun2.bin`. The guest-path override is
   essential: it makes the loader see the `.bin` fixture name while the
   harness maps it to the real ELF bytes.
3. Run `--version` in the four cells formed by
   `BLINK_NODE_HARNESS_JIT=0|unset` and `OWC_DIRECT_MAP=0|unset`. Use the
   vendored ABI manifest for the production artifact. `OWC_BLINK_ABI=0` is
   only appropriate for a locally rebuilt development artifact whose imports
   intentionally differ from that manifest.

For a source build, the validated targets were `./configure && gmake -j4
o//blink/blink` and `./configure OWC_WASM && gmake -j4
o/owc-wasm/post/blink.wasm`. The former verifies the ordinary native target
still compiles; the latter is the artifact used by the OWC matrix.

## Address-shape and memory-layer audit

`0xffffffffe0e09a6e` is exactly the 64-bit sign extension of the 32-bit
pattern `0xe0e09a6e` (`3772815982`, or `3598.0 MiB`, interpreted unsigned).
That observation is a strong lead for the actual Bun 1.4.0 fault, but it is
not proof of which component formed the value.

It does constrain the direct-map hypothesis. OWC admits a direct mapping only
when the complete range is below `dm_ceil`; its default window is 384 MiB and
its configured maximum is 1536 MiB. Thus neither the signed high form nor the
low 32-bit form of this address can use the direct-map `dm_base + guest_va`
fast path. Such an access goes through the normal paged/PTE path. The host-page
registry stores a page index in the PTE and resolves it through
`g_hostpages.p`; it does not turn that index into a sign-extended guest
address. This deprioritizes a direct-map alias as the *direct* producer of
this particular address, but does not rule out an earlier corruption that
could have produced it.

The Bun 1.3.14 version run exercises process startup and JSC initialization,
but not necessarily the allocator/JIT-reservation pressure of an interactive
Claude session. Therefore the matrix is a discriminating control only, not a
substitute for the missing Bun 1.4.0 run.

## Required OWC follow-up (documentation only; no OWC worktree edits here)

1. Replace the bare-harness command in `vendor/blink/BUILD.md` with a
   hermetic rootfs setup: preserve the ELF's actual guest path, seed its
   interpreter and all `DT_NEEDED` libraries, and record their hashes.
2. Add a regression gate that executes an ELF deliberately named `*.bin` and
   asserts its ELF entry point is used. The current `bun2.bin` fixture is an
   appropriate local-only instance once its musl runtime is seeded.
3. Capture the exact Claude Linux-musl ELF that prints Bun 1.4.0, including
   SHA-256, guest pathname, loader, shared libraries, guest env, and its
   first fatal register/fault packet. Re-run the same four-cell matrix before
   attributing its `0xffffffffe0e09a6e` fault to page-pool aliasing or pointer
   sign extension.
4. If that exact artifact still faults in all cells, add a temporary,
   opt-in fatal-state diagnostic in `TerminateSignal()` before
   `OwcSchedExitGroup()`. It should emit, via the OWC stderr import rather
   than compiled-out `ERRF`, the signal/code, RIP, fault address, all GPRs,
   direct-map base/ceiling/generation, and the PTE/host-page slot for the
   fault page. Release OWC builds should leave it disabled by default.
