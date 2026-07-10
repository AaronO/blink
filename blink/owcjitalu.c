/*-*- mode:c;indent-tabs-mode:nil;c-basic-offset:2;tab-width:8;coding:utf-8 -*-*/
// Dead-flag elimination for the OWC tier-1 JIT.
//
// The interpreter's ALU handlers compute every status flag eagerly
// (AluFlags: CF/ZF/SF/OF/AF and a parity table lookup per op). Blink
// already ships the machinery to avoid that — GetNeededFlags() crawls
// the instruction stream to see which flags are consumed before being
// clobbered, and kAluFast[]/kJustAlu[] compute only CF|ZF or no flags
// at all — but under OWC_JIT that machinery was inert because Jitter()
// is a no-op and AddPath() always records the generic dispatch handler.
//
// OwcJitPickOp() runs at path-record time: for the pure-arithmetic ALU
// op families (add/or/adc/sbb/and/sub/xor — never cmp/test) it consults
// GetNeededFlags() and records one of the whole-instruction variants
// below instead of the generic handler. The block-level owc_flags_stale
// mask tracks which status flags a variant may leave stale at block end
// so OWC_JIT_VERIFY can ignore exactly those bits (guest-visible
// correctness is guaranteed by the liveness crawl: a stale bit by
// construction has no reader before its next clobber).
//
// cmp/test opcodes are deliberately excluded and always fall through to
// GetOp(Mopcode(rde)) (OpAluCmp/OpAluTest/OpAlui/OpTest in machine.c and
// alui.c): those handlers already contain FuseBranchCmp/FuseBranchTest,
// which fold a cmp/test immediately followed by a conditional jump into
// a single compare-and-branch that never materializes flags at all —
// strictly cheaper than any flags-computing variant here, and a much
// more common pattern (every loop condition) than a bare cmp/test whose
// flags are read some other way. Recording a flags-computing handler
// for these ops would silently defeat that fusion.
#include "blink/builtin.h"

#if defined(HAVE_JIT) && defined(OWC_JIT)

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "blink/alu.h"
#include "blink/bus.h"
#include "blink/endian.h"
#include "blink/flags.h"
#include "blink/machine.h"
#include "blink/modrm.h"
#include "blink/owcjit.h"
#include "blink/rde.h"
#include "blink/stats.h"

#define STATUS_FLAGS (CF | ZF | SF | OF | AF | PF)

_Static_assert(offsetof(struct Machine, weg) == 24,
               "OJIT AluReg control-word ABI");

static inline int AluOpcodeSel(u64 rde) {
  return (Opcode(rde) & 070) >> 3;
}

static inline u8 *RexrRegPtr(struct Machine *m, u64 rde) {
  return RegLog2(rde) ? RegRexrReg(m, rde) : ByteRexrReg(m, rde);
}

// alu rm,r — 0x000/0x001 style: rm = f(rm, reg)
static void AluRmR(P, aluop_f f) {
  u8 *p, *q;
  i64 x, y;
  p = GetModrmWriteBW(A);
  q = RexrRegPtr(m, rde);
  x = ReadRegisterOrMemoryBW(rde, p);
  y = ReadRegisterBW(rde, q);
  WriteRegisterOrMemoryBW(rde, p, f(m, x, y));
}

// alu r,rm — 0x002/0x003 style: reg = f(reg, rm)
static void AluRegRm(P, aluop_f f) {
  u8 *q;
  i64 x, y;
  y = ReadRegisterOrMemoryBW(rde, GetModrmReadBW(A));
  q = RexrRegPtr(m, rde);
  x = ReadRegisterBW(rde, q);
  WriteRegisterBW(rde, q, f(m, x, y));
}

// alu ax,imm — 0x004/0x005 style
static void AluAcc(P, aluop_f f) {
  WriteRegisterBW(rde, m->ax, f(m, ReadRegisterBW(rde, m->ax), uimm0));
}

