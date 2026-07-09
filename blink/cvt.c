/*-*- mode:c;indent-tabs-mode:nil;c-basic-offset:2;tab-width:8;coding:utf-8 -*-│
│ vi: set et ft=c ts=2 sts=2 sw=2 fenc=utf-8                               :vi │
╞══════════════════════════════════════════════════════════════════════════════╡
│ Copyright 2022 Justine Alexandra Roberts Tunney                              │
│                                                                              │
│ Permission to use, copy, modify, and/or distribute this software for         │
│ any purpose with or without fee is hereby granted, provided that the         │
│ above copyright notice and this permission notice appear in all copies.      │
│                                                                              │
│ THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL                │
│ WARRANTIES WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED                │
│ WARRANTIES OF MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE             │
│ AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL         │
│ DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR        │
│ PROFITS, WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER               │
│ TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE OR             │
│ PERFORMANCE OF THIS SOFTWARE.                                                │
╚─────────────────────────────────────────────────────────────────────────────*/
#include <math.h>
#include <string.h>

#include "blink/builtin.h"
#include "blink/bus.h"
#include "blink/endian.h"
#include "blink/fpu.h"
#include "blink/machine.h"
#include "blink/macros.h"
#include "blink/modrm.h"
#include "blink/pun.h"
#include "blink/stats.h"

#define RDE_VEX (1ull << 59)

#define kOpCvt0f2a  0
#define kOpCvtt0f2c 4
#define kOpCvt0f2d  8
#define kOpCvt0f5a  12
#define kOpCvt0f5b  16
#define kOpCvt0fE6  20

static double SseRoundDouble(struct Machine *m, double x) {
  switch ((m->mxcsr & kMxcsrRc) >> 13) {
    case 0:
      return rint(x);
    case 1:
      return floor(x);
    case 2:
      return ceil(x);
    case 3:
      return trunc(x);
    default:
      __builtin_unreachable();
  }
}

static void GetAvxReg(struct Machine *m, int reg, bool ymm, u8 p[32]) {
  memcpy(p, m->xmm[reg], 16);
  if (ymm) {
    memcpy(p + 16, m->ymmh[reg], 16);
  } else {
    memset(p + 16, 0, 16);
  }
}

static void PutAvxReg(struct Machine *m, int reg, bool ymm, const u8 p[32]) {
  memcpy(m->xmm[reg], p, 16);
  if (ymm) {
    memcpy(m->ymmh[reg], p + 16, 16);
  } else {
    memset(m->ymmh[reg], 0, 16);
  }
}

static void GetAvxRmN(P, u8 p[32], size_t n) {
  if (IsModrmRegister(rde)) {
    GetAvxReg(m, RexbRm(rde), Ymm(rde), p);
  } else {
    memcpy(p, ComputeReserveAddressRead(A, n), n);
    if (n < 32) memset(p + n, 0, 32 - n);
  }
}

static void OpGdqpWssCvttss2si(P) {
  i64 n;
  union FloatPun f;
  f.i = Read32(GetModrmRegisterXmmPointerRead4(A));
  n = f.f;
  if (!Rexw(rde)) n &= 0xffffffff;
  Put64(RegRexrReg(m, rde), n);
}

static void OpGdqpWsdCvttsd2si(P) {
  i64 n;
  union DoublePun d;
  d.i = Read64(GetModrmRegisterXmmPointerRead8(A));
  n = d.f;
  if (!Rexw(rde)) n &= 0xffffffff;
  Put64(RegRexrReg(m, rde), n);
}

static void OpGdqpWssCvtss2si(P) {
  i64 n;
  union FloatPun f;
  f.i = Read32(GetModrmRegisterXmmPointerRead4(A));
  n = rintf(f.f);
  if (!Rexw(rde)) n &= 0xffffffff;
  Put64(RegRexrReg(m, rde), n);
}

static void OpGdqpWsdCvtsd2si(P) {
  i64 n;
  union DoublePun d;
  d.i = Read64(GetModrmRegisterXmmPointerRead8(A));
  n = SseRoundDouble(m, d.f);
  if (!Rexw(rde)) n &= 0xffffffff;
  Put64(RegRexrReg(m, rde), n);
}

