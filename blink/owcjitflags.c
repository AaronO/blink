/*-*- mode:c;indent-tabs-mode:nil;c-basic-offset:2;tab-width:8;coding:utf-8 -*-*/
// Stage-2 lazy flags for the OWC tier-2 region JIT.
//
// Inside a hot loop region the dominant per-iteration cost (stage-0
// profiling, compute_mix) is the loop-closing cmp/test/sub recorded as a
// generic M3 call that eagerly materializes full EFLAGS, bracketed by the
// region's spill/reload discipline. Stage 2 removes it: on REGION paths
// (m->path.region) register/immediate cmp and test are recorded as kinds
// 16/17, and flag-LIVE register ALU (add/or/and/sub/xor whose dead-flag
// gate failed) as kind 18 — carrying the operand register identities in a
// kind-7-shaped control word. A lazy host tracks the operand VALUES
// symbolically (wasm locals), compiles the kind-15 loop back edge to one
// direct wasm compare, and only materializes architectural EFLAGS at side
// exits and before escapes to C, via ONE call_indirect to
// OwcJitMaterializeFlags (address-taken; its table index rides in args[2]
// of every lazy record).
//
// Tier-1 paths are deliberately untouched: cmp/test keep recording the
// generic OpAluCmp/OpAluTest/OpAlui handlers (see the FuseBranch note atop
// owcjitalu.c), flag-live ALU keeps its generic handler, and the carried
// fallbacks below compute FULL architectural flags through the
// interpreter's own kAlu entries — CF/ZF/SF/OF/AF and the lazy parity byte
// are bit-identical — so old hosts, straight-line (non-loop) lowering of
// v2 descriptors, and the two-attempt region fallback all stay exact.
// adc/sbb (read CF) and inc/dec (preserve CF) never record lazily.
#include "blink/builtin.h"

#if defined(HAVE_JIT) && defined(OWC_JIT)

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "blink/alu.h"
#include "blink/endian.h"
#include "blink/flags.h"
#include "blink/machine.h"
#include "blink/modrm.h"
#include "blink/owcjit.h"
#include "blink/rde.h"

#define STATUS_FLAGS (CF | ZF | SF | OF | AF | PF)

_Static_assert(offsetof(struct Machine, weg) == 24,
               "OJIT CmpReg control-word ABI");

// Cold-path EFLAGS materialization for lazily-tracked operands. opw: bit 0
// selects 64-bit operands; bits[7:4] carry the kAlu op index (cmp → ALU_SUB,
// test → ALU_AND — identical flag semantics). Writes m->flags through the
// exact kAlu entry the interpreter would use, so every flag bit (including
// AF and the lazy parity byte) is bit-identical. The result is discarded —
// lazy records write their destination inline (kind 18) or not at all
// (kinds 16/17).
void OwcJitMaterializeFlags(struct Machine *m, u64 opw, u64 x, u64 y) {
  int w = (opw & OWC_JIT_MATFLAGS_WIDE) ? ALU_INT64 : ALU_INT32;
  unsigned op = (opw >> OWC_JIT_MATFLAGS_OP_SHIFT) & 15;
  switch (op) {
    case ALU_ADD:
    case ALU_OR:
    case ALU_AND:
    case ALU_SUB:
    case ALU_XOR:
      kAlu[op][w](m, x, y);
      break;
    default:
      // Malformed opw from a corrupt descriptor: do nothing rather than
      // dispatch through a partial table row (adc/sbb would READ CF).
      break;
  }
}

static void ReadOperands(struct Machine *m, u64 ctl, u64 imm, u64 *x,
                         u64 *y, bool *wide) {
  unsigned dst = ctl >> 32 & 15;
  unsigned src = ctl >> 36 & 15;
  bool w = ctl >> 43 & 1;
  bool hasimm = ctl >> 44 & 1;
  *x = w ? Get64(m->weg[dst]) : Get32(m->weg[dst]);
  *y = hasimm ? imm : (w ? Get64(m->weg[src]) : Get32(m->weg[src]));
  *wide = w;
}

// M3 fallback for kOwcJitKindCmpReg: full architectural cmp flags, no
// register writes — exactly OpAluCmp's state effect for reg-direct forms.
void OwcJitCmpRegLayout(struct Machine *m, u64 ctl, u64 imm, u64 matfn) {
  u64 x, y;
  bool wide;
  (void)matfn;
  ReadOperands(m, ctl, imm, &x, &y, &wide);
  kAlu[ALU_SUB][wide ? ALU_INT64 : ALU_INT32](m, x, y);
}