// alu rm,imm — 0x080..0x083 style (non-cmp)
static void AluImmRm(P, aluop_f f) {
  u8 *p;
  p = GetModrmWriteBW(A);
  WriteRegisterOrMemoryBW(rde, p, f(m, ReadRegisterOrMemoryBW(rde, p), uimm0));
}

// exported variants (recorded into OJIT blocks)

static void OwcOpAluRmRFast(P) {
  AluRmR(A, kAluFast[AluOpcodeSel(rde)][RegLog2(rde)]);
}
static void OwcOpAluRmRJust(P) {
  AluRmR(A, kJustAlu[AluOpcodeSel(rde)]);
}
static void OwcOpAluRegRmFast(P) {
  AluRegRm(A, kAluFast[AluOpcodeSel(rde)][RegLog2(rde)]);
}
static void OwcOpAluRegRmJust(P) {
  AluRegRm(A, kJustAlu[AluOpcodeSel(rde)]);
}
static void OwcOpAluAccFast(P) {
  AluAcc(A, kAluFast[AluOpcodeSel(rde)][RegLog2(rde)]);
}
static void OwcOpAluAccJust(P) {
  AluAcc(A, kJustAlu[AluOpcodeSel(rde)]);
}
static void OwcOpAluiFast(P) {
  AluImmRm(A, kAluFast[ModrmReg(rde)][RegLog2(rde)]);
}
static void OwcOpAluiJust(P) {
  AluImmRm(A, kJustAlu[ModrmReg(rde)]);
}

static bool FlagElimDisabled(void) {
  static int off = -1;
  if (off < 0) {
    const char *s = getenv("OWC_JIT_NO_FLAG_ELIM");
    off = s && *s && strcmp(s, "0") != 0;
  }
  return off;
}

static bool AluLowerDisabled(void) {
  static int off = -1;
  if (off < 0) {
    const char *s = getenv("OWC_JIT_NO_ALU_LOWER");
    off = s && *s && strcmp(s, "0") != 0;
  }
  return off;
}

// M3 fallback for kOwcJitKindAluReg records: exact same state effect as the
// host's direct lowering (result only, no flag writes — liveness proved the
// clobbered flags dead at record time). See owcjit.h for the control word.
void OwcJitAluRegLayout(struct Machine *m, u64 ctl, u64 imm, u64 reserved) {
  unsigned dst = ctl >> 32 & 15;
  unsigned src = ctl >> 36 & 15;
  unsigned t = ctl >> 40 & 7;
  bool wide = ctl >> 43 & 1;
  bool hasimm = ctl >> 44 & 1;
  u64 x, y, z;
  (void)reserved;
  x = wide ? Get64(m->weg[dst]) : Get32(m->weg[dst]);
  y = hasimm ? imm : (wide ? Get64(m->weg[src]) : Get32(m->weg[src]));
  switch (t) {
    case ALU_ADD:
      z = x + y;
      break;
    case ALU_OR:
      z = x | y;
      break;
    case ALU_AND:
      z = x & y;
      break;
    case ALU_SUB:
      z = x - y;
      break;
    case ALU_XOR:
      z = x ^ y;
      break;
    default:
      __builtin_unreachable();
  }
  // r32 writes zero the destination's high half, exactly like
  // WriteRegister(); r64 writes the full value.
  Put64(m->weg[dst], wide ? z : (u32)z);
}