static void OpVssEdqpCvtsi2ss(P) {
  u8 x[32];
  union FloatPun f;
  if (Rexw(rde)) {
    i64 n = Read64(GetModrmRegisterWordPointerRead8(A));
    f.f = n;
    if (rde & RDE_VEX) {
      GetAvxReg(m, Vreg(rde), false, x);
      Put32(x, f.i);
      PutAvxReg(m, RexrReg(rde), false, x);
      return;
    }
    Put32(XmmRexrReg(m, rde), f.i);
    if (IsMakingPath(m)) {
      Jitter(A,
             "z3B"    // res0 = GetRegOrMem[force64bit](RexbRm)
             "a2i"    // arg2 = RexrReg(rde)
             "s0a1="  // arg1 = machine
             "t"      // arg0 = res0
             "m",     // call function (d1)
             RexrReg(rde), Int64ToFloat);
    }
  } else {
    i32 n = Read32(GetModrmRegisterWordPointerRead4(A));
    f.f = n;
    if (rde & RDE_VEX) {
      GetAvxReg(m, Vreg(rde), false, x);
      Put32(x, f.i);
      PutAvxReg(m, RexrReg(rde), false, x);
      return;
    }
    Put32(XmmRexrReg(m, rde), f.i);
    if (IsMakingPath(m)) {
      Jitter(A,
             "z2B"    // res0 = GetRegOrMem[force32bit](RexbRm)
             "a2i"    // arg2 = RexrReg(rde)
             "s0a1="  // arg1 = machine
             "t"      // arg0 = res0
             "m",     // call function (d1)
             RexrReg(rde), Int32ToFloat);
    }
  }
}

static void OpVsdEdqpCvtsi2sd(P) {
  u8 x[32];
  union DoublePun d;
  if (Rexw(rde)) {
    d.f = (i64)Read64(GetModrmRegisterWordPointerRead8(A));
    if (rde & RDE_VEX) {
      GetAvxReg(m, Vreg(rde), false, x);
      Put64(x, d.i);
      PutAvxReg(m, RexrReg(rde), false, x);
      return;
    }
    Put64(XmmRexrReg(m, rde), d.i);
    if (IsMakingPath(m)) {
      Jitter(A,
             "z3B"    // res0 = GetRegOrMem[force64bit](RexbRm)
             "a2i"    // arg2 = RexrReg(rde)
             "s0a1="  // arg1 = machine
             "t"      // arg0 = res0
             "m",     // call function (d1)
             RexrReg(rde), Int64ToDouble);
    }
  } else {
    d.f = (i32)Read32(GetModrmRegisterWordPointerRead4(A));
    if (rde & RDE_VEX) {
      GetAvxReg(m, Vreg(rde), false, x);
      Put64(x, d.i);
      PutAvxReg(m, RexrReg(rde), false, x);
      return;
    }
    Put64(XmmRexrReg(m, rde), d.i);
    if (IsMakingPath(m)) {
      Jitter(A,
             "z2B"    // res0 = GetRegOrMem[force32bit](RexbRm)
             "a2i"    // arg2 = RexrReg(rde)
             "s0a1="  // arg1 = machine
             "t"      // arg0 = res0
             "m",     // call function (d1)
             RexrReg(rde), Int32ToDouble);
    }
  }
}

static void OpVpsQpiCvtpi2ps(P) {
  u8 *p;
  i32 i[2];
  union FloatPun f[2];
  p = GetModrmRegisterMmPointerRead8(A);
  i[0] = Read32(p + 0);
  i[1] = Read32(p + 4);
  f[0].f = i[0];
  f[1].f = i[1];
  Put32(XmmRexrReg(m, rde) + 0, f[0].i);
  Put32(XmmRexrReg(m, rde) + 4, f[1].i);
}

static void OpVpdQpiCvtpi2pd(P) {
  u8 *p;
  i32 n[2];
  union DoublePun f[2];
  p = GetModrmRegisterMmPointerRead8(A);
  n[0] = Read32(p + 0);
  n[1] = Read32(p + 4);
  f[0].f = n[0];
  f[1].f = n[1];
  Put64(XmmRexrReg(m, rde) + 0, f[0].i);
  Put64(XmmRexrReg(m, rde) + 8, f[1].i);
}

