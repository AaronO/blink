#ifndef BLINK_OWCJIT_H_
#define BLINK_OWCJIT_H_
#include <stdbool.h>
#include <stdint.h>

#include "blink/types.h"

#define OWC_JIT_MAGIC          0x4F4A4954u
#define OWC_JIT_VERSION_LEGACY 0
#define OWC_JIT_VERSION        1
// Tier-2 loop-region descriptor. Old hosts reject unknown versions with
// -EINVAL; FinishJit then re-marks the head `region = rejected` and the next
// entry rebuilds a plain v1 tier-1 block (never blacklist a region failure).
#define OWC_JIT_VERSION_REGION 2
// Memory-ops descriptor (guarded-TLB stores): the layout record grows to 17
// words (appends writeaddr/writesize offsets after the v2 words) and admits
// everything v2 admits plus kind-22 store records. A pre-v3 host returns
// -EINVAL; FinishJit then latches g_owc_host_rejects_mem process-wide and
// deletes the hook WITHOUT blacklisting, so heat rebuilds the identical path
// minus store-class records (kept as generic calls) as plain v1/v2.
#define OWC_JIT_VERSION_MEM 3
// Direct-map descriptor (direct-mapped guest memory plan, Phase 2): the
// layout record grows to 20 words — dm_base/dm_flags Machine offsets plus
// the dm_ceil window VALUE appended after the v3 words (12..16 are always
// populated in the 20-word form, region/store or not). Emitted ONLY when
// the path's System runs direct-mapped (m->system->dm_base != 0), so
// paged-mode descriptors stay byte-identical to today's. The host swaps the
// guarded-access TLB guard body for the window/bitmap form; record kinds
// and semantics are unchanged. A pre-v4 host returns -EINVAL; FinishJit
// then latches g_owc_host_rejects_dm process-wide and deletes the hook
// WITHOUT blacklisting, so heat rebuilds the identical records as v3/v2/v1
// (TLB guards keep working against direct-mode PTEs — Phase-1 encoding).
#define OWC_JIT_VERSION_DM 4
// Generation-based guard-hoisting descriptor (region JIT only): the layout
// record grows to 21 words — dm_generation Machine offset appended after
// the v4 words (word 20). Emitted ONLY for region paths on a direct-mapped
// System (jb->owc_region && jb->owc_dm); tier-1 (non-region) direct-mode
// blocks keep emitting the plain v4 form — hoisting a per-access guard only
// pays off across loop iterations. A pre-v5 host returns -EINVAL; FinishJit
// latches g_owc_host_rejects_gen process-wide and deletes the hook WITHOUT
// blacklisting, so heat rebuilds the identical region as v4 (per-access
// window/bitmap guards, no hoisting — still correct, just not hoisted).
#define OWC_JIT_VERSION_GEN 5
#define OWC_JIT_VERSION_DEOPT 6
#define OWC_JIT_LAYOUT_WORDS   12
// v2 layout appends flags/attention/region-budget offsets (words 12..14).
#define OWC_JIT_REGION_LAYOUT_WORDS 15
// v3 layout appends writeaddr/writesize offsets (words 15..16) after the v2
// words (12..14 are always populated in the 17-word form, region or not).
#define OWC_JIT_MEM_LAYOUT_WORDS 17
// v4 layout appends dm_base/dm_flags offsets + the dm_ceil value (17..19).
#define OWC_JIT_DM_LAYOUT_WORDS 20
// v5 layout appends the dm_generation Machine offset (word 20).
#define OWC_JIT_GEN_LAYOUT_WORDS 21
#define OWC_JIT_DEOPT_LAYOUT_WORDS 22
#define OWC_JIT_TERMINAL_JCC_LAYOUT_MARKER (1ull << 63)

#ifndef OWC_JIT_HOT_THRESHOLD_DEFAULT
#define OWC_JIT_HOT_THRESHOLD_DEFAULT 500
#endif

// Back-edge executions of an installed tier-1 self-loop block before the head
// is promoted to a region rebuild (OWC_JIT_REGION_THRESHOLD; 0/off disables
// tier-2 entirely).
#ifndef OWC_JIT_REGION_THRESHOLD_DEFAULT
#define OWC_JIT_REGION_THRESHOLD_DEFAULT 50
#endif

// Default per-entry loop iteration budget the generated region loads from
// m->owc_region_budget (OWC_JIT_REGION_BUDGET). Bounds the time between
// Actor round-trips when attention is never raised (scheduling fairness);
// signal latency itself is bounded by the per-back-edge attention poll.
#ifndef OWC_JIT_REGION_BUDGET_DEFAULT
#define OWC_JIT_REGION_BUDGET_DEFAULT 4096
#endif

// Stage-3 trace caps (OWC_JIT_TRACE_MAX_EXITS; 0 disables side exits, so
// regions stay single-block stage-1/2 shapes). The record cap bounds trace
// explosion when capture spins through a nested inner loop.
#ifndef OWC_JIT_TRACE_MAX_EXITS_DEFAULT
#define OWC_JIT_TRACE_MAX_EXITS_DEFAULT 8
#endif
#ifndef OWC_JIT_TRACE_MAX_RECORDS
#define OWC_JIT_TRACE_MAX_RECORDS 256
#endif