// M3 fallback for kOwcJitKindShiftReg records: identical state effect to the
// host's direct lowering (result only, no flags). See owcjit.h.
void OwcJitShiftRegLayout(struct Machine *m, u64 ctl, u64 cnt, u64 reserved) {
  unsigned dst = ctl >> 32 & 15;
  unsigned sel = ctl >> 40 & 7;
  bool wide = ctl >> 43 & 1;
  u64 z;
  unsigned c;
  (void)reserved;
  if (ctl >> 44 & 1) cnt = Get64(m->weg[1]);  // count from CL
  if (wide) {
    u64 x = Get64(m->weg[dst]);
    c = cnt & 63;
    switch (sel) {
      case 0:
        z = x << c | x >> (-c & 63);
        break;
      case 1:
        z = x >> c | x << (-c & 63);
        break;
      case 2:
        z = x << c;
        break;
      case 3:
        z = x >> c;
        break;
      case 4:
        z = (u64)((i64)x >> c);
        break;
      default:
        __builtin_unreachable();
    }
    Put64(m->weg[dst], z);
  } else {
    u32 x = Get32(m->weg[dst]);
    u32 w;
    c = cnt & 31;
    switch (sel) {
      case 0:
        w = x << c | x >> (-c & 31);
        break;
      case 1:
        w = x >> c | x << (-c & 31);
        break;
      case 2:
        w = x << c;
        break;
      case 3:
        w = x >> c;
        break;
      case 4:
        w = (u32)((i32)x >> c);
        break;
      default:
        __builtin_unreachable();
    }
    Put64(m->weg[dst], w);
  }
}

// M3 fallback for kOwcJitKindMovImm records: dst = value (r32 zero-extends,
// exactly like WriteRegister). The producer already truncated/extended the
// value, so wide simply selects the store width. See owcjit.h.
void OwcJitMovImmLayout(struct Machine *m, u64 ctl, u64 val, u64 reserved) {
  unsigned dst = ctl >> 32 & 15;
  bool wide = ctl >> 43 & 1;
  (void)reserved;
  Put64(m->weg[dst], wide ? val : (u32)val);
}

// M3 fallback for kOwcJitKindImulReg records: low-bits multiply, no flag
// writes (CF|OF proved dead at record time). Register form multiplies
// dst*src; the immediate form multiplies src*imm. See owcjit.h.
void OwcJitImulRegLayout(struct Machine *m, u64 ctl, u64 imm, u64 reserved) {
  unsigned dst = ctl >> 32 & 15;
  unsigned src = ctl >> 36 & 15;
  bool wide = ctl >> 43 & 1;
  bool hasimm = ctl >> 44 & 1;
  u64 x, y, z;
  (void)reserved;
  if (hasimm) {
    x = wide ? Get64(m->weg[src]) : Get32(m->weg[src]);
    y = imm;
  } else {
    x = wide ? Get64(m->weg[dst]) : Get32(m->weg[dst]);
    y = wide ? Get64(m->weg[src]) : Get32(m->weg[src]);
  }
  z = x * y;  // low bits: signed and unsigned multiply are identical
  Put64(m->weg[dst], wide ? z : (u32)z);
}

// Evaluate a (non-parity) x86 condition code nibble against m->flags —
// bit-for-bit the same logic as blink's kConditionCode helpers (flags.h).
static bool OwcJitEvalCc(u32 f, unsigned cc) {
  bool r;
  switch (cc >> 1) {
    case 0:  // O / NO
      r = (f >> FLAGS_OF) & 1;
      break;
    case 1:  // B / NB (AE)
      r = (f >> FLAGS_CF) & 1;
      break;
    case 2:  // Z / NZ
      r = (f >> FLAGS_ZF) & 1;
      break;
    case 3:  // BE / NBE (A)
      r = ((f >> FLAGS_CF) | (f >> FLAGS_ZF)) & 1;
      break;
    case 4:  // S / NS
      r = (f >> FLAGS_SF) & 1;
      break;
    case 6:  // L / NL (GE)
      r = ((f >> FLAGS_SF) ^ (f >> FLAGS_OF)) & 1;
      break;
    case 7:  // LE / NLE (G)
      r = ((f >> FLAGS_ZF) | ((f >> FLAGS_SF) ^ (f >> FLAGS_OF))) & 1;
      break;
    default:  // parity: never recorded
      __builtin_unreachable();
  }
  return r ^ (cc & 1);
}