static void OpPpiWpsqCvtps2pi(P) {
  u8 *p;
  unsigned i;
  i32 n[2];
  union FloatPun f[2];
  p = GetModrmRegisterXmmPointerRead8(A);
  f[0].i = Read32(p + 0 * 4);
  f[1].i = Read32(p + 1 * 4);
  switch ((m->mxcsr & kMxcsrRc) >> 13) {
    case 0:
      for (i = 0; i < 2; ++i) n[i] = rintf(f[i].f);
      break;
    case 1:
      for (i = 0; i < 2; ++i) n[i] = floorf(f[i].f);
      break;
    case 2:
      for (i = 0; i < 2; ++i) n[i] = ceilf(f[i].f);
      break;
    case 3:
      for (i = 0; i < 2; ++i) n[i] = truncf(f[i].f);
      break;
    default:
      __builtin_unreachable();
  }
  Put32(MmReg(m, rde) + 0, n[0]);
  Put32(MmReg(m, rde) + 4, n[1]);
}

static void OpPpiWpsqCvttps2pi(P) {
  u8 *p;
  i32 n[2];
  union FloatPun f[2];
  p = GetModrmRegisterXmmPointerRead8(A);
  f[0].i = Read32(p + 0);
  f[1].i = Read32(p + 4);
  n[0] = f[0].f;
  n[1] = f[1].f;
  Put32(MmReg(m, rde) + 0, n[0]);
  Put32(MmReg(m, rde) + 4, n[1]);
}

static void OpPpiWpdCvtpd2pi(P) {
  u8 *p;
  unsigned i;
  i32 n[2];
  union DoublePun d[2];
  p = GetModrmRegisterXmmPointerRead16(A);
  d[0].i = Read64(p + 0);
  d[1].i = Read64(p + 8);
  for (i = 0; i < 2; ++i) n[i] = SseRoundDouble(m, d[i].f);
  Put32(MmReg(m, rde) + 0, n[0]);
  Put32(MmReg(m, rde) + 4, n[1]);
}

static void OpPpiWpdCvttpd2pi(P) {
  u8 *p;
  i32 n[2];
  union DoublePun d[2];
  p = GetModrmRegisterXmmPointerRead16(A);
  d[0].i = Read64(p + 0);
  d[1].i = Read64(p + 8);
  n[0] = d[0].f;
  n[1] = d[1].f;
  Put32(MmReg(m, rde) + 0, n[0]);
  Put32(MmReg(m, rde) + 4, n[1]);
}

static void OpVpdWpsCvtps2pd(P) {
  u8 *p, x[32], y[32];
  unsigned i, n;
  union FloatPun f[4];
  union DoublePun d[4];
  if (rde & RDE_VEX) {
    n = Ymm(rde) ? 4 : 2;
    GetAvxRmN(A, x, n * 4);
    memset(y, 0, sizeof(y));
    for (i = 0; i < n; ++i) {
      f[i].i = Read32(x + i * 4);
      d[i].f = f[i].f;
      Put64(y + i * 8, d[i].i);
    }
    PutAvxReg(m, RexrReg(rde), Ymm(rde), y);
    return;
  }
  p = GetModrmRegisterXmmPointerRead8(A);
  f[0].i = Read32(p + 0);
  f[1].i = Read32(p + 4);
  d[0].f = f[0].f;
  d[1].f = f[1].f;
  Put64(XmmRexrReg(m, rde) + 0, d[0].i);
  Put64(XmmRexrReg(m, rde) + 8, d[1].i);
}

static void OpVpsWpdCvtpd2ps(P) {
  u8 *p, x[32], y[32];
  unsigned i, n;
  union FloatPun f[4];
  union DoublePun d[4];
  if (rde & RDE_VEX) {
    n = Ymm(rde) ? 4 : 2;
    GetAvxRmN(A, x, n * 8);
    memset(y, 0, sizeof(y));
    for (i = 0; i < n; ++i) {
      d[i].i = Read64(x + i * 8);
      f[i].f = d[i].f;
      Put32(y + i * 4, f[i].i);
    }
    PutAvxReg(m, RexrReg(rde), false, y);
    return;
  }
  p = GetModrmRegisterXmmPointerRead16(A);
  d[0].i = Read64(p + 0);
  d[1].i = Read64(p + 8);
  f[0].f = d[0].f;
  f[1].f = d[1].f;
  Put32(XmmRexrReg(m, rde) + 0, f[0].i);
  Put32(XmmRexrReg(m, rde) + 4, f[1].i);
}

