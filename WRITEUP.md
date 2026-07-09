# Ruby RubyGems heap corruption — diagnosis and fix

Branch: `owc-ruby` (based on `owc-wasm` @ d598f67)

## 1. Repro

Smallest trigger found: **any Ruby invocation that loads RubyGems**, i.e. plain
`ruby -e '...'` without `--disable=gems`. `gem --version` and `gem list` also
trigger it (as expected, since `gem` is a Ruby script that itself requires
rubygems). `ruby --disable=gems -e '...'` never crashes, and is a clean control.

```
$ node scripts/blink-node-harness.mjs o/owc-wasm/post/blink.wasm <rootfs>/usr/bin/ruby -e 'puts 1'
/usr/lib/ruby/3.4.0/rubygems.rb:1365: [BUG] Illegal instruction at 0x0000000087046cd0
ruby 3.4.9 (2026-03-11 revision 76cca827ab) +PRISM [x86_64-linux-musl]

-- Control frame information -----------------------------------------------
c:0006 p:---- s:0028 e:000027 CFUNC  :autoload
c:0005 p:0760 s:0022 E:0020c0 CLASS  /usr/lib/ruby/3.4.0/rubygems.rb:1365
c:0004 p:0051 s:0019 e:000018 TOP    /usr/lib/ruby/3.4.0/rubygems.rb:116 [FINISH]
...
-- Machine register context ------------------------------------------------
 RIP: 0x0000000087046cd0 RBP: 0x00004fffffffdcd0 RSP: 0x00004fffffffdc88
 RAX: 0x0000000088007e50 RBX: 0x0000000081c90d90 RCX: 0x0000000088007000
 RDX: 0x0000000000000012 RDI: 0xad8bccb33859b06e RSI: 0x000000000000005a
 ...
```

Setup used for repro (Alpine v3.24 x86_64 packages extracted directly, not
via docker — no docker on this host):
`musl-1.2.6-r2`, `libgcc-15.2.0-r5`, `libucontext-1.5.1-r0`, `libcrypto3`,
`zlib`, `gdbm`, `libffi`, `gmp`, `yaml`, `ca-certificates-bundle`,
`ruby-3.4.9-r0`, `ruby-libs-3.4.9-r0`. Rootfs assembled under
`.agent-scratch/rootfs/` (gitignored, not committed).

**Deterministic**: identical crash address (`0x87046cd0`) on every run, and
identical whether `BLINK_NODE_HARNESS_NO_JIT=1` is set or not — ruling out a
JIT vs. interpreter divergence (hypothesis (d) in the task brief). No
elevated instruction-decode failure and no `mremap()` calls appear anywhere
in the trace, ruling out the "unsupported mremap growth" hypothesis (c) —
`grep -c mremap` on a full syscall trace of the crashing run is 0.

## 2. Root cause

**`SysBrk()` in `blink/syscall.c` grows the process break unconditionally,
even when the target address range is already occupied by another mapping.**
Real Linux's `brk()` refuses to grow the break past an existing VMA (it just
returns the old, unchanged break). musl's `mallocng` allocator relies on this
kernel behavior: right after the initial `brk(0)` probe, it does

```
mmap(current_brk, PAGE_SIZE, PROT_NONE, MAP_FIXED|MAP_ANONYMOUS, -1, 0)
```

— a **guard page** placed immediately at the current break, specifically so
that any later `brk()` growth attempt (e.g. from musl's *other*, much older
bump/`sbrk`-based bootstrap allocator used only very early during dynamic
linking, before `mallocng` initializes) is guaranteed to fail. This lets
`mallocng` assume total, exclusive ownership of the address range beyond the
guard page for its own `mmap()`-based arenas.

Blink's `SysBrk()` never checks this. It calls `ReserveVirtual()`
unconditionally, and `ReserveVirtual()` — by design, for its other callers
like `mmap(MAP_FIXED)` — always **silently removes whatever mapping already
existed** in the target range and replaces it (see the `// remove existing
mapping` comment in `blink/memorymalloc.c`). So when musl's bootstrap
allocator later calls `brk()` to grow past the guard page, blink happily
grows straight through it, clobbering the `PROT_NONE` guard mapping. The
guard page silently becomes ordinary read/write "heap" memory.

Trace evidence (confirms the exact sequence, `blink/syscall.c` instrumented
temporarily with the `OWC_RUBY_DEBUG_DECODE` diagnostics described in §3):

```
mmap virt=0x88005000 size=0x1000 prot=0     flags=0x32(MAP_FIXED|ANON) fd=-1 -> 0x88005000   # mallocng's guard page
brk(0)          -> 0x88005000
brk(0x88007000) -> 0x88007000   # <-- grows straight through/past the guard page; real Linux would refuse this
...
mmap virt=0 size=0x18000000 prot=0x3 flags=0x22(ANON) fd=-1 off=0 -> 0x88007000   # mallocng's big arena reservation
```

