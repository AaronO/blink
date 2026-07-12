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
// cmp/test opcodes are excluded from the dead-flag variants (their whole
// point IS the flags). Historical note: this exclusion originally also
// protected FuseBranchCmp/FuseBranchTest inside OpAluCmp/OpAluTest/OpAlui,
// but that fusion is compiled OUT under OWC_JIT (fusion.c is `#if
// defined(HAVE_JIT) && !defined(OWC_JIT)` — both helpers return false
// here), and the all-cc terminal-Jcc absorption (kind-6 cc form) means
// the branch after a cmp is usually absorbed anyway, leaving the cmp as a
// standalone hot generic record. TryAppendCmpTest below therefore lowers
// register/immediate r32/r64 cmp/test on STRAIGHT-LINE tier-1 paths as
// kind-26 records whose host lowering computes FULL architectural EFLAGS
// inline (region paths keep the lazy kinds 16/17 — see owcjitflags.c).
#include "blink/builtin.h"

#if defined(HAVE_JIT) && defined(OWC_JIT)

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "blink/alu.h"
#include "blink/bitscan.h"
#include "blink/bus.h"
#include "blink/endian.h"
#include "blink/flags.h"
#include "blink/machine.h"
#include "blink/modrm.h"
#include "blink/owcjit.h"
#include "blink/rde.h"
#include "blink/stats.h"

#define STATUS_FLAGS (CF | ZF | SF | OF | AF | PF)

// VEX-encoded instruction marker in rde — mirrors ssefloat.c's local define.
#define OWC_RDE_VEX (1ull << 59)

_Static_assert(offsetof(struct Machine, weg) == 24,
               "OJIT AluReg control-word ABI");
_Static_assert(offsetof(struct Machine, xmm) == 160,
               "OJIT XmmReg control-word ABI");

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

static bool AluMemLowerDisabled(void) {
  static int off = -1;
  if (off < 0) {
    const char *s = getenv("OWC_JIT_NO_ALU_MEM");
    off = s && *s && strcmp(s, "0") != 0;
  }
  return off;
}