// M3 fallback for kOwcJitKindCmovReg records. Note the r32 form writes
// (zero-extends) the destination even when the condition is false, exactly
// like OpCmovImpl + WriteRegister. See owcjit.h.
void OwcJitCmovRegLayout(struct Machine *m, u64 ctl, u64 flags_off,
                         u64 reserved) {
  unsigned dst = ctl >> 32 & 15;
  unsigned src = ctl >> 36 & 15;
  unsigned cc = ctl >> 40 & 15;
  bool wide = ctl >> 44 & 1;
  u64 x;
  (void)flags_off;
  (void)reserved;
  x = OwcJitEvalCc(m->flags, cc) ? Get64(m->weg[src]) : Get64(m->weg[dst]);
  Put64(m->weg[dst], wide ? x : (u32)x);
}

// mov r,imm — 0xB8 row (imm32/imm64) and reg-direct 0xC7/0 (imm32,
// sign-extended for r64 by the decoder). Flag-free, so no liveness gate.
static int TryAppendMovImm(P, struct JitBlock *jb) {
  unsigned dst;
  u64 ctl, val;
  int mop = Mopcode(rde);
  if (mop >= 0x0B8 && mop <= 0x0BF) {
    dst = RexbSrm(rde);
  } else if (mop == 0x0C7) {
    if (!IsModrmRegister(rde) || ModrmReg(rde) != 0) return 0;
    dst = RexbRm(rde);
  } else {
    return 0;
  }
  // WriteRegister() stores uimm0 as-is for r64 and (u32)uimm0 for r32; bake
  // the same value into the record so host and fallback just store it.
  val = Rexw(rde) ? uimm0 : (u32)uimm0;
  ctl = (u64)offsetof(struct Machine, weg) | (u64)dst << 32 |
        (u64)!!Rexw(rde) << 43;
  return OwcJitAppendRecordKind(jb, kOwcJitKindMovImm, kOwcJitSigM3,
                                (void *)OwcJitMovImmLayout, ctl, val, 0)
             ? 1
             : -1;
}

// imul reg forms: 0x1AF (dst *= src) and 0x69/0x6B (dst = src * imm).
// AluImul writes only CF/OF, so those two flags must be provably dead.
static int TryAppendImulReg(P, struct JitBlock *jb) {
  bool hasimm;
  u64 ctl, imm;
  switch (Mopcode(rde)) {
    case 0x1AF:  // imul Gvqp,Evqp
      hasimm = false;
      break;
    case 0x069:  // imul Gvqp,Evqp,Ivds
    case 0x06B:  // imul Gvqp,Evqp,Ibs
      hasimm = true;
      break;
    default:
      return 0;
  }
  if (!IsModrmRegister(rde)) return 0;
  if (GetNeededFlags(m, m->ip, CF | OF) != 0) return 0;
  jb->owc_flags_stale |= (u32)(CF | OF);
  imm = hasimm ? uimm0 : 0;
  ctl = (u64)offsetof(struct Machine, weg) | (u64)RexrReg(rde) << 32 |
        (u64)RexbRm(rde) << 36 | (u64)!!Rexw(rde) << 43 |
        (u64)hasimm << 44;
  return OwcJitAppendRecordKind(jb, kOwcJitKindImulReg, kOwcJitSigM3,
                                (void *)OwcJitImulRegLayout, ctl, imm, 0)
             ? 1
             : -1;
}

// cmovcc r,r (reg-direct, non-parity conditions). Reads m->flags, writes no
// flags, so no liveness gate; the flags word is always architecturally
// current at record boundaries (flag-dead lowerings only skip writes whose
// readers were proven absent by the same crawl that would have seen us).
static int TryAppendCmovReg(P, struct JitBlock *jb) {
  unsigned cc;
  u64 ctl;
  int mop = Mopcode(rde);
  if (mop < 0x140 || mop > 0x14F) return 0;
  cc = mop & 15;
  if (cc == 0xA || cc == 0xB) return 0;  // parity: lazy byte, not a bit
  if (!IsModrmRegister(rde)) return 0;
  ctl = (u64)offsetof(struct Machine, weg) | (u64)RexrReg(rde) << 32 |
        (u64)RexbRm(rde) << 36 | (u64)cc << 40 | (u64)!!Rexw(rde) << 44;
  return OwcJitAppendRecordKind(
             jb, kOwcJitKindCmovReg, kOwcJitSigM3,
             (void *)OwcJitCmovRegLayout, ctl,
             (u64)offsetof(struct Machine, flags), 0)
             ? 1
             : -1;
}