Once address-space bookkeeping is corrupted this way, `mallocng`'s internal
consistency check trips. Disassembling `ld-musl-x86_64.so.1` at file offset
`0x46cd0` (which matches the crash RIP once you subtract the interpreter's
load base — `blink/loader.c:466-469` places `ld-musl` exactly **16 MiB below**
the main image's ASLR base, landing it right around `0x87000000`, consistent
with the observed crash address `0x87046cd0`) shows this is squarely inside
musl's inlined heap-corruption assertion cascade (`get_meta()` / group
validation used by `free()`/`realloc()`):

```
   46cba: 48 89 c1                 movq   %rax, %rcx
   46cbd: 48 8b 3d fc dd 05 00     movq   0x5ddfc(%rip), %rdi   # ctx.secret (random per-process guard cookie)
   46cc4: 48 81 e1 00 f0 ff ff     andq   $-0x1000, %rcx        # round pointer down to its owning "meta area" page
   46ccb: 48 39 39                 cmpq   %rdi, (%rcx)          # meta_area->check == ctx.secret ?
   46cce: 74 01                    je     0x46cd1
   46cd0: f4                       hlt                          # <-- a_crash(): CRASH RIP
```

`RAX=0x88007e50`, `RCX=0x88007000` in the crash dump match this exactly
(`0x88007e50 & ~0xfff == 0x88007000`), and `0x88007000` is precisely the
address the corrupted-through-brk() guard page / big anonymous arena mmap
above resolved to. `RDI` (`0xad8bccb33859b06e`, different every run) is
`ctx.secret`, mallocng's random per-process heap-corruption guard cookie —
not a hash of program data, which is why it looked "random" in earlier notes.
`mallocng` correctly detects that its bookkeeping got stomped on and calls
its own `a_crash()` (`hlt`), which blink converts to a real `SIGILL` delivered
to the guest — Ruby's own crash handler then prints the `[BUG] Illegal
instruction` report.

This also explains why the earlier "MADV_DONTNEED zeroing" fix attempt (see
project memory) didn't help: the corruption isn't from missing/incorrect
zeroing of a freed page, it's from **`brk()` overlapping address space that
mallocng had already deliberately reserved via `mmap()`** — no madvise call
is even reached in this repro (`grep -c madvise` on the full trace is 0,
matching the earlier "0 madvise calls" observation).

Why only RubyGems triggers it: `--disable=gems` avoids ever exercising the
particular allocation pattern in musl's dynamic linker (`ld-musl`) bootstrap
path that calls the legacy `brk()`-based allocator enough times to grow the
break past the guard page before `mallocng`'s own arena gets created. Loading
RubyGems pulls in enough additional dynamic-linker bookkeeping (deeper
autoload/symbol tables, more `Module#autoload` calls) to hit that path.

## 3. Fix

`blink/syscall.c`, `SysBrk()`: before growing the break, check
`IsFullyUnmapped(m->system, oldbrk, size)`. If the target range is already
occupied by another mapping, refuse the growth and return the **unchanged**
break — exactly matching real Linux kernel semantics, instead of silently
clobbering whatever mapping was there.

```c
if (!IsFullyUnmapped(m->system, oldbrk, size)) {
  MEM_LOGF("brk(%#" PRIx64 ") blocked: [%" PRIx64 ",%" PRIx64
           ") is already mapped", addr, oldbrk, addr);
  goto BrkDone;
}
```

Also added (kept, gated behind `#ifdef OWC_RUBY_DEBUG_DECODE`, zero cost when
undefined — not defined by default, not wired into any build mode):
- `blink/instruction.c`: dump raw bytes on instruction decode failure.
- `blink/throw.c`: dump `HaltMachine()` trap code / `OpUd` / `OpHlt` context
  (this is what let us tell a genuine `hlt` (mallocng's `a_crash()`) apart
  from an actual unsupported-instruction decode failure).
- `blink/syscall.c`: trace `mmap`/`mprotect`/`madvise`/`mremap`/`brk` calls
  and their results. This is what let us correlate the crash RIP with the
  guard-page / arena-mmap sequence above.

These diagnostics were essential to pinning the root cause down (there was no
other way to see mmap/brk address-space layout from the JS harness, which
only traces VFS-level syscalls) and are cheap enough to leave in for the next
person debugging a similar issue; enable with
`CPPFLAGS += -DOWC_RUBY_DEBUG_DECODE` at configure/build time.

### Verification

Clean rebuild (`OWC_RUBY_DEBUG_DECODE` **not** defined, i.e. the diagnostics
compiled out — this is the normal build):

```
$ ruby -e 'puts "rubygems ok: #{Gem::VERSION}"'   # was: [BUG] Illegal instruction
rubygems ok: 3.6.9
$ ruby --disable=gems -e 'puts 1'                  # control, still works
1
$ gem --version
3.6.9
```

Ran the RubyGems-enabled case three times in a row (`ruby -e 'puts
"ok #{RUBY_VERSION}"'`) to confirm no flakiness — all three succeed. This is
the JS-harness gate only, per task instructions this is not the acceptance
gate.

### Scope check

Only files touched: `blink/instruction.c`, `blink/syscall.c`, `blink/throw.c`
in this worktree (`/Users/aaron/git/blink-ruby`, branch `owc-ruby`). Nothing
in `/Users/aaron/git/owc` (including `vendor/blink/blink.wasm`) was modified.
Rootfs/downloads live under `.agent-scratch/` (gitignored, not committed).