// OwcJitHook.region lifecycle (u8).
#define OWC_JIT_REGION_NONE      0
#define OWC_JIT_REGION_WANTED    1  // tier-1 func deleted; rebuild as region
#define OWC_JIT_REGION_INSTALLED 2  // compiled v2 region hook is live
#define OWC_JIT_REGION_REJECTED  3  // host/verify rejected; stay plain tier-1

#ifndef OWC_JIT_VERIFY
#define OWC_JIT_VERIFY 1
#endif

struct JitBlock;
struct Jit;
struct Machine;

enum OwcJitSig {
  kOwcJitSigM = 0,
  kOwcJitSigM1 = 1,
  kOwcJitSigM2 = 2,
  kOwcJitSigM3 = 3,
  // Version-1 records retain the original M3 helper and operands as the slow
  // path. Layout carries OWC_JIT_LAYOUT_WORDS little-endian u32 values.
  kOwcJitSigMovLoad = 4,
  kOwcJitSigLayout = 5,
};

// Optional record semantics carried in the formerly-reserved pad byte. Hosts
// that only understand v0 calls ignore this byte and keep dispatching `fn`, so
// every specialized record retains a correctness-preserving fallback.
enum OwcJitKind {
  kOwcJitKindCall = 0,
  kOwcJitKindAdvanceIp = 1,
  kOwcJitKindAddIp = 2,
  kOwcJitKindSkewIp = 3,
  kOwcJitKindEndOp = 4,
  kOwcJitKindMovReg = 5,
  kOwcJitKindTerminalJcc = 6,
  // Flag-dead register ALU (add/or/and/sub/xor, r32/r64 register or
  // immediate operand). args[0] is a control word:
  //   bits[31:0]  offsetof(struct Machine, weg)   (host validates == 24)
  //   bits[35:32] dst register index
  //   bits[39:36] src register index, or 0xF for the immediate form
  //   bits[42:40] ALU selector (kJustAlu index: 0 add, 1 or, 4 and,
  //               5 sub, 6 xor)
  //   bit[43]     wide (r64) — else r32 with zero-extended writeback
  //   bit[44]     immediate form (then args[1] carries the operand)
  // args[1] = immediate operand (0 for the register form); args[2] = 0.
  // Only recorded when GetNeededFlags() proves every status flag this op
  // clobbers is dead, so neither the helper nor the lowering writes flags.
  kOwcJitKindAluReg = 7,
  // Flag-dead register shift/rotate (rol/ror/shl/shr/sar, r32/r64, count
  // from an immediate or CL). args[0] control word:
  //   bits[31:0]  offsetof(struct Machine, weg)   (host validates == 24)
  //   bits[35:32] dst register index
  //   bits[42:40] selector: 0 rotl, 1 rotr, 2 shl, 3 shr (logical),
  //               4 sar (arithmetic)
  //   bit[43]     wide (r64) — else r32 with zero-extended writeback
  //   bit[44]     count comes from CL (weg[1] low byte) — else args[1]
  // args[1] = immediate count already masked to 5/6 bits (0 for CL form);
  // args[2] = 0. x86 masks shift counts to the operand-size bit width, the
  // same mod-32/mod-64 rule wasm shift/rotate operators apply natively.
  // Emitted only when the clobbered flags are proved dead (note rcl/rcr are
  // excluded — they read CF — and a masked count of zero is still correct:
  // the destination is rewritten with its unchanged value).
  kOwcJitKindShiftReg = 8,
  // mov r32/r64, imm (0xB8 row and reg-direct 0xC7/0). args[0] control word:
  //   bits[31:0]  offsetof(struct Machine, weg)   (host validates == 24)
  //   bits[35:32] dst register index
  //   bit[43]     wide (r64) — else r32 with zero-extended writeback
  // args[1] = the value to store, already truncated/sign-extended by the
  // producer (r32: (u32)imm; r64 0xC7/0: (i64)(i32)imm; r64 0xB8: imm64).
  // No flags are involved, so no liveness gate is needed.
  kOwcJitKindMovImm = 9,
  // Flag-dead imul (0x1AF reg,rm and 0x69/0x6B reg,rm,imm — reg-direct
  // only). args[0] control word matches kind 7 exactly (dst, src, wide,
  // bit[44] immediate form with args[1] = imm); the selector bits[42:40]
  // are 0. dst = low bits of (signed) src1*src2 — identical to unsigned
  // multiply, so hosts lower to i64.mul/i32.mul. AluImul writes only CF/OF
  // (both set to the same overflow bit), so the record is emitted only when
  // GetNeededFlags() proves CF|OF dead.
  kOwcJitKindImulReg = 10,
  // cmovcc r32/r64, r (reg-direct only, parity conditions excluded —
  // blink's PF is a lazy parity byte, not a plain flags bit). args[0]:
  //   bits[31:0]  offsetof(struct Machine, weg)   (host validates == 24)
  //   bits[35:32] dst register index
  //   bits[39:36] src register index
  //   bits[43:40] condition code nibble (Jcc/cmovcc encoding; never A/B)
  //   bit[44]     wide (r64)
  // args[1] = offsetof(struct Machine, flags). Reads m->flags, writes no
  // flags. NOTE r32 cmov writes (zero-extends) the destination even when
  // the condition is false, exactly like WriteRegister().
  kOwcJitKindCmovReg = 11,
  // xmm register-register vector/scalar op (SSE/SSE2, no EFLAGS, no MXCSR
  // sensitivity — blink's own helpers use plain C IEEE arithmetic, so wasm
  // SIMD/scalar float ops are bit-identical). args[0] control word:
  //   bits[31:0]  offsetof(struct Machine, xmm)  (host validates == 160)
  //   bits[35:32] dst xmm index
  //   bits[39:36] src xmm index (== dst legal, e.g. pxor x,x)
  //   bits[47:40] opsel: 0 mov128; 1 pand, 2 por, 3 pxor, 4 pandn;
  //               5-8 padd b/w/d/q; 9-12 psub b/w/d/q; 13-15 pcmpeq b/w/d;
  //               16-18 pcmpgt b/w/d; 19-26 add/sub/mul/div ps|pd;
  //               27-30 add/sub/mul/div sd (lane 0 f64, upper preserved);
  //               31-34 add/sub/mul/div ss (lane 0 f32, upper preserved)
  //   bits[63:48] must be 0
  // args[1] = args[2] = 0. VEX-encoded and memory forms never lower.
  kOwcJitKindXmmReg = 12,
  // Block-chaining exit descriptor. Appended by FinishPath as the LAST
  // record (kind 14, when present, directly follows kind 13). The carried
  // helper is an address-taken no-op, so old hosts execute nothing extra;
  // new hosts with wasm tail calls emit a chained epilogue instead:
  //   if (m->attention) return;               // side-exit to Actor
  //   return_call_indirect(table[*cell]);     // tail-call the successor
  // Exit cells live in guest linear memory (blink callocs them, the hook
  // owns them); the HOST initializes every cell to its return-trampoline
  // slot at jit_compile time and only patches in a successor slot after
  // BOTH endpoints reported owc.jit_chain_ready (hook installed AND the
  // first-run differential verify cleared or never armed). jit_free MUST
  // repoint dependent cells back to the trampoline before returning.
  //   kind 13 (sig M3): args[0] = block start virt;
  //     args[1] = offsetof(struct Machine, attention) << 32 | cell_base;
  //     args[2] = fall-through successor virt (0 = none).
  //   kind 14 (sig M1): args[0] = taken-branch successor virt, for blocks
  //     ending in an absorbed terminal JE/JNE. Cell layout: cell_base[0] =
  //     fall-through, cell_base[1] = taken (u32 table-slot indices).
  // OWC_JIT_CHAIN=0 in the guest env suppresses these records entirely.
  kOwcJitKindChain = 13,
  kOwcJitKindChainTaken = 14,
  // Tier-2 region loop-back edge (sig M3, MUST be the final record of a v2
  // descriptor). The whole record stream before it is one loop iteration;
  // the host wraps it in a wasm loop whose back edge re-enters the head
  // when the condition holds, the attention byte is clear, and the
  // per-entry budget (m->owc_region_budget) has not run out. Payload
  // mirrors kind 6 with a condition-code nibble instead of the ZF mask:
  //   args[0] = MARKER | offsetof(Machine, ip) | offsetof(Machine, flags)<<32
  //   args[1] = offsetof(Machine, attention) | (u64)cc << 32
  //             (cc = Jcc low nibble; parity ccs A/B never emitted)
  //   args[2] = (u32)(i32)disp | (u64)oplen << 32
  // taken target == the block head by construction (disp = head - next).
  // The carried helper performs ONE conditional-branch transition, so the
  // record stays individually executable by hosts that lower v2 headers but
  // punt on the loop construct.
  kOwcJitKindLoopBack = 15,
  // Stage-2 lazy flags: register/immediate cmp (kind 16) and test (kind 17)
  // recorded on REGION paths only, UNCONDITIONALLY of flag liveness (tier-1
  // paths keep the generic OpAluCmp/OpAluTest handlers and their FuseBranch
  // hooks). Control word shaped exactly like kind 7 with selector bits
  // [42:40] zero:
  //   bits[31:0]  offsetof(struct Machine, weg)   (host validates == 24)
  //   bits[35:32] x-operand register index
  //   bits[39:36] y-operand register index, or 0xF for the immediate form
  //   bit[43]     wide (r64) — else r32 (16-bit and byte forms never lower)
  //   bit[44]     immediate form (then args[1] carries the operand)
  // args[1] = raw uimm0 (0 for the register form).
  // args[2] = wasm table index of OwcJitMaterializeFlags (low 32 bits), so
  //   a lazy host can materialize architectural EFLAGS from the operand
  //   values it captured at the record's position (cold path only).
  // The carried fn (OwcJitCmpRegLayout/OwcJitTestRegLayout) computes FULL
  // architectural flags through the interpreter's own kAlu[ALU_SUB]/
  // kAlu[ALU_AND] entries (CF/ZF/SF/OF/AF and the lazy parity byte are
  // bit-identical), so old hosts and straight-line lowering stay exact.
  // Inside a compiled region the host instead tracks the operands
  // symbolically: the kind-15 back edge compiles to a direct wasm compare
  // and m->flags is only written at side exits and before C escapes.
  kOwcJitKindCmpReg = 16,
  kOwcJitKindTestReg = 17,
  // Stage-2 lazy flags, flag-LIVE register ALU (add/or/and/sub/xor r32/r64,
  // register or immediate source) — REGION paths only, recorded exactly when
  // the dead-flag gate FAILS (flag-dead forms keep lowering as kind 7).
  // Control word identical to kind 7 (selector bits[42:40] = kJustAlu index:
  // 0 add, 1 or, 4 and, 5 sub, 6 xor); args[1] = raw uimm0; args[2] = wasm
  // table index of OwcJitMaterializeFlags. The carried fn
  // (OwcJitAluFlagsLayout) writes the result AND full architectural flags
  // through the interpreter's own kAlu entry, so old hosts and straight-line
  // lowering stay exact; region hosts compute the result inline, track the
  // operands symbolically, and materialize flags only at exits/C escapes.
  // adc/sbb (read CF) and inc/dec (preserve CF) are never recorded.
  kOwcJitKindAluFlags = 18,
  // lea r32/r64 with a register-relative effective address (long mode,
  // 64-bit address size, non-RIP-relative — RIP-relative folds to kind 9
  // with the value baked at record time). Flag-free, so no liveness gate;
  // recorded on tier-1 AND region paths. args[0] control word:
  //   bits[31:0]  offsetof(struct Machine, weg)   (host validates == 24)
  //   bits[35:32] dst register index
  //   bits[39:36] base register index (meaningful iff bit[47])
  //   bits[43:40] index register index, or 4 for none (RSP can never be
  //               an index architecturally, so 4 is a safe sentinel; r12
  //               encodes as 12)
  //   bits[45:44] scale (index << scale)
  //   bit[46]     wide (r64) — else r32 with zero-extended writeback
  //   bit[47]     base present (r15 == 0xF is a valid base, so absence
  //               needs its own bit)
  // args[1] = displacement (sign-extended i64); args[2] = 0.
  //   dst = (base?:0) + ((index?:0) << scale) + disp, truncated per width.
  kOwcJitKindLeaReg = 19,
  // Stage-3 multi-block loop traces: side-exit conditional branch. Recorded
  // on REGION paths only, for a non-parity Jcc that does NOT close the loop
  // (taken target != the path head, both successors proved on the head's
  // page). The trace continues along the direction the interpreter actually
  // executed while capturing (the interpreter run is the trace oracle);
  // this record marks the point where a future run may leave the trace.
  // Payload mirrors kind 15, plus the observed direction in args[2] bit 40:
  //   args[0] = MARKER | offsetof(Machine, ip) | offsetof(Machine, flags)<<32
  //   args[1] = offsetof(Machine, attention) | (u64)cc << 32
  //   args[2] = (u32)(i32)disp | (u64)oplen << 32 | (u64)taken << 40
  //             (taken = the branch was TAKEN during capture, i.e. the
  //              on-trace direction is `next + disp`; else fall-through)
  // Region hosts evaluate cc (symbolic lazy-flag operands when live, else
  // m->flags) and, when the run goes OFF-trace, materialize lazy flags,
  // spill dirty cached GPRs, store the exact exit ip, and return to the
  // Actor; the on-trace direction falls through with no state flush. A v2
  // descriptor containing kind-20 records MUST close with a kind-15
  // loop-back — straight-line execution of an interior side exit would run
  // the on-trace records regardless of the branch direction, so blink
  // ABANDONS (never completes) a side-exit trace that cannot close, and
  // hosts reject kind 20 outside a loop region with -EINVAL. The carried
  // helper performs the single branch transition (identical to kind 15's),
  // keeping the record individually executable as a fallback of last
  // resort; conforming hosts never call it.
  kOwcJitKindSideExitJcc = 20,
  // BSF/BSR/TZCNT (and blink's rep-bsr "lzcnt") — reg-direct r32/r64 forms
  // (16-bit and memory forms never lower). Semantics mirror machine.c
  // EXACTLY, including two blink-specific quirks hosts must reproduce:
  //   sel 0 (bsf) / sel 1 (bsr): ZF = (src == 0); dst = bit index, written
  //     ONLY when src is nonzero — a zero source preserves the destination
  //     bits INCLUDING the r32 upper half (BitscanPreserveOnZero: the
  //     conditional write skips WriteRegister entirely). CF/SF/OF/AF/PF
  //     are left untouched (blink writes only ZF).
  //   sel 2 (rep bsf = tzcnt): r = src ? bsf(src) : width; CF = (src==0),
  //     ZF = (r==0); dst is ALWAYS written (zero-extended for r32).
  //   sel 3 (rep bsr): blink computes r = src ? bsr(src) : width — NOT the
  //     architectural lzcnt (width-1-bsr)! Mirror blink, not the manual.
  //     Same CF/ZF/dst rules as sel 2.
  // args[0] control word:
  //   bits[31:0]  offsetof(struct Machine, weg)   (host validates == 24)
  //   bits[35:32] dst register index (ModRM reg)
  //   bits[39:36] src register index (ModRM rm)
  //   bits[41:40] op selector (above)
  //   bit[43]     wide (r64) — else r32
  // args[1] = offsetof(struct Machine, flags); args[2] = 0. The carried fn
  // (OwcJitBitscanLayout) executes the identical transition for old hosts.
  kOwcJitKindBitscan = 21,
  // Guarded TLB store: mov [mem],r32/r64 (0x089) and mov [mem],imm (0xC7,
  // reg-field 0), memory forms only, long-mode Eamode, no Sego/Osz/Lock, not
  // RIP-relative. Same record shape as the sig-4 guarded load: args carry
  // the raw (rde, disp, uimm0) and fn is the ORIGINAL opcode helper
  // (OpMovEvqpGvqp / OpMovImm), so any host that does not lower the kind
  // executes exact semantics as a generic call. The host fast path requires
  // the TLB entry to have V|U|RW|HOST|XD ALL SET — an XD-CLEAR (executable)
  // page always takes the helper, which owns the AddPageToSmcQueue /
  // attention protocol (memory.c:283); RW-fail raises the identical
  // SEGV_ACCERR through the helper; a page-straddling store fails the
  // same-page term and takes the helper's stash + CommitStash-at-EndOp
  // path. The fast arm reproduces the C path's writeaddr/writesize (v3
  // layout words 15/16) and reserving bookkeeping before the value store
  // (plain unaligned little-endian, 4 or 8 bytes; byte forms 0x088/0xC6
  // never lower). Value: 0x089 stores weg[RexrReg] (low 32 for r32); 0xC7
  // stores uimm0 verbatim (the decoder already sign-extended the r64 form).
  // Requires the v3 (17-word) layout, hence the version bump + latch.
  kOwcJitKindMovStore = 22,
  // Guarded extending load: movzx/movsx/movslq (0x1B6/0x1B7/0x1BE/0x1BF/
  // 0x063) memory forms, same gates and guard as the sig-4 MOV load, final
  // load op is a byte/word/dword read extended per the opcode (+ the
  // WriteRegister width rule: r32 destinations zero-extend). args =
  // (rde, disp, uimm0), fn = the original helper, so old hosts execute the
  // record as an exact generic call. Read-side bookkeeping only — the
  // 12-word layout suffices and descriptors stay v1/v2 (the layout-bearing
  // shape is still latched on compile failure like kind 22, so hosts that
  // reject the descriptor never blacklist store/load-extended paths).
  kOwcJitKindMovExtLoad = 23,
  // push r64 (0x050-0x057) / pop r64 (0x058-0x05F), long mode, no Osz.
  // args = (rde, disp, uimm0) with fn = OpPushZvq/OpPopZvq, so old hosts
  // execute the record as an exact generic call; the register is decoded
  // from RexbSrm on the host. Lowering (mirrors stack.c PushN/PopN, which
  // use AccessRam WITHOUT SetWriteAddr/SetReadAddr or reserving — so the
  // fast arms carry NO bookkeeping): push computes a = rsp-8, performs a
  // kind-22-style guarded store of the ORIGINAL register value (push %rsp
  // stores the pre-decrement value) and only commits rsp = a after the
  // fast-path store retires — a faulted push takes the helper, which redoes
  // everything including the rsp update, exactly like the interpreter. pop
  // mirrors with a guarded load then rsp += 8; pop %rsp never lowers (its
  // destination write would clobber the incremented rsp). The store guard
  // requires RW|XD like kind 22 — strictly conservative: blink's own push
  // path checks only PAGE_U and performs no SMC enqueue, so every fast-arm
  // refusal lands in a helper with identical semantics. Same latch
  // discipline as kinds 22/23; 12-word layout suffices.
  kOwcJitKindPush = 24,
  kOwcJitKindPop = 25,
  // Tier-1 EAGER-FLAGS register/immediate cmp/test (r32/r64). Recorded on
  // STRAIGHT-LINE paths only (region paths keep the lazy kinds 16/17 for
  // cmp/test and leave grp3 test to kind 27): profiling showed busybox
  // executes ~10M cmp/test generic helper calls OUTSIDE regions — the
  // all-cc terminal absorption (kind-6 cc form) means the following Jcc is
  // usually absorbed, leaving the cmp itself as a standalone hot record.
  // The host computes FULL architectural EFLAGS inline in wasm — CF/ZF/SF/
  // OF/AF and blink's lazy parity byte (the result's low byte stored in
  // FLAGS_LP bits 24-31), byte-for-byte what kAlu[ALU_SUB]/kAlu[ALU_AND]
  // write — so no flag-liveness gate is needed (the record writes exactly
  // the interpreter's flag state; OWC_JIT_VERIFY's full-flags comparison is
  // the oracle). Covered forms (long mode, reg-direct, no Osz/Lock):
  //   cmp: 0x039, 0x03B, 0x03D (rax,imm), 0x081/0x083 reg-field 7
  //   test: 0x085, 0x0A9 (rax,imm), grp3 0x0F7 reg-field 0/1 (rm,imm)
  // Control word shaped exactly like kinds 16/17 with the kAlu selector in
  // bits[42:40] (ALU_SUB = cmp, ALU_AND = test) instead of zero:
  //   bits[31:0]  offsetof(struct Machine, weg)   (host validates == 24)
  //   bits[35:32] x-operand register index
  //   bits[39:36] y-operand register index, or 0xF for the immediate form
  //   bits[42:40] kAlu selector: 4 (ALU_AND, test) or 5 (ALU_SUB, cmp)
  //   bit[43]     wide (r64) — else r32 (16-bit and byte forms never lower)
  //   bit[44]     immediate form (then args[1] carries the operand)
  // args[1] = raw uimm0 (0 for the register form);
  // args[2] = offsetof(struct Machine, flags).
  // The carried fn (OwcJitCmpRegLayout/OwcJitTestRegLayout — shared with
  // kinds 16/17, which ignore args[2]) computes the identical full flags
  // through the interpreter's own kAlu entries, so old hosts stay exact.
  kOwcJitKindCmpTestEager = 26,
  // grp3-family byte/register lowering for the sub-ops profiling paid for:
  // byte test-imm (accumulator-special 0xA8 plus 0xF6 reg 0/1 — compute_mix
  // executes 1.2M of the latter, while phased SSE executes one A8 per loop
  // iteration), and r32/r64 NOT/NEG (0xF7 reg 2/3).
  // The r32/r64 test-imm form (0xF7 reg 0/1) lowers as kind 26; DIV/IDIV
  // and the widening MUL/IMUL forms stay generic (profiled cold: 82 div
  // calls in compute_mix, ~22K mul in busybox — not worth the #DE fast-path
  // plumbing). Recorded on tier-1 AND region paths (mix's byte tests live
  // inside its hot loop regions). Semantics mirror the interpreter exactly:
  //   test: full AluFlags via kAlu[ALU_AND] (flags only, no register write)
  //   not:  dst = ~dst, NO flag writes (kAlu[ALU_NOT] writes none)
  //   neg:  dst = -dst, full AluFlags via kAlu[ALU_NEG]
  //         (CF=AF=(x!=0), OF=(x==sign bit), ZF/SF/LP from the result)
  // Control word:
  //   bits[31:0]  offsetof(struct Machine, weg)   (host validates == 24)
  //   bits[39:32] operand locator: byte form → kByteReg[RexRexb(rde)], the
  //               byte offset within Machine.weg (handles high-byte AH..BH
  //               and REX forms uniformly); r32/r64 form → RexbRm nibble
  //   bits[43:40] sub-op: 0 test, 2 not, 3 neg (grp3 ModrmReg encoding)
  //   bits[45:44] width log2 - 0: 0 byte (test only), 2 r32, 3 r64
  //   bit[46]     immediate form (test; then args[1] carries the operand)
  // args[1] = raw uimm0 (test) or 0; args[2] = offsetof(Machine, flags).
  // The carried fn (OwcJitGrp3Layout) executes the identical transition
  // through the interpreter's own kAlu entries for old hosts.
  kOwcJitKindGrp3 = 27,
  // REP MOVS/STOS bulk lowering ("structural escape removal"): rep movsb/w/
  // d/q (0x0A4 fixed-byte, 0x0A5 variable-width) and rep stosb/w/d/q (0x0AA
  // fixed-byte, 0x0AB variable-width), long-mode Eamode, no segment
  // override. Unlike kinds 22-25 this is NOT a single fixed-width access:
  // args = (rde, disp, uimm0) exactly like a plain generic call (disp/uimm0
  // are unused by these opcodes but are passed through verbatim so the
  // record is a byte-identical fallback), and fn is the ORIGINAL opcode
  // helper (OpMovsb/OpMovs/OpStosb/OpStos) — any host that does not lower
  // the kind executes exact semantics as a generic call, count and all. The
  // host re-derives width (1 << RegLog2(rde)) and direction (movs vs stos,
  // Mopcode(rde) parity) from rde itself rather than carrying extra args.
  // At execution time (not record time) the host must additionally check:
  //   - RCX != 0 (else no-op; this is a normal empty-repeat, not a guard
  //     failure — the fast arm still owns RCX=0/register-unchanged)
  //   - DF (m->flags) clear — a set direction flag (backward copy) ALWAYS
  //     takes the helper for v1; only forward copies are lowered
  //   - the full destination span [rdi, rdi + rcx*width), and for MOVS the
  //     full source span [rsi, ...), lie in the direct-map WINDOW (v4
  //     layout only — a host without dmCeil never lowers this kind) with
  //     every touched page's bitmap byte carrying DM_W (stores) / DM_R
  //     (MOVS source) set — checked page-by-page, ALL of them, BEFORE any
  //     byte is mutated (all-or-nothing: a guard failure mid-span must look
  //     identical to a guard failure that never started, so the helper can
  //     redo the whole op from RCX's original value)
  //   - MOVS overlap: forward-elementwise rep movsb REPLICATES when
  //     dst > src and the ranges overlap (x86 architectural behavior used
  //     by real code for run-length fills), which differs from
  //     wasm memory.copy's memmove-correct (non-replicating) semantics.
  //     The host only takes the bulk path when dst <= src OR the ranges do
  //     not overlap at all; the dst > src overlapping case always takes the
  //     helper, which reproduces the interpreter's byte-at-a-time order
  //     exactly (RepMovsbEnhanced/StringOp).
  // The TLB-only (non-direct-map) host form is NOT implemented for v1: a
  // per-page TLB probe loop is architecturally possible but was not measured
  // to be worth the wasm body size for the non-direct-map artifact, which
  // most guests no longer run (docs/audits/blink-direct-mapped-memory-
  // plan-2026-07-11.md is the default path). TLB-only hosts execute this
  // kind as a plain generic call, byte-identical to a host that never
  // lowers it. RCX/RSI/RDI/flags: the fast arm advances RSI (MOVS only)
  // and RDI by exactly rcx*width (respecting DF, always +1 here since DF
  // is guard-required clear) and sets RCX = 0; EFLAGS are untouched (movs/
  // stos never write flags).
  kOwcJitKindRepString = 28,
  // Guarded flag-dead memory-source ADD: add r32/r64,[mem] (0x003), long
  // mode / 64-bit address size, no segment or operand-size override, lock,
  // or RIP-relative addressing. Emitted only after GetNeededFlags proves all
  // ADD status flags dead. args = raw (rde, disp, uimm0), and fn is the exact
  // OwcOpAluRegRmJust fallback selected today. The record carries the normal
  // read-side layout and participates in the existing memory-kind latch.
  kOwcJitKindAluMem = 29,
  // Unsigned 64-bit register-direct DIV (F7 /6, REX.W). The fast host arm
  // is intentionally restricted to the common non-overflowing dividend
  // shape RDX==0 and a nonzero divisor; every other runtime state calls the
  // exact layout helper, which retains x86 #DE behavior. args[0]:
  //   bits[31:0]  offsetof(struct Machine, weg) (host validates == 24)
  //   bits[35:32] divisor GPR index
  //   bits[63:36] zero
  // args[1] = args[2] = 0. The carried OwcJitDivqRegLayout helper executes
  // the complete 128/64 division, including divide-by-zero and quotient-
  // overflow faults, so hosts which do not lower kind 30 remain exact.
  kOwcJitKindDivqReg = 30,
  // Optional companion immediately following a kind-20 region side exit.
  // A chain-capable host may tail-call the already-compiled short side block
  // through this cell instead of returning through Actor. Old hosts execute
  // the carried no-op and preserve the original side-exit behavior.
  //   args[0] = off-trace successor guest PC
  //   args[1] = u32 chain-cell address in guest linear memory
  // Hosts must decrement/persist the cooperative region budget before the
  // tail-call and return to Actor at zero or while attention is pending.
  kOwcJitKindSideExitChain = 31,
};