// Map the BSU ModrmReg selector to the kind-8 control selector, or -1 when
// the form is not lowerable (rcl/rcr read CF).
static int ShiftSelector(unsigned bsu) {
  switch (bsu) {
    case BSU_ROL:
      return 0;
    case BSU_ROR:
      return 1;
    case BSU_SHL:
    case BSU_SAL:
      return 2;
    case BSU_SHR:
      return 3;
    case BSU_SAR:
      return 4;
    default:
      return -1;
  }
}

static int TryAppendShiftReg(P, struct JitBlock *jb) {
  int sel, clob;
  bool cl = false;
  u64 ctl, cnt;
  switch (Mopcode(rde)) {
    case 0x0C1:  // shift rm,imm8
      cnt = uimm0;
      break;
    case 0x0D1:  // shift rm,1
      cnt = 1;
      break;
    case 0x0D3:  // shift rm,cl
      cl = true;
      cnt = 0;
      break;
    default:
      return 0;
  }
  if (!IsModrmRegister(rde)) return 0;
  if ((sel = ShiftSelector(ModrmReg(rde))) < 0) return 0;
  clob = GetFlagClobbers(rde) & STATUS_FLAGS;
  if (GetNeededFlags(m, m->ip, clob) != 0) return 0;
  jb->owc_flags_stale |= (u32)clob;
  if (!cl) cnt &= Rexw(rde) ? 63 : 31;
  ctl = (u64)offsetof(struct Machine, weg) | (u64)RexbRm(rde) << 32 |
        (u64)sel << 40 | (u64)!!Rexw(rde) << 43 | (u64)cl << 44;
  return OwcJitAppendRecordKind(jb, kOwcJitKindShiftReg, kOwcJitSigM3,
                                (void *)OwcJitShiftRegLayout, ctl, cnt, 0)
             ? 1
             : -1;
}

// If the op is a flag-dead r32/r64 add/or/and/sub/xor with register or
// immediate source, append it as a kind-7 record (host lowers to a handful
// of straight-line wasm instructions; old hosts call the layout helper).
int OwcJitTryAppendAluReg(P) {
  int t, clob, shifted;
  bool hasimm;
  u64 ctl, imm;
  unsigned dst, src;
  struct JitBlock *jb = m->path.jb;
  if (!jb || AluLowerDisabled()) return 0;
  if (Mode(rde) != XED_MODE_LONG || Osz(rde) || Lock(rde)) return 0;
  if ((shifted = TryAppendShiftReg(A, jb))) return shifted;
  if ((shifted = TryAppendMovImm(A, jb))) return shifted;
  if ((shifted = TryAppendImulReg(A, jb))) return shifted;
  if ((shifted = TryAppendCmovReg(A, jb))) return shifted;
  switch (Mopcode(rde)) {
    case 0x001:  // add rm,r
    case 0x009:  // or  rm,r
    case 0x021:  // and rm,r
    case 0x029:  // sub rm,r
    case 0x031:  // xor rm,r
      if (!IsModrmRegister(rde)) return 0;
      t = AluOpcodeSel(rde);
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
      t = AluOpcodeSel(rde);
      dst = RexrReg(rde);
      src = RexbRm(rde);
      hasimm = false;
      break;
    case 0x005:  // add rax,imm
    case 0x00D:  // or  rax,imm
    case 0x025:  // and rax,imm
    case 0x02D:  // sub rax,imm
    case 0x035:  // xor rax,imm
      t = AluOpcodeSel(rde);
      dst = 0;
      src = 15;
      hasimm = true;
      break;
    case 0x081:  // alu rm,imm group
    case 0x083:
      if (!IsModrmRegister(rde)) return 0;
      t = ModrmReg(rde);
      if (t == ALU_ADC || t == ALU_SBB || t == ALU_CMP) return 0;
      dst = RexbRm(rde);
      src = 15;
      hasimm = true;
      break;
    default:
      return 0;
  }
  clob = GetFlagClobbers(rde) & STATUS_FLAGS;
  if (GetNeededFlags(m, m->ip, clob) != 0) return 0;
  jb->owc_flags_stale |= (u32)clob;
  imm = hasimm ? uimm0 : 0;
  ctl = (u64)offsetof(struct Machine, weg) | (u64)dst << 32 |
        (u64)src << 36 | (u64)t << 40 | (u64)!!Rexw(rde) << 43 |
        (u64)hasimm << 44;
  return OwcJitAppendRecordKind(jb, kOwcJitKindAluReg, kOwcJitSigM3,
                                (void *)OwcJitAluRegLayout, ctl, imm, 0)
             ? 1
             : -1;
}