static void OpVssWsdCvtsd2ss(P) {
  u8 x[32];
  union FloatPun f;
  union DoublePun d;
  d.i = Read64(GetModrmRegisterXmmPointerRead8(A));
  f.f = d.f;
  if (rde & RDE_VEX) {
    GetAvxReg(m, Vreg(rde), false, x);
    Put32(x, f.i);
    PutAvxReg(m, RexrReg(rde), false, x);
    return;
  }
  Put32(XmmRexrReg(m, rde), f.i);
}

static void OpVsdWssCvtss2sd(P) {
  u8 x[32];
  union FloatPun f;
  union DoublePun d;
  f.i = Read32(GetModrmRegisterXmmPointerRead4(A));
  d.f = f.f;
  if (rde & RDE_VEX) {
    GetAvxReg(m, Vreg(rde), false, x);
    Put64(x, d.i);
    PutAvxReg(m, RexrReg(rde), false, x);
    return;
  }
  Put64(XmmRexrReg(m, rde), d.i);
}

static void OpVpsWdqCvtdq2ps(P) {
  u8 *p, x[32], y[32];
  unsigned i, n;
  i32 a[8];
  union FloatPun f[8];
  if (rde & RDE_VEX) {
    n = Ymm(rde) ? 8 : 4;
    GetAvxRmN(A, x, n * 4);
    for (i = 0; i < n; ++i) {
      a[i] = Read32(x + i * 4);
      f[i].f = a[i];
      Put32(y + i * 4, f[i].i);
    }
    PutAvxReg(m, RexrReg(rde), Ymm(rde), y);
    return;
  }
  p = GetModrmRegisterXmmPointerRead16(A);
  a[0] = Read32(p + 0 * 4);
  a[1] = Read32(p + 1 * 4);
  a[2] = Read32(p + 2 * 4);
  a[3] = Read32(p + 3 * 4);
  f[0].f = a[0];
  f[1].f = a[1];
  f[2].f = a[2];
  f[3].f = a[3];
  Put32(XmmRexrReg(m, rde) + 0 * 4, f[0].i);
  Put32(XmmRexrReg(m, rde) + 1 * 4, f[1].i);
  Put32(XmmRexrReg(m, rde) + 2 * 4, f[2].i);
  Put32(XmmRexrReg(m, rde) + 3 * 4, f[3].i);
}

static void OpVpdWdqCvtdq2pd(P) {
  u8 *p, x[32], y[32];
  unsigned i, n;
  i32 a[4];
  union DoublePun d[4];
  if (rde & RDE_VEX) {
    n = Ymm(rde) ? 4 : 2;
    GetAvxRmN(A, x, n * 4);
    memset(y, 0, sizeof(y));
    for (i = 0; i < n; ++i) {
      a[i] = Read32(x + i * 4);
      d[i].f = a[i];
      Put64(y + i * 8, d[i].i);
    }
    PutAvxReg(m, RexrReg(rde), Ymm(rde), y);
    return;
  }
  p = GetModrmRegisterXmmPointerRead8(A);
  a[0] = Read32(p + 0 * 4);
  a[1] = Read32(p + 1 * 4);
  d[0].f = a[0];
  d[1].f = a[1];
  Put64(XmmRexrReg(m, rde) + 0, d[0].i);
  Put64(XmmRexrReg(m, rde) + 8, d[1].i);
}

static void OpVdqWpsCvttps2dq(P) {
  u8 *p, x[32], y[32];
  unsigned i, n;
  i32 a[8];
  union FloatPun f[8];
  if (rde & RDE_VEX) {
    n = Ymm(rde) ? 8 : 4;
    GetAvxRmN(A, x, n * 4);
    for (i = 0; i < n; ++i) {
      f[i].i = Read32(x + i * 4);
      a[i] = f[i].f;
      Put32(y + i * 4, a[i]);
    }
    PutAvxReg(m, RexrReg(rde), Ymm(rde), y);
    return;
  }
  p = GetModrmRegisterXmmPointerRead16(A);
  f[0].i = Read32(p + 0 * 4);
  f[1].i = Read32(p + 1 * 4);
  f[2].i = Read32(p + 2 * 4);
  f[3].i = Read32(p + 3 * 4);
  a[0] = f[0].f;
  a[1] = f[1].f;
  a[2] = f[2].f;
  a[3] = f[3].f;
  Put32(XmmRexrReg(m, rde) + 0 * 4, a[0]);
  Put32(XmmRexrReg(m, rde) + 1 * 4, a[1]);
  Put32(XmmRexrReg(m, rde) + 2 * 4, a[2]);
  Put32(XmmRexrReg(m, rde) + 3 * 4, a[3]);
}