// M3 fallback for kOwcJitKindTestReg: full architectural test flags.
void OwcJitTestRegLayout(struct Machine *m, u64 ctl, u64 imm, u64 matfn) {
  u64 x, y;
  bool wide;
  (void)matfn;
  ReadOperands(m, ctl, imm, &x, &y, &wide);
  kAlu[ALU_AND][wide ? ALU_INT64 : ALU_INT32](m, x, y);
}

// M3 fallback for kOwcJitKindAluFlags: result AND full architectural flags
// through the interpreter's own kAlu entry (the flag-LIVE counterpart of
// OwcJitAluRegLayout in owcjitalu.c).
void OwcJitAluFlagsLayout(struct Machine *m, u64 ctl, u64 imm, u64 matfn) {
  unsigned dst = ctl >> 32 & 15;
  unsigned t = ctl >> 40 & 7;
  u64 x, y, z;
  bool wide;
  (void)matfn;
  ReadOperands(m, ctl, imm, &x, &y, &wide);
  z = (u64)kAlu[t][wide ? ALU_INT64 : ALU_INT32](m, x, y);
  Put64(m->weg[dst], wide ? z : (u32)z);
}

// M3 fallback for kOwcJitKindGrp3 records (see owcjit.h for the control
// word). Executes the identical reg-direct grp3 transition through the
// interpreter's own kAlu entries:
//   test (sub 0/1): flags only — byte form reads m->beg[loc] (kByteReg
//     offset, covering AH..BH and REX forms); v forms read weg[loc].
//   not (sub 2): dst = ~dst, NO flag writes (kAlu[ALU_NOT] writes none).
//   neg (sub 3): dst = -dst with full AluFlags via kAlu[ALU_NEG].
// r32 writebacks zero the destination's high half exactly like AluEvqp's
// reg-direct arm (Store32 + Put32(p+4, 0)).
void OwcJitGrp3Layout(struct Machine *m, u64 ctl, u64 imm, u64 flags_off) {
  unsigned loc = ctl >> 32 & 255;
  unsigned sub = ctl >> 40 & 15;
  unsigned wlog = ctl >> 44 & 3;
  u64 x, z;
  (void)flags_off;
  if (wlog == 0) {
    // byte test-imm (the only lowered byte form)
    kAlu[ALU_AND][ALU_INT8](m, m->beg[loc & 127], imm);
    return;
  }
  x = wlog == 3 ? Get64(m->weg[loc & 15]) : Get32(m->weg[loc & 15]);
  switch (sub) {
    case 0:
    case 1:  // test rm,imm
      kAlu[ALU_AND][wlog == 3 ? ALU_INT64 : ALU_INT32](m, x, imm);
      break;
    case 2:  // not: no flags
      z = ~x;
      Put64(m->weg[loc & 15], wlog == 3 ? z : (u32)z);
      break;
    case 3:  // neg: full flags through the interpreter's own entry
      z = (u64)kAlu[ALU_NEG][wlog == 3 ? ALU_INT64 : ALU_INT32](m, x, 0);
      Put64(m->weg[loc & 15], wlog == 3 ? z : (u32)z);
      break;
    default:
      // Malformed control word from a corrupt descriptor: do nothing.
      break;
  }
}

static bool LazyFlagsDisabled(void) {
  static int off = -1;
  if (off < 0) {
    const char *s = getenv("OWC_JIT_NO_LAZY_FLAGS");
    off = s && *s && strcmp(s, "0") != 0;
  }
  return off;
}