nexgen32e_f OwcJitPickOp(P) {
  int need, clob;
  u32 exact;
  nexgen32e_f fast, just, fn;
  struct JitBlock *jb;
  fn = GetOp(Mopcode(rde));
  jb = m->path.jb;
  clob = GetFlagClobbers(rde);
  if (!jb || FlagElimDisabled()) {
    if (jb && clob) jb->owc_flags_stale &= clob < 0 ? 0 : ~(u32)clob;
    return fn;
  }
  fast = 0;
  just = 0;
  switch (Mopcode(rde)) {
    case 0x000:  // add rm,r byte/word rows for add/or/adc/sbb/and/sub/xor
    case 0x001:
    case 0x008:
    case 0x009:
    case 0x010:
    case 0x011:
    case 0x018:
    case 0x019:
    case 0x020:
    case 0x021:
    case 0x028:
    case 0x029:
    case 0x030:
    case 0x031:
      if (Lock(rde)) break;
      fast = OwcOpAluRmRFast;
      just = OwcOpAluRmRJust;
      break;
    case 0x002:  // alu r,rm flip rows
    case 0x003:
    case 0x00A:
    case 0x00B:
    case 0x012:
    case 0x013:
    case 0x01A:
    case 0x01B:
    case 0x022:
    case 0x023:
    case 0x02A:
    case 0x02B:
    case 0x032:
    case 0x033:
      fast = OwcOpAluRegRmFast;
      just = OwcOpAluRegRmJust;
      break;
    case 0x004:  // alu ax,imm rows
    case 0x005:
    case 0x00C:
    case 0x00D:
    case 0x014:
    case 0x015:
    case 0x01C:
    case 0x01D:
    case 0x024:
    case 0x025:
    case 0x02C:
    case 0x02D:
    case 0x034:
    case 0x035:
      fast = OwcOpAluAccFast;
      just = OwcOpAluAccJust;
      break;
    case 0x080:  // alu rm,imm group (cmp handled by the generic OpAlui path,
    case 0x081:  // see the note above OwcJitPickOp)
    case 0x082:
    case 0x083:
      if (Lock(rde) && !IsModrmRegister(rde)) break;
      if (ModrmReg(rde) == ALU_CMP) break;
      fast = OwcOpAluiFast;
      just = OwcOpAluiJust;
      break;
    default:
      break;
  }
  if (fast) {
    need = GetNeededFlags(m, m->ip, clob & STATUS_FLAGS);
    if (need == 0 && just) {
      exact = 0;
      fn = just;
    } else if (need >= 0 && !(need & ~(u32)(CF | ZF))) {
      exact = CF | ZF;
      fn = fast;
    } else {
      // unknown liveness or wide flag needs: record the full handler
      jb->owc_flags_stale &= ~(u32)(clob & STATUS_FLAGS);
      return fn;
    }
    jb->owc_flags_stale =
        (jb->owc_flags_stale & ~exact) | ((u32)(clob & STATUS_FLAGS) & ~exact);
    return fn;
  }
  // generic handler: recomputes its clobber set exactly
  if (clob) jb->owc_flags_stale &= clob < 0 ? 0 : ~(u32)clob;
  return fn;
}

#endif /* HAVE_JIT && OWC_JIT */
