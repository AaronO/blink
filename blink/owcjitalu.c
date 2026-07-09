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
// OwcJitPickOp() runs at path-record time: for the ALU op families it
// consults GetNeededFlags() and records one of the whole-instruction
// variants below instead of the generic handler. The block-level
// owc_flags_stale mask tracks which status flags a variant may leave
// stale at block end so OWC_JIT_VERIFY can ignore exactly those bits
// (guest-visible correctness is guaranteed by the liveness crawl:
// a stale bit by construction has no reader before its next clobber).
#include "blink/builtin.h"

#if defined(HAVE_JIT) && defined(OWC_JIT)

#include <stdlib.h>
#include <string.h>

#include "blink/alu.h"
#include "blink/bus.h"
#include "blink/flags.h"
#include "blink/machine.h"
#include "blink/modrm.h"
#include "blink/owcjit.h"
#include "blink/rde.h"
#include "blink/stats.h"

#define STATUS_FLAGS (CF | ZF | SF | OF | AF | PF)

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

// read-only forms (cmp/test): compute flags, discard result
static void AluRoRmR(P, aluop_f f) {
  i64 x = ReadRegisterOrMemoryBW(rde, GetModrmReadBW(A));
  f(m, x, ReadRegisterBW(rde, RexrRegPtr(m, rde)));
}

static void AluRoRegRm(P, aluop_f f) {
  i64 y = ReadRegisterOrMemoryBW(rde, GetModrmReadBW(A));
  f(m, ReadRegisterBW(rde, RexrRegPtr(m, rde)), y);
}

static void AluRoRmImm(P, aluop_f f) {
  f(m, ReadRegisterOrMemoryBW(rde, GetModrmReadBW(A)), uimm0);
}

static void AluRoAcc(P, aluop_f f) {
  f(m, ReadRegisterBW(rde, m->ax), uimm0);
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
static void OwcOpCmpRmRFast(P) {
  AluRoRmR(A, kAluFast[ALU_SUB][RegLog2(rde)]);
}
static void OwcOpCmpRegRmFast(P) {
  AluRoRegRm(A, kAluFast[ALU_SUB][RegLog2(rde)]);
}
static void OwcOpCmpAccFast(P) {
  AluRoAcc(A, kAluFast[ALU_SUB][RegLog2(rde)]);
}
static void OwcOpCmpiFast(P) {
  AluRoRmImm(A, kAluFast[ALU_SUB][RegLog2(rde)]);
}
static void OwcOpTestRmRFast(P) {
  AluRoRmR(A, kAluFast[ALU_AND][RegLog2(rde)]);
}
static void OwcOpTestAccFast(P) {
  AluRoAcc(A, kAluFast[ALU_AND][RegLog2(rde)]);
}
static void OwcOpTestiFast(P) {
  AluRoRmImm(A, kAluFast[ALU_AND][RegLog2(rde)]);
}

// flags fully dead: preserve only the fault semantics of the rm read
static void OwcOpRoRmJust(P) {
  if (!IsModrmRegister(rde)) {
    ReadRegisterOrMemoryBW(rde, GetModrmReadBW(A));
  }
}

// flags fully dead, register/immediate operands only: nothing to do
static void OwcOpRoNopJust(P) {
  (void)m;
}

static bool FlagElimDisabled(void) {
  static int off = -1;
  if (off < 0) {
    const char *s = getenv("OWC_JIT_NO_FLAG_ELIM");
    off = s && *s && strcmp(s, "0") != 0;
  }
  return off;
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
    case 0x038:  // cmp rm,r
    case 0x039:
      fast = OwcOpCmpRmRFast;
      just = OwcOpRoRmJust;
      break;
    case 0x03A:  // cmp r,rm
    case 0x03B:
      fast = OwcOpCmpRegRmFast;
      just = OwcOpRoRmJust;
      break;
    case 0x03C:  // cmp ax,imm
    case 0x03D:
      fast = OwcOpCmpAccFast;
      just = OwcOpRoNopJust;
      break;
    case 0x080:  // alu rm,imm group
    case 0x081:
    case 0x082:
    case 0x083:
      if (Lock(rde) && !IsModrmRegister(rde)) break;
      if (ModrmReg(rde) == ALU_CMP) {
        fast = OwcOpCmpiFast;
        just = OwcOpRoRmJust;
      } else {
        fast = OwcOpAluiFast;
        just = OwcOpAluiJust;
      }
      break;
    case 0x084:  // test rm,r
    case 0x085:
      fast = OwcOpTestRmRFast;
      just = OwcOpRoRmJust;
      break;
    case 0x0A8:  // test ax,imm
    case 0x0A9:
      fast = OwcOpTestAccFast;
      just = OwcOpRoNopJust;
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