static bool DivLowerDisabled(void) {
  static int off = -1;
  if (off < 0) {
    const char *s = getenv("OWC_JIT_NO_DIV_LOWER");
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
// Shared with the kind-15 region loop-back fallback in owcjit.c.
bool OwcJitEvalCc(u32 f, unsigned cc) {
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

// M3 fallback for kOwcJitKindXmmReg records: byte-exact match for the host
// v128 lowering AND blink's own helpers (integer lanes are two's-complement;
// float lanes are plain C IEEE arithmetic like ssefloat.c). See owcjit.h.
void OwcJitXmmRegLayout(struct Machine *m, u64 ctl, u64 a1, u64 a2) {
  unsigned dst = ctl >> 32 & 15;
  unsigned src = ctl >> 36 & 15;
  unsigned op = ctl >> 40 & 255;
  u8 *d = m->xmm[dst];
  u8 *s = m->xmm[src];
  unsigned i;
  (void)a1;
  (void)a2;
  if (op == 0) {  // mov128
    memmove(d, s, 16);
    return;
  }
  if (op >= 1 && op <= 4) {  // pand/por/pxor/pandn (bytewise)
    for (i = 0; i < 16; ++i) {
      switch (op) {
        case 1: d[i] = d[i] & s[i]; break;
        case 2: d[i] = d[i] | s[i]; break;
        case 3: d[i] = d[i] ^ s[i]; break;
        case 4: d[i] = ~d[i] & s[i]; break;  // x86 pandn: dst = ~dst & src
        default: __builtin_unreachable();
      }
    }
    return;
  }
  if (op >= 5 && op <= 18) {  // integer lane add/sub/cmpeq/cmpgt
    static const u8 kLaneLog2[] = {0, 1, 2, 3,   // padd b/w/d/q
                                   0, 1, 2, 3,   // psub b/w/d/q
                                   0, 1, 2,      // pcmpeq b/w/d
                                   0, 1, 2};     // pcmpgt b/w/d
    unsigned sel = op - 5;
    unsigned log2 = kLaneLog2[sel];
    unsigned width = 1u << log2;
    for (i = 0; i < 16; i += width) {
      u64 x = 0, y = 0, z;
      memcpy(&x, d + i, width);
      memcpy(&y, s + i, width);
      if (sel < 4) {
        z = x + y;
      } else if (sel < 8) {
        z = x - y;
      } else if (sel < 11) {
        z = x == y ? ~(u64)0 : 0;
      } else {
        // signed per-lane compare: sign-extend both to i64
        i64 sx = (i64)(x << (64 - 8 * width)) >> (64 - 8 * width);
        i64 sy = (i64)(y << (64 - 8 * width)) >> (64 - 8 * width);
        z = sx > sy ? ~(u64)0 : 0;
      }
      memcpy(d + i, &z, width);
    }
    return;
  }
  if (op >= 19 && op <= 26) {  // packed float/double add/sub/mul/div
    unsigned sel = (op - 19) >> 1;
    if ((op - 19) & 1) {  // pd
      double x[2], y[2];
      memcpy(x, d, 16);
      memcpy(y, s, 16);
      for (i = 0; i < 2; ++i) {
        switch (sel) {
          case 0: x[i] = x[i] + y[i]; break;
          case 1: x[i] = x[i] - y[i]; break;
          case 2: x[i] = x[i] * y[i]; break;
          case 3: x[i] = x[i] / y[i]; break;
          default: __builtin_unreachable();
        }
      }
      memcpy(d, x, 16);
    } else {  // ps
      float x[4], y[4];
      memcpy(x, d, 16);
      memcpy(y, s, 16);
      for (i = 0; i < 4; ++i) {
        switch (sel) {
          case 0: x[i] = x[i] + y[i]; break;
          case 1: x[i] = x[i] - y[i]; break;
          case 2: x[i] = x[i] * y[i]; break;
          case 3: x[i] = x[i] / y[i]; break;
          default: __builtin_unreachable();
        }
      }
      memcpy(d, x, 16);
    }
    return;
  }
  if (op >= 27 && op <= 30) {  // scalar double, lane 0, upper preserved
    double x, y;
    memcpy(&x, d, 8);
    memcpy(&y, s, 8);
    switch (op) {
      case 27: x = x + y; break;
      case 28: x = x - y; break;
      case 29: x = x * y; break;
      case 30: x = x / y; break;
      default: __builtin_unreachable();
    }
    memcpy(d, &x, 8);
    return;
  }
  if (op >= 31 && op <= 34) {  // scalar float, lane 0, upper preserved
    float x, y;
    memcpy(&x, d, 4);
    memcpy(&y, s, 4);
    switch (op) {
      case 31: x = x + y; break;
      case 32: x = x - y; break;
      case 33: x = x * y; break;
      case 34: x = x / y; break;
      default: __builtin_unreachable();
    }
    memcpy(d, &x, 4);
    return;
  }
}

// Decode (mop, Osz, Rep) into a kind-12 opsel and operand direction, or -1.
// Strictly SSE/SSE2 xmm forms: MMX aliases (missing 66 on the integer rows,
// plain 0x16F/0x17F) and scalar movs/movd forms are rejected.
static int XmmOpsel(u64 rde, bool *store_dir) {
  int mop = Mopcode(rde);
  unsigned rep = Rep(rde);
  bool osz = !!Osz(rde);
  *store_dir = false;
  switch (mop) {
    case 0x110:  // movups/movupd (F3/F2 are scalar movss/movsd: reject)
    case 0x128:  // movaps/movapd
      return rep ? -1 : 0;
    case 0x111:
    case 0x129:
      *store_dir = true;
      return rep ? -1 : 0;
    case 0x16F:  // 66=movdqa, F3=movdqu; plain is MMX movq
      return osz || rep == 3 ? 0 : -1;
    case 0x17F:
      *store_dir = true;
      return osz || rep == 3 ? 0 : -1;
    case 0x1DB: return osz && !rep ? 1 : -1;   // pand
    case 0x1EB: return osz && !rep ? 2 : -1;   // por
    case 0x1EF: return osz && !rep ? 3 : -1;   // pxor
    case 0x1DF: return osz && !rep ? 4 : -1;   // pandn
    case 0x1FC: return osz && !rep ? 5 : -1;   // paddb
    case 0x1FD: return osz && !rep ? 6 : -1;   // paddw
    case 0x1FE: return osz && !rep ? 7 : -1;   // paddd
    case 0x1D4: return osz && !rep ? 8 : -1;   // paddq
    case 0x1F8: return osz && !rep ? 9 : -1;   // psubb
    case 0x1F9: return osz && !rep ? 10 : -1;  // psubw
    case 0x1FA: return osz && !rep ? 11 : -1;  // psubd
    case 0x1FB: return osz && !rep ? 12 : -1;  // psubq
    case 0x174: return osz && !rep ? 13 : -1;  // pcmpeqb
    case 0x175: return osz && !rep ? 14 : -1;  // pcmpeqw
    case 0x176: return osz && !rep ? 15 : -1;  // pcmpeqd
    case 0x164: return osz && !rep ? 16 : -1;  // pcmpgtb
    case 0x165: return osz && !rep ? 17 : -1;  // pcmpgtw
    case 0x166: return osz && !rep ? 18 : -1;  // pcmpgtd
    case 0x158:  // add
    case 0x159:  // mul
    case 0x15C:  // sub
    case 0x15E: {  // div
      int f = mop == 0x158 ? 0 : mop == 0x15C ? 1 : mop == 0x159 ? 2 : 3;
      if (rep == 2) return 27 + f;             // sd
      if (rep == 3) return 31 + f;             // ss
      if (rep) return -1;
      return 19 + f * 2 + (osz ? 1 : 0);       // ps/pd
    }
    default:
      return -1;
  }
}

// SSE/SSE2 xmm reg-reg ops (no EFLAGS, no MXCSR sensitivity in blink's
// helpers) → kind-12 records the host lowers to v128 / scalar-float wasm.
static int TryAppendXmmReg(P, struct JitBlock *jb) {
  int opsel;
  bool store_dir;
  unsigned dst, src;
  u64 ctl;
  if (rde & OWC_RDE_VEX) return 0;
  if (!IsModrmRegister(rde)) return 0;
  if ((opsel = XmmOpsel(rde, &store_dir)) < 0) return 0;
  if (store_dir) {
    dst = RexbRm(rde);
    src = RexrReg(rde);
  } else {
    dst = RexrReg(rde);
    src = RexbRm(rde);
  }
  ctl = (u64)offsetof(struct Machine, xmm) | (u64)dst << 32 |
        (u64)src << 36 | (u64)opsel << 40;
  return OwcJitAppendRecordKind(jb, kOwcJitKindXmmReg, kOwcJitSigM3,
                                (void *)OwcJitXmmRegLayout, ctl, 0, 0)
             ? 1
             : -1;
}

// M3 fallback for kOwcJitKindLeaReg records: pure register effective-address
// arithmetic, no flags (long mode, 64-bit address size; RIP-relative forms
// are folded to kind 9 by the producer and never reach this helper).
void OwcJitLeaRegLayout(struct Machine *m, u64 ctl, u64 disp, u64 reserved) {
  unsigned dst = ctl >> 32 & 15;
  unsigned base = ctl >> 36 & 15;
  unsigned index = ctl >> 40 & 15;
  unsigned scale = ctl >> 44 & 3;
  bool wide = ctl >> 46 & 1;
  bool hasbase = ctl >> 47 & 1;
  u64 i = disp;
  (void)reserved;
  if (hasbase) i += Get64(m->weg[base]);
  if (index != 4) i += Get64(m->weg[index]) << scale;
  Put64(m->weg[dst], wide ? i : (u32)i);
}

// lea Gvqp,M — pure register arithmetic on the effective address (the
// address is never dereferenced), mirroring LoadEffectiveAddress() for the
// long-mode/64-bit-eamode forms. RIP-relative leas bake the (statically
// known) next-ip + disp value into a kind-9 mov-imm record; SMC on the page
// already invalidates the block, so the baked constant cannot go stale.
static int TryAppendLea(P, struct JitBlock *jb) {
  unsigned dst, base = 0, index = 4, scale = 0;
  bool hasbase = false;
  u64 ctl, val;
  bool wide;
  if (Mopcode(rde) != 0x08D) return 0;
  if (IsModrmRegister(rde)) return 0;  // #UD form; keep it generic
  if (Eamode(rde) != XED_MODE_LONG) return 0;
  dst = RexrReg(rde);
  wide = !!Rexw(rde);
  if (IsRipRelative(rde)) {
    // AddPath records run after GeneralDispatch advanced m->ip past this
    // op, so m->ip is exactly the successor address LEA adds disp to.
    val = m->ip + disp;
    ctl = (u64)offsetof(struct Machine, weg) | (u64)dst << 32 |
          (u64)wide << 43;
    return OwcJitAppendRecordKind(jb, kOwcJitKindMovImm, kOwcJitSigM3,
                                  (void *)OwcJitMovImmLayout, ctl,
                                  wide ? val : (u32)val, 0)
               ? 1
               : -1;
  }
  if (!SibExists(rde)) {
    base = RexbRm(rde);
    hasbase = true;
  } else {
    if (SibHasBase(rde)) {
      base = RexbBase(rde);
      hasbase = true;
    }
    if (SibHasIndex(rde)) index = Rexx(rde) << 3 | SibIndex(rde);
    scale = SibScale(rde);
  }
  ctl = (u64)offsetof(struct Machine, weg) | (u64)dst << 32 |
        (u64)base << 36 | (u64)index << 40 | (u64)scale << 44 |
        (u64)wide << 46 | (u64)hasbase << 47;
  return OwcJitAppendRecordKind(jb, kOwcJitKindLeaReg, kOwcJitSigM3,
                                (void *)OwcJitLeaRegLayout, ctl, (u64)disp, 0)
             ? 1
             : -1;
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

// kind-21 fallback: execute one bitscan exactly like machine.c's handlers.
// sel 0/1 (bsf/bsr): ZF = !x; dst written only when x != 0 (a zero source
// preserves the destination, r32 upper half included). sel 2/3 (rep forms):
// r = x ? scan(x) : width; CF = !x; ZF = !r; dst always written. All other
// flags (and the lazy parity byte) are untouched.
void OwcJitBitscanLayout(struct Machine *m, u64 ctl, u64 flags_off,
                         u64 reserved) {
  unsigned dst = ctl >> 32 & 15;
  unsigned src = ctl >> 36 & 15;
  unsigned sel = ctl >> 40 & 3;
  bool wide = ctl >> 43 & 1;
  u64 x = wide ? Get64(m->weg[src]) : Get32(m->weg[src]);
  u64 r;
  (void)flags_off;
  (void)reserved;
  if (sel & 2) {
    r = x ? (sel & 1 ? (u64)bsr(x) : (u64)bsf(x)) : (wide ? 64 : 32);
    m->flags = SetFlag(m->flags, FLAGS_CF, !x);
    m->flags = SetFlag(m->flags, FLAGS_ZF, !r);
    Put64(m->weg[dst], wide ? r : (u32)r);
  } else {
    m->flags = SetFlag(m->flags, FLAGS_ZF, !x);
    if (x) {
      r = sel & 1 ? (u64)bsr(x) : (u64)bsf(x);
      Put64(m->weg[dst], wide ? r : (u32)r);
    }
  }
}

// bsf/bsr/tzcnt (0F BC / 0F BD, reg-direct r32/r64 — the Osz gate in
// OwcJitTryAppendAluReg already excluded the 16-bit forms). No flag-liveness
// gate: the record writes ZF (and CF for the rep forms) inline, exactly the
// bits the interpreter writes, so it is unconditionally exact. bun-class
// allocators spin on bsf (measured 812M calls in a pathological trace), and
// the ZF is typically consumed by the following jz — a dead-flag gate would
// leave most of those unlowered.
static int TryAppendBitscan(P, struct JitBlock *jb) {
  unsigned sel;
  u64 ctl;
  int mop = Mopcode(rde);
  if (mop != 0x1BC && mop != 0x1BD) return 0;
  if (!IsModrmRegister(rde)) return 0;
  sel = (unsigned)(mop & 1) | (Rep(rde) == 3 ? 2 : 0);
  // The record recomputes exactly the flag bits it writes; prior stale
  // bits (from flag-dead lowerings) keep their staleness.
  jb->owc_flags_stale &= ~(u32)(sel & 2 ? CF | ZF : ZF);
  ctl = (u64)offsetof(struct Machine, weg) | (u64)RexrReg(rde) << 32 |
        (u64)RexbRm(rde) << 36 | (u64)sel << 40 | (u64)!!Rexw(rde) << 43;
  return OwcJitAppendRecordKind(jb, kOwcJitKindBitscan, kOwcJitSigM3,
                                (void *)OwcJitBitscanLayout, ctl,
                                (u64)offsetof(struct Machine, flags), 0)
             ? 1
             : -1;
}

// grp3 lowering (kind 27): the sub-ops dynamic profiling paid for —
// byte test-imm (0xA8 accumulator plus 0xF6 reg 0/1: the latter accounts for
// 1.2M calls / 60% of compute_mix's generic records, while A8 appears once per
// compute_sse phased-loop iteration), and r32/r64 not/neg (0xF7 reg 2/3,
// ~310K in busybox). These record on tier-1 AND region paths.
// The v test-imm form (0xF7 reg 0/1) lowers as kind 26; div/idiv (82
// dynamic calls in compute_mix) and the widening mul/imul forms (~22K)
// stay generic — not worth the #DE fast-path plumbing at that heat.
static int TryAppendGrp3(P, struct JitBlock *jb) {
  int mop = Mopcode(rde);
  unsigned sub, loc, wlog;
  bool hasimm;
  u64 ctl, imm;
  if (mop == 0x0A8) {
    static int disabled = -1;
    if (disabled < 0) disabled = getenv("OWC_JIT_A8_DISABLE") != NULL;
    if (disabled) return 0;
    // Accumulator-special `test al,imm8`: no ModRM byte. Reuse the exact
    // kind-27 byte-test layout with AL's byte locator.
    sub = 0;
    loc = kByteReg[0];
    wlog = 0;
    hasimm = true;
    goto Record;
  }
  if (mop != 0x0F6 && mop != 0x0F7) return 0;
  if (!IsModrmRegister(rde)) return 0;
  sub = ModrmReg(rde);
  if (mop == 0x0F6) {
    if (sub > 1) return 0;  // byte not/neg/mul/div: profiled cold
    loc = kByteReg[RexRexb(rde)];
    wlog = 0;
    hasimm = true;
  } else {
    if (sub <= 1 || sub > 3) return 0;  // test → kind 26; mul/div generic
    loc = RexbRm(rde);
    wlog = Rexw(rde) ? 3 : 2;
    hasimm = false;
  }
Record:
  // test/neg recompute every status flag exactly; not writes none (its
  // stale mask is untouched, like any no-flags op).
  if (sub != 2) jb->owc_flags_stale &= ~(u32)STATUS_FLAGS;
  imm = hasimm ? uimm0 : 0;
  ctl = (u64)offsetof(struct Machine, weg) | (u64)loc << 32 |
        (u64)sub << 40 | (u64)wlog << 44 | (u64)hasimm << 46;
  return OwcJitAppendRecordKind(jb, kOwcJitKindGrp3, kOwcJitSigM3,
                                (void *)OwcJitGrp3Layout, ctl, imm,
                                (u64)offsetof(struct Machine, flags))
             ? 1
             : -1;
}

// Unsigned divq r64: the host can use wasm i64.div_u when the live
// high dividend is zero and the divisor is nonzero. The layout helper owns
// every other case, including both architectural #DE conditions.
static int TryAppendDivqReg(P, struct JitBlock *jb) {
  u64 ctl;
  unsigned src;
  if (DivLowerDisabled()) return 0;
  if (Mopcode(rde) != 0x0F7 || ModrmReg(rde) != 6) return 0;
  if (!IsModrmRegister(rde) || !Rexw(rde) || Osz(rde)) return 0;
  src = RexbRm(rde);
  // The host fast arm requires RDX==0 and divisor!=0. A divisor sourced
  // from RDX can never satisfy both predicates, so leave it generic.
  if (src == 2) return 0;
  ctl = (u64)offsetof(struct Machine, weg) | (u64)src << 32;
  return OwcJitAppendRecordKind(jb, kOwcJitKindDivqReg, kOwcJitSigM3,
                                (void *)OwcJitDivqRegLayout, ctl, 0, 0)
             ? 1
             : -1;
}

// Tier-1 eager-flags cmp/test (kind 26): register/immediate r32/r64 forms
// on STRAIGHT-LINE paths only. Region paths return 0 here — the lazy kinds
// 16/17 (owcjitflags.c) own cmp/test inside regions, where the loop back
// edge compiles to a direct operand compare instead of any flag bits. The
// host lowering writes the FULL architectural flag state (CF/ZF/SF/OF/AF +
// the lazy parity byte) exactly like kAlu[ALU_SUB]/kAlu[ALU_AND], so no
// flag-liveness gate is needed and OWC_JIT_VERIFY stays exact. The carried
// fallbacks are the kind-16/17 layout helpers (they ignore args[2], which
// here carries offsetof(Machine, flags) for the host).
static int TryAppendCmpTest(P, struct JitBlock *jb) {
  bool hasimm;
  int t;
  unsigned dst, src;
  u64 ctl, imm;
  void *fn;
  if (m->path.region) return 0;
  switch (Mopcode(rde)) {
    case 0x039:  // cmp rm,r
      if (!IsModrmRegister(rde)) return 0;
      t = ALU_SUB;
      dst = RexbRm(rde);
      src = RexrReg(rde);
      hasimm = false;
      break;
    case 0x03B:  // cmp r,rm
      if (!IsModrmRegister(rde)) return 0;
      t = ALU_SUB;
      dst = RexrReg(rde);
      src = RexbRm(rde);
      hasimm = false;
      break;
    case 0x03D:  // cmp rax,imm
      t = ALU_SUB;
      dst = 0;
      src = 15;
      hasimm = true;
      break;
    case 0x085:  // test rm,r
      if (!IsModrmRegister(rde)) return 0;
      t = ALU_AND;
      dst = RexbRm(rde);
      src = RexrReg(rde);
      hasimm = false;
      break;
    case 0x0A9:  // test rax,imm
      t = ALU_AND;
      dst = 0;
      src = 15;
      hasimm = true;
      break;
    case 0x081:  // alu rm,imm group: only the cmp row lowers here
    case 0x083:
      if (!IsModrmRegister(rde) || ModrmReg(rde) != ALU_CMP) return 0;
      t = ALU_SUB;
      dst = RexbRm(rde);
      src = 15;
      hasimm = true;
      break;
    case 0x0F7:  // grp3: test rm,imm (reg-fields 0/1); rest is kind 27
      if (!IsModrmRegister(rde) || ModrmReg(rde) > 1) return 0;
      t = ALU_AND;
      dst = RexbRm(rde);
      src = 15;
      hasimm = true;
      break;
    default:
      return 0;
  }
  // The record recomputes every status flag exactly, mirroring the generic
  // handler's effect on the stale mask.
  jb->owc_flags_stale &= ~(u32)STATUS_FLAGS;
  imm = hasimm ? uimm0 : 0;
  ctl = (u64)offsetof(struct Machine, weg) | (u64)dst << 32 |
        (u64)src << 36 | (u64)t << 40 | (u64)!!Rexw(rde) << 43 |
        (u64)hasimm << 44;
  fn = t == ALU_SUB ? (void *)OwcJitCmpRegLayout : (void *)OwcJitTestRegLayout;
  return OwcJitAppendRecordKind(jb, kOwcJitKindCmpTestEager, kOwcJitSigM3, fn,
                                ctl, imm,
                                (u64)offsetof(struct Machine, flags))
             ? 1
             : -1;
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

// Architectural nops append NOTHING: the op body is empty, so no record is
// emitted at all (dynamic profiling: nop was 7.4% of esbuild's generic
// helper calls, each a call_indirect into an empty function). This is safe
// because AddPath_StartOp carries ALL of the per-op IP bookkeeping
// (AddIp/SkewIp records or pure skew accumulation) before the body record
// would be appended, and a nop touches no register, no flag, no memory
// (m->reserving stays false, so no EndOp record is owed either). Covered
// forms, mirroring machine.c's dispatch exactly:
//   0x090 nop           — minus xchg-r8 (Rexb) and pause (REP);
//                         66-prefixed 0x90 (xchg ax,ax) is still a nop
//   0x11F nopEv (0F1F)  — minus blink's bofram (mod/reg/rm 0105) and
//                         binbase (0007/0107/0207) magic forms
//   0x10D, 0x118-0x11E  — OpHintNopEv rows (empty handler)
// Returns 1 to report "appended successfully" with zero records.
static int TryAppendNop(P) {
  switch (Mopcode(rde)) {
    case 0x090:
      return !Rexb(rde) && Rep(rde) != 3 ? 1 : 0;
    case 0x11F:
      switch (ModrmMod(rde) << 6 | ModrmReg(rde) << 3 | ModrmRm(rde)) {
        case 0105:  // OpBofram
        case 0007:  // OpBinbase
        case 0107:
        case 0207:
          return 0;
        default:
          return 1;
      }
    case 0x10D:
    case 0x118:
    case 0x119:
    case 0x11A:
    case 0x11B:
    case 0x11C:
    case 0x11D:
    case 0x11E:
      return 1;
    default:
      return 0;
  }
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
  if (Mode(rde) != XED_MODE_LONG || Lock(rde)) return 0;
  // nops first (they carry 66/F2/F3 prefixes of their own, so they must
  // precede the Osz gate) — an elided nop emits no record at all.
  if ((shifted = TryAppendNop(A))) return shifted;
  // xmm ops interpret 66/F2/F3 prefixes themselves, so they are tried
  // before the Osz gate that protects the 16-bit GPR forms below.
  if ((shifted = TryAppendXmmReg(A, jb))) return shifted;
  if ((shifted = TryAppendDivqReg(A, jb))) return shifted;
  if (Osz(rde)) return 0;
  if ((shifted = TryAppendShiftReg(A, jb))) return shifted;
  if ((shifted = TryAppendLea(A, jb))) return shifted;
  if ((shifted = TryAppendMovImm(A, jb))) return shifted;
  if ((shifted = TryAppendImulReg(A, jb))) return shifted;
  if ((shifted = TryAppendCmovReg(A, jb))) return shifted;
  if ((shifted = TryAppendBitscan(A, jb))) return shifted;
  if ((shifted = TryAppendCmpTest(A, jb))) return shifted;
  if ((shifted = TryAppendGrp3(A, jb))) return shifted;
  // First memory-ALU tranche: the compute_mix-dominant flag-dead
  // add r32/r64,[base+index*scale+disp]. The host can reuse its guarded-load
  // body, while the carried OwcOpAluRegRmJust keeps old-host execution exact.
  if (Mopcode(rde) == 0x003 && !IsModrmRegister(rde) &&
      Eamode(rde) == XED_MODE_LONG && !Sego(rde) && !IsRipRelative(rde) &&
      !AluMemLowerDisabled()) {
    clob = GetFlagClobbers(rde) & STATUS_FLAGS;
    if (GetNeededFlags(m, m->ip, clob) != 0) return 0;
    shifted = OwcJitAppendAluMem(jb, (void *)OwcOpAluRegRmJust, rde, disp,
                                 uimm0);
    if (shifted > 0) jb->owc_flags_stale |= (u32)clob;
    return shifted;
  }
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