// Region-only recording of register/immediate cmp/test (kinds 16/17) and
// flag-live register ALU (kind 18). Returns 1 when appended, -1 when the
// append failed (block poisoned), 0 when the op does not qualify (caller
// falls through to the normal tier-1 recording, including the kind-7
// flag-DEAD lowering). NEVER called for tier-1 paths — the caller gates on
// m->path.region.
int OwcJitTryAppendLazyFlags(P) {
  bool hasimm;
  int t = -1;                     // kAlu selector for kind 18, or -1
  unsigned dst, src, kind;
  u64 ctl, imm;
  void *fn;
  struct JitBlock *jb = m->path.jb;
  (void)disp;
  if (!jb || LazyFlagsDisabled()) return 0;
  if (Mode(rde) != XED_MODE_LONG || Lock(rde) || Osz(rde)) return 0;
  switch (Mopcode(rde)) {
    case 0x039:  // cmp rm,r
      if (!IsModrmRegister(rde)) return 0;
      kind = kOwcJitKindCmpReg;
      dst = RexbRm(rde);
      src = RexrReg(rde);
      hasimm = false;
      break;
    case 0x03B:  // cmp r,rm
      if (!IsModrmRegister(rde)) return 0;
      kind = kOwcJitKindCmpReg;
      dst = RexrReg(rde);
      src = RexbRm(rde);
      hasimm = false;
      break;
    case 0x03D:  // cmp rax,imm
      kind = kOwcJitKindCmpReg;
      dst = 0;
      src = 15;
      hasimm = true;
      break;
    case 0x085:  // test rm,r
      if (!IsModrmRegister(rde)) return 0;
      kind = kOwcJitKindTestReg;
      dst = RexbRm(rde);
      src = RexrReg(rde);
      hasimm = false;
      break;
    case 0x0A9:  // test rax,imm
      kind = kOwcJitKindTestReg;
      dst = 0;
      src = 15;
      hasimm = true;
      break;
    case 0x001:  // add rm,r
    case 0x009:  // or  rm,r
    case 0x021:  // and rm,r
    case 0x029:  // sub rm,r
    case 0x031:  // xor rm,r
      if (!IsModrmRegister(rde)) return 0;
      kind = kOwcJitKindAluFlags;
      t = (Opcode(rde) & 070) >> 3;
      dst = RexbRm(rde);
      src = RexrReg(rde);
      hasimm = false;
      break;
    case 0x003:  // add r,rm
    case 0x00B:  // or  r,rm
    case 0x023:  // and r,rm
    case 0x02B:  // sub r,rm
    case 0x033:  // xor r,rm
      if (!IsModrmRegister(rde)) return 0;
      kind = kOwcJitKindAluFlags;
      t = (Opcode(rde) & 070) >> 3;
      dst = RexrReg(rde);
      src = RexbRm(rde);
      hasimm = false;
      break;
    case 0x005:  // add rax,imm
    case 0x00D:  // or  rax,imm
    case 0x025:  // and rax,imm
    case 0x02D:  // sub rax,imm
    case 0x035:  // xor rax,imm
      kind = kOwcJitKindAluFlags;
      t = (Opcode(rde) & 070) >> 3;
      dst = 0;
      src = 15;
      hasimm = true;
      break;
    case 0x081:  // alu rm,imm group
    case 0x083:
      if (!IsModrmRegister(rde)) return 0;
      t = ModrmReg(rde);
      if (t == ALU_CMP) {
        kind = kOwcJitKindCmpReg;
        t = -1;
      } else if (t == ALU_ADC || t == ALU_SBB) {
        return 0;  // read CF: never lazy
      } else {
        kind = kOwcJitKindAluFlags;
      }
      dst = RexbRm(rde);
      src = 15;
      hasimm = true;
      break;
    default:
      return 0;
  }
  if (kind == kOwcJitKindAluFlags) {
    // adc/sbb excluded above; the remaining selectors are the pure ALU set.
    if (t != ALU_ADD && t != ALU_OR && t != ALU_AND && t != ALU_SUB &&
        t != ALU_XOR) {
      return 0;
    }
    // Flag-DEAD forms lower as kind 7 (no operand tracking, no
    // materialization) — strictly cheaper. Only flag-LIVE (or unknown
    // liveness) forms pay the lazy machinery.
    if (GetNeededFlags(m, m->ip, GetFlagClobbers(rde) & STATUS_FLAGS) == 0) {
      return 0;
    }
  }
  // Lazy records recompute every status flag exactly (materialized at all
  // region exits; eager in the fallback), mirroring the generic handler's
  // effect on the stale mask.
  jb->owc_flags_stale &= ~(u32)(GetFlagClobbers(rde) & STATUS_FLAGS);
  imm = hasimm ? uimm0 : 0;
  ctl = (u64)offsetof(struct Machine, weg) | (u64)dst << 32 |
        (u64)src << 36 | (u64)(t < 0 ? 0 : t) << 40 |
        (u64)!!Rexw(rde) << 43 | (u64)hasimm << 44;
  fn = kind == kOwcJitKindCmpReg    ? (void *)OwcJitCmpRegLayout
       : kind == kOwcJitKindTestReg ? (void *)OwcJitTestRegLayout
                                    : (void *)OwcJitAluFlagsLayout;
  return OwcJitAppendRecordKind(
             jb, kind, kOwcJitSigM3, fn, ctl, imm,
             (u64)(u32)(uintptr_t)OwcJitMaterializeFlags)
             ? 1
             : -1;
}

#endif /* HAVE_JIT && OWC_JIT */