// OwcJitMaterializeFlags opw encoding (args to the sig-M3 helper):
//   bit[0]     64-bit operands (else 32-bit)
//   bits[7:4]  kAlu op index (ALU_ADD/OR/AND/SUB/XOR; cmp uses ALU_SUB,
//              test uses ALU_AND — identical flag semantics)
#define OWC_JIT_MATFLAGS_WIDE 1u
#define OWC_JIT_MATFLAGS_OP_SHIFT 4u

enum OwcJitLayoutWord {
  kOwcJitLayoutMachineSize = 0,
  kOwcJitLayoutWeg,
  kOwcJitLayoutReadAddr,
  kOwcJitLayoutReadSize,
  kOwcJitLayoutInvalidated,
  kOwcJitLayoutReserving,
  kOwcJitLayoutMetal,
  kOwcJitLayoutTlb,
  kOwcJitLayoutTlbStride,
  kOwcJitLayoutTlbPage,
  kOwcJitLayoutTlbEntry,
  kOwcJitLayoutHostPagesPointer,
  // v2 (region) extension words — only present in the 15-word layout form.
  kOwcJitLayoutFlags,
  kOwcJitLayoutAttention,
  kOwcJitLayoutRegionBudget,
  // v3 (memory-ops) extension words — only present in the 17-word form.
  kOwcJitLayoutWriteAddr,
  kOwcJitLayoutWriteSize,
  // v4 (direct-map) extension words — only present in the 20-word form.
  // DmBase/DmFlags are struct Machine offsets (mirrors of the System's
  // partition state); DmCeil is the window size in bytes as a VALUE.
  kOwcJitLayoutDmBase,
  kOwcJitLayoutDmFlags,
  kOwcJitLayoutDmCeil,
  // v5 (generation-hoisting) extension word — only present in the 21-word
  // form, region paths only. Machine offset of dm_generation (mirror of
  // the System's guard-hoisting generation counter).
  kOwcJitLayoutDmGeneration,
  kOwcJitLayoutBypassOnce,
};