static void OpVdqWpsCvtps2dq(P) {
  u8 *p, x[32], y[32];
  unsigned i, n;
  i32 a[8];
  union FloatPun f[8];
  if (rde & RDE_VEX) {
    n = Ymm(rde) ? 8 : 4;
    GetAvxRmN(A, x, n * 4);
    for (i = 0; i < n; ++i) f[i].i = Read32(x + i * 4);
    switch ((m->mxcsr & kMxcsrRc) >> 13) {
      case 0:
        for (i = 0; i < n; ++i) a[i] = rintf(f[i].f);
        break;
      case 1:
        for (i = 0; i < n; ++i) a[i] = floorf(f[i].f);
        break;
      case 2:
        for (i = 0; i < n; ++i) a[i] = ceilf(f[i].f);
        break;
      case 3:
        for (i = 0; i < n; ++i) a[i] = truncf(f[i].f);
        break;
      default:
        __builtin_unreachable();
    }
    for (i = 0; i < n; ++i) Put32(y + i * 4, a[i]);
    PutAvxReg(m, RexrReg(rde), Ymm(rde), y);
    return;
  }
  p = GetModrmRegisterXmmPointerRead16(A);
  f[0].i = Read32(p + 0 * 4);
  f[1].i = Read32(p + 1 * 4);
  f[2].i = Read32(p + 2 * 4);
  f[3].i = Read32(p + 3 * 4);
  switch ((m->mxcsr & kMxcsrRc) >> 13) {
    case 0:
      for (i = 0; i < 4; ++i) a[i] = rintf(f[i].f);
      break;
    case 1:
      for (i = 0; i < 4; ++i) a[i] = floorf(f[i].f);
      break;
    case 2:
      for (i = 0; i < 4; ++i) a[i] = ceilf(f[i].f);
      break;
    case 3:
      for (i = 0; i < 4; ++i) a[i] = truncf(f[i].f);
      break;
    default:
      __builtin_unreachable();
  }
  Put32(XmmRexrReg(m, rde) + 0 * 4, a[0]);
  Put32(XmmRexrReg(m, rde) + 1 * 4, a[1]);
  Put32(XmmRexrReg(m, rde) + 2 * 4, a[2]);
  Put32(XmmRexrReg(m, rde) + 3 * 4, a[3]);
}

static void OpVdqWpdCvttpd2dq(P) {
  u8 *p, x[32], y[32];
  unsigned i, n;
  i32 a[4];
  union DoublePun d[4];
  if (rde & RDE_VEX) {
    n = Ymm(rde) ? 4 : 2;
    GetAvxRmN(A, x, n * 8);
    memset(y, 0, sizeof(y));
    for (i = 0; i < n; ++i) {
      d[i].i = Read64(x + i * 8);
      a[i] = d[i].f;
      Put32(y + i * 4, a[i]);
    }
    PutAvxReg(m, RexrReg(rde), false, y);
    return;
  }
  p = GetModrmRegisterXmmPointerRead16(A);
  d[0].i = Read64(p + 0);
  d[1].i = Read64(p + 8);
  a[0] = d[0].f;
  a[1] = d[1].f;
  Put32(XmmRexrReg(m, rde) + 0, a[0]);
  Put32(XmmRexrReg(m, rde) + 4, a[1]);
}