#ifdef OWC_JIT_MOCK
intptr_t owc_jit_compile(const void *, int);
int owc_jit_free(uintptr_t);
void owc_jit_chain_ready(u64, uintptr_t);
bool OwcJitMockRememberFunction(u32, void *);
#else
#include "blink/owc.h"
#endif

void OwcJitEnter(struct Machine *, uintptr_t);
bool OwcJitShouldStartPath(struct Jit *, u64);
void OwcJitAddIp(struct Machine *, u64);
void OwcJitAdvanceIp(struct Machine *, u64);
void OwcJitSkewIp(struct Machine *, u64, u64);
void OwcJitCommitStashIfNeeded(struct Machine *);
void OwcJitEndOp(struct Machine *);
void OwcJitEndOpLayout(struct Machine *, u64, u64, u64);
void OwcJitMovRegLayout(struct Machine *, u64, u64, u64);
void OwcJitAluRegLayout(struct Machine *, u64, u64, u64);
void OwcJitShiftRegLayout(struct Machine *, u64, u64, u64);
void OwcJitMovImmLayout(struct Machine *, u64, u64, u64);
void OwcJitImulRegLayout(struct Machine *, u64, u64, u64);
void OwcJitCmovRegLayout(struct Machine *, u64, u64, u64);
void OwcJitXmmRegLayout(struct Machine *, u64, u64, u64);
void OwcJitDivqRegLayout(struct Machine *, u64, u64, u64);
// No-op fallbacks carried by the chain records so pre-chaining hosts stay
// correct (they ignore `kind` and call the record's fn helper).
void OwcJitChainInfo(struct Machine *, u64, u64, u64);
void OwcJitChainTakenInfo(struct Machine *, u64);
bool OwcJitAppendChain(struct JitBlock *);
void OwcJitLoopBackLayout(struct Machine *, u64, u64, u64);
void OwcJitSideExitLayout(struct Machine *, u64, u64, u64);
void OwcJitSideExitChainInfo(struct Machine *, u64, u64);
// Tier-2 region plumbing.
bool OwcJitRegionWanted(struct Jit *, u64);
bool OwcJitRegionEnabled(void);
// Stage-3 traces: consume the "keep recording past this absorbed branch"
// mark (kind-20 side exit appended); reject a promoted head whose region /
// trace attempt cannot be used (rebuilds as plain tier-1, never blacklists).
bool OwcJitTraceContinues(struct Machine *);
void OwcJitRejectRegion(struct Jit *, u64);
bool OwcJitIsTerminalJccForPath(struct Machine *, u64);
bool OwcJitEvalCc(u32, unsigned);  // owcjitalu.c
// Returns 1 if the op was appended as a lowered flag-dead register-ALU or
// shift record, -1 if appending failed, 0 if the op does not qualify.
int OwcJitTryAppendAluReg(struct Machine *, u64 rde, i64 disp, u64 uimm0);
// Returns 1 when kind 29 was appended, 0 when an older host latched memory
// kinds off, and -1 on descriptor allocation / append failure.
int OwcJitAppendAluMem(struct JitBlock *, void *, u64, i64, u64);
// Stage-2 lazy flags (owcjitflags.c): region-only cmp/test/flag-live-ALU
// records (kinds 16/17/18) plus their full-flags fallbacks and the
// address-taken cold-path materialization helper the host calls at side
// exits / C escapes.
int OwcJitTryAppendLazyFlags(struct Machine *, u64 rde, i64 disp, u64 uimm0);
void OwcJitCmpRegLayout(struct Machine *, u64, u64, u64);
void OwcJitTestRegLayout(struct Machine *, u64, u64, u64);
void OwcJitAluFlagsLayout(struct Machine *, u64, u64, u64);
void OwcJitGrp3Layout(struct Machine *, u64, u64, u64);
void OwcJitLeaRegLayout(struct Machine *, u64, u64, u64);
void OwcJitBitscanLayout(struct Machine *, u64, u64, u64);
void OwcJitMaterializeFlags(struct Machine *, u64, u64, u64);
void OwcJitMarkPathOp(struct JitBlock *, u64);
// Direct-map plan Phase 2: mark a fresh path's block as belonging to a
// direct-mapped System (layout upgrades to the v4/20-word form). Consults
// the g_owc_host_rejects_dm latch, so a rejected host quietly reverts every
// later path to the v3-and-below forms. `ceil` is the window size in bytes.
void OwcJitBlockSetDm(struct JitBlock *, bool dm, u32 ceil);
bool OwcJitIsTerminalJcc(u64);
bool OwcJitCanAbsorbTerminalJcc(struct Machine *, u64, i64);
bool OwcJitAppendTerminalJcc(struct Machine *, u64, i64);
// Unconditional direct near jmp (0xE9 rel32 / 0xEB rel8) absorbed at path
// end as pure IP bookkeeping: one AdvanceIp record (ip += oplen + disp,
// statically known) and the jmp target becomes the chain fall-through
// successor — no side exit, no condition, no new record kind.
bool OwcJitIsTerminalJmp(u64);
bool OwcJitCanAbsorbTerminalJmp(struct Machine *, u64, i64);
bool OwcJitAppendTerminalJmp(struct Machine *, u64, i64);
// Stage 3b: unconditional loop-back close at head arrival (jmp/fall-through)
// and the stage-3 enablement accessor path.c uses to reject unclosed region
// paths instead of installing them as straight-line v2 blocks.
bool OwcJitMaybeCloseRegionAtHead(struct Machine *);
bool OwcJitTraceCaptureEnabled(void);
bool OwcJitAppendRecord(struct JitBlock *, unsigned, void *, u64, u64, u64);
bool OwcJitAppendRecordKind(struct JitBlock *, unsigned, unsigned, void *, u64,
                            u64, u64);
bool OwcJitAppendEndOpIfNeeded(struct JitBlock *);
bool OwcJitAppendOp(struct JitBlock *, void (*)(struct Machine *, u64, i64, u64),
                    u64, i64, u64);

// Dead-flag elimination: given the op about to be recorded into the path,
// return the handler to record — either the generic dispatch handler or a
// variant that skips computing status flags nothing downstream will read.
// Updates jb->owc_flags_stale to track flags a variant may leave stale.
void (*OwcJitPickOp(struct Machine *, u64 rde, i64 disp, u64 uimm0))(
    struct Machine *, u64, i64, u64);

#endif /* BLINK_OWCJIT_H_ */