static void OpVdqWpdCvtpd2dq(P) {
  u8 *p, x[32], y[32];
  i32 a[4];
  unsigned i, n;
  union DoublePun d[4];
  if (rde & RDE_VEX) {
    n = Ymm(rde) ? 4 : 2;
    GetAvxRmN(A, x, n * 8);
    memset(y, 0, sizeof(y));
    for (i = 0; i < n; ++i) {
      d[i].i = Read64(x + i * 8);
      a[i] = SseRoundDouble(m, d[i].f);
      Put32(y + i * 4, a[i]);
    }
    PutAvxReg(m, RexrReg(rde), false, y);
    return;
  }
  p = GetModrmRegisterXmmPointerRead16(A);
  d[0].i = Read64(p + 0);
  d[1].i = Read64(p + 8);
  for (i = 0; i < 2; ++i) a[i] = SseRoundDouble(m, d[i].f);
  Put32(XmmRexrReg(m, rde) + 0, a[0]);
  Put32(XmmRexrReg(m, rde) + 4, a[1]);
}

static void OpCvt(P, unsigned long op) {
  IGNORE_RACES_START();
  switch (op | Rep(rde) | Osz(rde)) {
    case kOpCvt0f2a + 0:
      if (rde & RDE_VEX) goto Ud;
      OpVpsQpiCvtpi2ps(A);
      break;
    case kOpCvt0f2a + 1:
      if (rde & RDE_VEX) goto Ud;
      OpVpdQpiCvtpi2pd(A);
      break;
    case kOpCvt0f2a + 2:
      OpVsdEdqpCvtsi2sd(A);  // #1 hot (6796033)
      break;
    case kOpCvt0f2a + 3:
      OpVssEdqpCvtsi2ss(A);
      break;
    case kOpCvtt0f2c + 0:
      if (rde & RDE_VEX) goto Ud;
      OpPpiWpsqCvttps2pi(A);
      break;
    case kOpCvtt0f2c + 1:
      if (rde & RDE_VEX) goto Ud;
      OpPpiWpdCvttpd2pi(A);
      break;
    case kOpCvtt0f2c + 2:  // #2 hot (111540)
      OpGdqpWsdCvttsd2si(A);
      break;
    case kOpCvtt0f2c + 3:
      OpGdqpWssCvttss2si(A);
      break;
    case kOpCvt0f2d + 0:
      if (rde & RDE_VEX) goto Ud;
      OpPpiWpsqCvtps2pi(A);
      break;
    case kOpCvt0f2d + 1:
      if (rde & RDE_VEX) goto Ud;
      OpPpiWpdCvtpd2pi(A);
      break;
    case kOpCvt0f2d + 2:
      OpGdqpWsdCvtsd2si(A);
      break;
    case kOpCvt0f2d + 3:
      OpGdqpWssCvtss2si(A);
      break;
    case kOpCvt0f5a + 0:
      OpVpdWpsCvtps2pd(A);
      break;
    case kOpCvt0f5a + 1:
      OpVpsWpdCvtpd2ps(A);
      break;
    case kOpCvt0f5a + 2:
      OpVssWsdCvtsd2ss(A);
      break;
    case kOpCvt0f5a + 3:
      OpVsdWssCvtss2sd(A);
      break;
    case kOpCvt0f5b + 0:
      OpVpsWdqCvtdq2ps(A);
      break;
    case kOpCvt0f5b + 1:
      OpVdqWpsCvtps2dq(A);
      break;
    case kOpCvt0f5b + 3:
      OpVdqWpsCvttps2dq(A);
      break;
    case kOpCvt0fE6 + 1:
      OpVdqWpdCvtpd2dq(A);
      break;
    case kOpCvt0fE6 + 2:
      OpVdqWpdCvttpd2dq(A);
      break;
    case kOpCvt0fE6 + 3:
      OpVpdWdqCvtdq2pd(A);
      break;
    default:
    Ud:
      OpUdImpl(m);
  }
  IGNORE_RACES_END();
}

void OpCvt0f2a(P) {
  OpCvt(A, kOpCvt0f2a);
}

void OpCvtt0f2c(P) {
  OpCvt(A, kOpCvtt0f2c);
}

void OpCvt0f2d(P) {
  OpCvt(A, kOpCvt0f2d);
}

void OpCvt0f5a(P) {
  OpCvt(A, kOpCvt0f5a);
}

void OpCvt0f5b(P) {
  OpCvt(A, kOpCvt0f5b);
}

void OpCvt0fE6(P) {
  OpCvt(A, kOpCvt0fE6);
}
