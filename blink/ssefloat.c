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
#include "blink/endian.h"
#include "blink/flags.h"
#include "blink/fpu.h"
#include "blink/machine.h"
#include "blink/macros.h"
#include "blink/modrm.h"
#include "blink/pun.h"
#include "blink/stats.h"
#include "blink/tsan.h"

#define RDE_VEX (1ull << 59)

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

static void GetAvxRm(P, u8 p[32]) {
  unsigned n = Ymm(rde) ? 32 : 16;
  if (IsModrmRegister(rde)) {
    GetAvxReg(m, RexbRm(rde), Ymm(rde), p);
  } else {
    memcpy(p, ComputeReserveAddressRead(A, n), n);
    if (n < 32) memset(p + n, 0, 32 - n);
  }
}

static void pshufw(i16 b[4], const i16 a[4], int m) {
  i16 t[4];
  t[0] = a[(m & 0003) >> 0];
  t[1] = a[(m & 0014) >> 2];
  t[2] = a[(m & 0060) >> 4];
  t[3] = a[(m & 0300) >> 6];
  b[0] = t[0];
  b[1] = t[1];
  b[2] = t[2];
  b[3] = t[3];
}

static void pshufd(i32 b[4], const i32 a[4], int m) {
  i32 t[4];
  t[0] = a[(m & 0003) >> 0];
  t[1] = a[(m & 0014) >> 2];
  t[2] = a[(m & 0060) >> 4];
  t[3] = a[(m & 0300) >> 6];
  b[0] = t[0];
  b[1] = t[1];
  b[2] = t[2];
  b[3] = t[3];
}

static void pshuflw(i16 b[8], const i16 a[8], int m) {
  i16 t[4];
  t[0] = a[(m & 0003) >> 0];
  t[1] = a[(m & 0014) >> 2];
  t[2] = a[(m & 0060) >> 4];
  t[3] = a[(m & 0300) >> 6];
  b[0] = t[0];
  b[1] = t[1];
  b[2] = t[2];
  b[3] = t[3];
  b[4] = a[4];
  b[5] = a[5];
  b[6] = a[6];
  b[7] = a[7];
}

static void pshufhw(i16 b[8], const i16 a[8], int m) {
  i16 t[4];
  t[0] = a[4 + ((m & 0003) >> 0)];
  t[1] = a[4 + ((m & 0014) >> 2)];
  t[2] = a[4 + ((m & 0060) >> 4)];
  t[3] = a[4 + ((m & 0300) >> 6)];
  b[0] = a[0];
  b[1] = a[1];
  b[2] = a[2];
  b[3] = a[3];
  b[4] = t[0];
  b[5] = t[1];
  b[6] = t[2];
  b[7] = t[3];
}

void OpUnpcklpsd(P) {
  u8 *a, *b;
  if (rde & RDE_VEX) {
    u8 x[32], y[32], z[32];
    unsigned i, n;
    n = Ymm(rde) ? 32 : 16;
    GetAvxReg(m, Vreg(rde), Ymm(rde), x);
    GetAvxRm(A, y);
    for (i = 0; i < n; i += 16) {
      if (Osz(rde)) {
        memcpy(z + i + 0, x + i + 0, 8);
        memcpy(z + i + 8, y + i + 0, 8);
      } else {
        memcpy(z + i + 0, x + i + 0, 4);
        memcpy(z + i + 4, y + i + 0, 4);
        memcpy(z + i + 8, x + i + 4, 4);
        memcpy(z + i + 12, y + i + 4, 4);
      }
    }
    PutAvxReg(m, RexrReg(rde), Ymm(rde), z);
    return;
  }
  a = XmmRexrReg(m, rde);
  b = GetModrmRegisterXmmPointerRead8(A);
  IGNORE_RACES_START();
  if (Osz(rde)) {
    memcpy(a + 8, b, 8);
  } else {
    memcpy(a + 4 * 3, b + 4, 4);
    memcpy(a + 4 * 2, a + 4, 4);
    memcpy(a + 4 * 1, b + 0, 4);
  }
  IGNORE_RACES_END();
}

void OpUnpckhpsd(P) {
  u8 *a, *b;
  if (rde & RDE_VEX) {
    u8 x[32], y[32], z[32];
    unsigned i, n;
    n = Ymm(rde) ? 32 : 16;
    GetAvxReg(m, Vreg(rde), Ymm(rde), x);
    GetAvxRm(A, y);
    for (i = 0; i < n; i += 16) {
      if (Osz(rde)) {
        memcpy(z + i + 0, x + i + 8, 8);
        memcpy(z + i + 8, y + i + 8, 8);
      } else {
        memcpy(z + i + 0, x + i + 8, 4);
        memcpy(z + i + 4, y + i + 8, 4);
        memcpy(z + i + 8, x + i + 12, 4);
        memcpy(z + i + 12, y + i + 12, 4);
      }
    }
    PutAvxReg(m, RexrReg(rde), Ymm(rde), z);
    return;
  }
  a = XmmRexrReg(m, rde);
  b = GetModrmRegisterXmmPointerRead16(A);
  IGNORE_RACES_START();
  if (Osz(rde)) {
    memcpy(a + 0, b + 8, 8);
    memcpy(a + 8, b + 8, 8);
  } else {
    memcpy(a + 4 * 0, a + 4 * 2, 4);
    memcpy(a + 4 * 1, b + 4 * 2, 4);
    memcpy(a + 4 * 2, a + 4 * 3, 4);
    memcpy(a + 4 * 3, b + 4 * 3, 4);
  }
  IGNORE_RACES_END();
}

void OpPextrwGdqpUdqIb(P) {
  u8 i;
  if (!IsModrmRegister(rde) ||
      ((rde & RDE_VEX) && (!Osz(rde) || Ymm(rde) || Vreg(rde)))) {
    OpUdImpl(m);
  }
  i = uimm0;
  i &= Osz(rde) ? 7 : 3;
  // the word is zero-extended into the full destination register
  Put64(RegRexrReg(m, rde), Get16(XmmRexbRm(m, rde) + i * 2));
}

void OpPinsrwVdqEwIb(P) {
  u8 i;
  u16 v;
  u8 x[32];
  if ((rde & RDE_VEX) && (!Osz(rde) || Ymm(rde))) OpUdImpl(m);
  i = uimm0;
  i &= Osz(rde) ? 7 : 3;
  IGNORE_RACES_START();
  v = Read16(GetModrmRegisterWordPointerRead2(A));
  if (rde & RDE_VEX) {
    GetAvxReg(m, Vreg(rde), false, x);
    Put16(x + i * 2, v);
    PutAvxReg(m, RexrReg(rde), false, x);
  } else {
    Put16(XmmRexrReg(m, rde) + i * 2, v);
  }
  IGNORE_RACES_END();
}

void OpPinsrbVdqEbIb(P) {
  u8 v;
  u8 x[32];
  if (!Osz(rde)) OpUdImpl(m);
  if ((rde & RDE_VEX) && Ymm(rde)) OpUdImpl(m);
  IGNORE_RACES_START();
  v = Read8(GetModrmRegisterBytePointerRead1(A));
  if (rde & RDE_VEX) {
    GetAvxReg(m, Vreg(rde), false, x);
    Put8(x + (uimm0 & 15), v);
    PutAvxReg(m, RexrReg(rde), false, x);
  } else {
    Put8(XmmRexrReg(m, rde) + (uimm0 & 15), v);
  }
  IGNORE_RACES_END();
}

void OpPinsrdqVdqEdqIb(P) {
  u64 v;
  unsigned i;
  u8 x[32];
  if (!Osz(rde)) OpUdImpl(m);
  if ((rde & RDE_VEX) && Ymm(rde)) OpUdImpl(m);
  IGNORE_RACES_START();
  if (Rexw(rde)) {
    i = (uimm0 & 1) * 8;
    v = Read64(GetModrmRegisterWordPointerRead8(A));
  } else {
    i = (uimm0 & 3) * 4;
    v = Read32(GetModrmRegisterWordPointerRead4(A));
  }
  if (rde & RDE_VEX) {
    GetAvxReg(m, Vreg(rde), false, x);
    if (Rexw(rde)) {
      Put64(x + i, v);
    } else {
      Put32(x + i, v);
    }
    PutAvxReg(m, RexrReg(rde), false, x);
  } else if (Rexw(rde)) {
    Put64(XmmRexrReg(m, rde) + i, v);
  } else {
    Put32(XmmRexrReg(m, rde) + i, v);
  }
  IGNORE_RACES_END();
}

void OpSsePextr(P) {
  u64 v;
  u8 *p;
  unsigned n;
  const u8 *x;
  if (!Osz(rde) || ((rde & RDE_VEX) && (Ymm(rde) || Vreg(rde)))) {
    OpUdImpl(m);
  }
  x = XmmRexrReg(m, rde);
  v = 0;
  n = 0;
  switch (Mopcode(rde)) {
    case 0x314:  // pextrb
      v = Get8(x + (uimm0 & 15));
      n = 1;
      break;
    case 0x315:  // pextrw
      v = Get16(x + (uimm0 & 7) * 2);
      n = 2;
      break;
    case 0x316:  // pextrd/pextrq
      if (Rexw(rde)) {
        v = Get64(x + (uimm0 & 1) * 8);
        n = 8;
      } else {
        v = Get32(x + (uimm0 & 3) * 4);
        n = 4;
      }
      break;
    case 0x317:  // extractps
      v = Get32(x + (uimm0 & 3) * 4);
      n = 4;
      break;
    default:
      OpUdImpl(m);
  }
  if (IsModrmRegister(rde)) {
    Put64(RegRexbRm(m, rde), v);
  } else {
    p = ComputeReserveAddressWrite(A, n);
    IGNORE_RACES_START();
    switch (n) {
      case 1:
        Write8(p, v);
        break;
      case 2:
        Write16(p, v);
        break;
      case 4:
        Write32(p, v);
        break;
      case 8:
        Write64(p, v);
        break;
      default:
        __builtin_unreachable();
    }
    IGNORE_RACES_END();
  }
}

void OpInsertps(P) {
  unsigned i;
  u32 value;
  u8 x[32];
  if (!Osz(rde) || Ymm(rde)) OpUdImpl(m);
  if (rde & RDE_VEX) {
    GetAvxReg(m, Vreg(rde), false, x);
  } else {
    memcpy(x, XmmRexrReg(m, rde), 16);
  }
  if (IsModrmRegister(rde)) {
    value = Get32(XmmRexbRm(m, rde) + ((uimm0 >> 6) & 3) * 4);
  } else {
    value = Read32(ComputeReserveAddressRead4(A));
  }
  Put32(x + ((uimm0 >> 4) & 3) * 4, value);
  for (i = 0; i < 4; ++i) {
    if (uimm0 & (1u << i)) Put32(x + i * 4, 0);
  }
  if (rde & RDE_VEX) {
    PutAvxReg(m, RexrReg(rde), false, x);
  } else {
    memcpy(XmmRexrReg(m, rde), x, 16);
  }
}

static void DppsLane(u8 z[16], const u8 x[16], const u8 y[16], u8 control) {
  unsigned i;
  union FloatPun a, b, p[4], s;
  for (i = 0; i < 4; ++i) {
    if (control & (1u << (i + 4))) {
      a.i = Read32(x + i * 4);
      b.i = Read32(y + i * 4);
      p[i].f = a.f * b.f;
    } else {
      p[i].f = 0;
    }
  }
  s.f = (p[0].f + p[1].f) + (p[2].f + p[3].f);
  for (i = 0; i < 4; ++i) {
    Write32(z + i * 4, control & (1u << i) ? s.i : 0);
  }
}

static void DppdLane(u8 z[16], const u8 x[16], const u8 y[16], u8 control) {
  unsigned i;
  union DoublePun a, b, p[2], s;
  for (i = 0; i < 2; ++i) {
    if (control & (1u << (i + 4))) {
      a.i = Read64(x + i * 8);
      b.i = Read64(y + i * 8);
      p[i].f = a.f * b.f;
    } else {
      p[i].f = 0;
    }
  }
  s.f = p[0].f + p[1].f;
  for (i = 0; i < 2; ++i) {
    Write64(z + i * 8, control & (1u << i) ? s.i : 0);
  }
}

void OpDppsd(P) {
  unsigned i, n;
  u8 x[32], y[32], z[32];
  if (!Osz(rde)) OpUdImpl(m);
  if ((rde & RDE_VEX) && Mopcode(rde) == 0x341 && Ymm(rde)) {
    OpUdImpl(m);
  }
  IGNORE_RACES_START();
  n = Ymm(rde) ? 32 : 16;
  if (rde & RDE_VEX) {
    GetAvxReg(m, Vreg(rde), Ymm(rde), x);
    GetAvxRm(A, y);
  } else {
    memcpy(x, XmmRexrReg(m, rde), 16);
    memcpy(y, GetModrmRegisterXmmPointerRead16(A), 16);
  }
  for (i = 0; i < n; i += 16) {
    if (Mopcode(rde) == 0x340) {
      DppsLane(z + i, x + i, y + i, uimm0);
    } else {
      DppdLane(z + i, x + i, y + i, uimm0);
    }
  }
  if (rde & RDE_VEX) {
    PutAvxReg(m, RexrReg(rde), Ymm(rde), z);
  } else {
    memcpy(XmmRexrReg(m, rde), z, 16);
  }
  IGNORE_RACES_END();
}

static void MpsadbwLane(u8 z[16], const u8 x[16], const u8 y[16],
                        u8 control) {
  unsigned i, j, sum;
  const u8 *a, *b;
  a = x + ((control >> 2) & 1) * 4;
  b = y + (control & 3) * 4;
  for (i = 0; i < 8; ++i) {
    sum = 0;
    for (j = 0; j < 4; ++j) {
      sum += a[i + j] >= b[j] ? a[i + j] - b[j] : b[j] - a[i + j];
    }
    Write16(z + i * 2, sum);
  }
}

void OpMpsadbw(P) {
  unsigned i, n;
  u8 x[32], y[32], z[32];
  if (!Osz(rde)) OpUdImpl(m);
  IGNORE_RACES_START();
  n = Ymm(rde) ? 32 : 16;
  if (rde & RDE_VEX) {
    GetAvxReg(m, Vreg(rde), Ymm(rde), x);
    GetAvxRm(A, y);
  } else {
    memcpy(x, XmmRexrReg(m, rde), 16);
    memcpy(y, GetModrmRegisterXmmPointerRead16(A), 16);
  }
  for (i = 0; i < n; i += 16) {
    MpsadbwLane(z + i, x + i, y + i, uimm0 >> (i ? 3 : 0));
  }
  if (rde & RDE_VEX) {
    PutAvxReg(m, RexrReg(rde), Ymm(rde), z);
  } else {
    memcpy(XmmRexrReg(m, rde), z, 16);
  }
  IGNORE_RACES_END();
}

void OpBlendv(P) {
  int i;
  u8 *p, q[16], mask[16];
  if (!Osz(rde)) OpUdImpl(m);
  memcpy(q, GetModrmRegisterXmmPointerRead16(A), 16);
  memcpy(mask, m->xmm[0], 16);
  p = XmmRexrReg(m, rde);
  IGNORE_RACES_START();
  switch (Mopcode(rde)) {
    case 0x210:
      for (i = 0; i < 16; ++i) {
        if (mask[i] & 0x80) p[i] = q[i];
      }
      break;
    case 0x214:
      for (i = 0; i < 4; ++i) {
        if (Read32(mask + i * 4) & 0x80000000) {
          Write32(p + i * 4, Read32(q + i * 4));
        }
      }
      break;
    case 0x215:
      for (i = 0; i < 2; ++i) {
        if (Read64(mask + i * 8) & 0x8000000000000000) {
          Write64(p + i * 8, Read64(q + i * 8));
        }
      }
      break;
    default:
      __builtin_unreachable();
  }
  IGNORE_RACES_END();
}

void OpBlend(P) {
  unsigned i, n;
  u8 x[32], y[32], z[32];
  if (!Osz(rde)) OpUdImpl(m);
  IGNORE_RACES_START();
  if (rde & RDE_VEX) {
    n = Ymm(rde) ? 32 : 16;
    GetAvxReg(m, Vreg(rde), Ymm(rde), x);
    GetAvxRm(A, y);
  } else {
    n = 16;
    memcpy(x, XmmRexrReg(m, rde), 16);
    memcpy(y, GetModrmRegisterXmmPointerRead16(A), 16);
  }
  memcpy(z, x, n);
  switch (Mopcode(rde)) {
    case 0x30C:
      for (i = 0; i < n; i += 4) {
        if (uimm0 & (1u << (i / 4))) memcpy(z + i, y + i, 4);
      }
      break;
    case 0x30D:
      for (i = 0; i < n; i += 8) {
        if (uimm0 & (1u << (i / 8))) memcpy(z + i, y + i, 8);
      }
      break;
    case 0x30E:
      for (i = 0; i < n; i += 2) {
        if (uimm0 & (1u << ((i / 2) & 7))) memcpy(z + i, y + i, 2);
      }
      break;
    default:
      OpUdImpl(m);
  }
  if (rde & RDE_VEX) {
    PutAvxReg(m, RexrReg(rde), Ymm(rde), z);
  } else {
    memcpy(XmmRexrReg(m, rde), z, 16);
  }
  IGNORE_RACES_END();
}

void OpAvxBlendv(P) {
  u8 x[32], y[32], mask[32], z[32];
  unsigned i, n;
  n = Ymm(rde) ? 32 : 16;
  GetAvxReg(m, Vreg(rde), Ymm(rde), x);
  GetAvxRm(A, y);
  GetAvxReg(m, uimm0 >> 4, Ymm(rde), mask);
  switch (Mopcode(rde)) {
    case 0x34a:  // vblendvps
      for (i = 0; i < n; i += 4) {
        memcpy(z + i, Read32(mask + i) & 0x80000000 ? y + i : x + i, 4);
      }
      break;
    case 0x34b:  // vblendvpd
      for (i = 0; i < n; i += 8) {
        memcpy(z + i,
               Read64(mask + i) & 0x8000000000000000 ? y + i : x + i, 8);
      }
      break;
    case 0x34c:  // vpblendvb
      for (i = 0; i < n; ++i) {
        z[i] = mask[i] & 0x80 ? y[i] : x[i];
      }
      break;
    default:
      OpUdImpl(m);
      return;
  }
  PutAvxReg(m, RexrReg(rde), Ymm(rde), z);
}

static float ReadFloat(u8 p[4]) {
  union FloatPun u;
  u.i = Read32(p);
  return u.f;
}

static double ReadDouble(u8 p[8]) {
  union DoublePun u;
  u.i = Read64(p);
  return u.f;
}

static void WriteFloat(u8 p[4], float f) {
  union FloatPun u;
  u.f = f;
  Write32(p, u.i);
}

static void WriteDouble(u8 p[8], double f) {
  union DoublePun u;
  u.f = f;
  Write64(p, u.i);
}

void OpFma(P) {
  u8 a[32], b[32], c[32], z[32];
  unsigned i, n, op, form, kind;
  double da, db, dc, mul1d, mul2d, addd;
  float fa, fb, fc, mul1f, mul2f, addf;
  op = Mopcode(rde) & 0xff;
  form = op & 0xf0;
  kind = (op & 6) >> 1;
  GetAvxReg(m, RexrReg(rde), Ymm(rde), a);
  GetAvxReg(m, Vreg(rde), Ymm(rde), b);
  GetAvxRm(A, c);
  memcpy(z, a, 32);
  if (op & 1) {
    if (Ymm(rde)) {
      OpUdImpl(m);
      return;
    }
    if (Rexw(rde)) {
      da = ReadDouble(a);
      db = ReadDouble(b);
      dc = ReadDouble(c);
      switch (form) {
        case 0x90:
          mul1d = da, mul2d = dc, addd = db;
          break;
        case 0xa0:
          mul1d = db, mul2d = da, addd = dc;
          break;
        case 0xb0:
          mul1d = db, mul2d = dc, addd = da;
          break;
        default:
          OpUdImpl(m);
          return;
      }
      if (kind & 2) mul1d = -mul1d;
      if (kind & 1) addd = -addd;
      WriteDouble(z, fma(mul1d, mul2d, addd));
    } else {
      fa = ReadFloat(a);
      fb = ReadFloat(b);
      fc = ReadFloat(c);
      switch (form) {
        case 0x90:
          mul1f = fa, mul2f = fc, addf = fb;
          break;
        case 0xa0:
          mul1f = fb, mul2f = fa, addf = fc;
          break;
        case 0xb0:
          mul1f = fb, mul2f = fc, addf = fa;
          break;
        default:
          OpUdImpl(m);
          return;
      }
      if (kind & 2) mul1f = -mul1f;
      if (kind & 1) addf = -addf;
      WriteFloat(z, fmaf(mul1f, mul2f, addf));
    }
    PutAvxReg(m, RexrReg(rde), false, z);
  } else if (Rexw(rde)) {
    n = Ymm(rde) ? 32 : 16;
    for (i = 0; i < n; i += 8) {
      da = ReadDouble(a + i);
      db = ReadDouble(b + i);
      dc = ReadDouble(c + i);
      switch (form) {
        case 0x90:
          mul1d = da, mul2d = dc, addd = db;
          break;
        case 0xa0:
          mul1d = db, mul2d = da, addd = dc;
          break;
        case 0xb0:
          mul1d = db, mul2d = dc, addd = da;
          break;
        default:
          OpUdImpl(m);
          return;
      }
      if (kind & 2) mul1d = -mul1d;
      if (kind & 1) addd = -addd;
      WriteDouble(z + i, fma(mul1d, mul2d, addd));
    }
    PutAvxReg(m, RexrReg(rde), Ymm(rde), z);
  } else {
    n = Ymm(rde) ? 32 : 16;
    for (i = 0; i < n; i += 4) {
      fa = ReadFloat(a + i);
      fb = ReadFloat(b + i);
      fc = ReadFloat(c + i);
      switch (form) {
        case 0x90:
          mul1f = fa, mul2f = fc, addf = fb;
          break;
        case 0xa0:
          mul1f = fb, mul2f = fa, addf = fc;
          break;
        case 0xb0:
          mul1f = fb, mul2f = fc, addf = fa;
          break;
        default:
          OpUdImpl(m);
          return;
      }
      if (kind & 2) mul1f = -mul1f;
      if (kind & 1) addf = -addf;
      WriteFloat(z + i, fmaf(mul1f, mul2f, addf));
    }
    PutAvxReg(m, RexrReg(rde), Ymm(rde), z);
  }
}

static int GetSseRoundMode(struct Machine *m, u8 imm) {
  if (imm & 4) {
    return (m->mxcsr & kMxcsrRc) >> 13;
  } else {
    return imm & 3;
  }
}

static double RoundEvenDouble(double x) {
  double d, y, z;
  if (!isfinite(x) || fabs(x) >= 0x1p52) return x;
  y = floor(x);
  d = x - y;
  if (d < .5) {
    z = y;
  } else if (d > .5) {
    z = y + 1;
  } else if (fmod(y, 2)) {
    z = y + 1;
  } else {
    z = y;
  }
  return z ? z : copysign(0, x);
}

static float RoundEvenFloat(float x) {
  float d, y, z;
  if (!isfinite(x) || fabsf(x) >= 0x1p23f) return x;
  y = floorf(x);
  d = x - y;
  if (d < .5f) {
    z = y;
  } else if (d > .5f) {
    z = y + 1;
  } else if (fmodf(y, 2)) {
    z = y + 1;
  } else {
    z = y;
  }
  return z ? z : copysignf(0, x);
}

static double RoundDouble(double x, int rc) {
  switch (rc) {
    case 0:
      return RoundEvenDouble(x);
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

static float RoundFloat(float x, int rc) {
  switch (rc) {
    case 0:
      return RoundEvenFloat(x);
    case 1:
      return floorf(x);
    case 2:
      return ceilf(x);
    case 3:
      return truncf(x);
    default:
      __builtin_unreachable();
  }
}

void OpRoundpsd(P) {
  int i, n, rc;
  u8 x[32], y[32];
  u8 *p, *q;
  union FloatPun f;
  union DoublePun d;
  if (!Osz(rde)) OpUdImpl(m);
  rc = GetSseRoundMode(m, uimm0);
  if (rde & RDE_VEX) {
    IGNORE_RACES_START();
    switch (Mopcode(rde)) {
      case 0x308:
        if (Vreg(rde)) OpUdImpl(m);
        n = Ymm(rde) ? 32 : 16;
        GetAvxRm(A, y);
        for (i = 0; i < n; i += 4) {
          f.i = Read32(y + i);
          f.f = RoundFloat(f.f, rc);
          Write32(x + i, f.i);
        }
        PutAvxReg(m, RexrReg(rde), Ymm(rde), x);
        break;
      case 0x309:
        if (Vreg(rde)) OpUdImpl(m);
        n = Ymm(rde) ? 32 : 16;
        GetAvxRm(A, y);
        for (i = 0; i < n; i += 8) {
          d.i = Read64(y + i);
          d.f = RoundDouble(d.f, rc);
          Write64(x + i, d.i);
        }
        PutAvxReg(m, RexrReg(rde), Ymm(rde), x);
        break;
      case 0x30A:
        GetAvxReg(m, Vreg(rde), false, x);
        if (IsModrmRegister(rde)) {
          f.i = Read32(m->xmm[RexbRm(rde)]);
        } else {
          f.i = Read32(ComputeReserveAddressRead4(A));
        }
        f.f = RoundFloat(f.f, rc);
        Write32(x, f.i);
        PutAvxReg(m, RexrReg(rde), false, x);
        break;
      case 0x30B:
        GetAvxReg(m, Vreg(rde), false, x);
        if (IsModrmRegister(rde)) {
          d.i = Read64(m->xmm[RexbRm(rde)]);
        } else {
          d.i = Read64(ComputeReserveAddressRead8(A));
        }
        d.f = RoundDouble(d.f, rc);
        Write64(x, d.i);
        PutAvxReg(m, RexrReg(rde), false, x);
        break;
      default:
        __builtin_unreachable();
    }
    IGNORE_RACES_END();
    return;
  }
  p = XmmRexrReg(m, rde);
  IGNORE_RACES_START();
  switch (Mopcode(rde)) {
    case 0x308:
      q = GetModrmRegisterXmmPointerRead16(A);
      for (i = 0; i < 4; ++i) {
        f.i = Read32(q + i * 4);
        f.f = RoundFloat(f.f, rc);
        Write32(p + i * 4, f.i);
      }
      break;
    case 0x309:
      q = GetModrmRegisterXmmPointerRead16(A);
      for (i = 0; i < 2; ++i) {
        d.i = Read64(q + i * 8);
        d.f = RoundDouble(d.f, rc);
        Write64(p + i * 8, d.i);
      }
      break;
    case 0x30A:
      q = GetModrmRegisterXmmPointerRead4(A);
      f.i = Read32(q);
      f.f = RoundFloat(f.f, rc);
      Write32(p, f.i);
      break;
    case 0x30B:
      q = GetModrmRegisterXmmPointerRead8(A);
      d.i = Read64(q);
      d.f = RoundDouble(d.f, rc);
      Write64(p, d.i);
      break;
    default:
      __builtin_unreachable();
  }
  IGNORE_RACES_END();
}

void OpShuffle(P) {
  i16 q16[4];
  void *kernel;
  if (rde & RDE_VEX) {
    u8 x[32], y[32];
    unsigned i, n;
    n = Ymm(rde) ? 32 : 16;
    GetAvxRm(A, y);
    for (i = 0; i < n; i += 16) {
      switch (Rep(rde) | Osz(rde)) {
        case 1:
          pshufd((i32 *)(x + i), (const i32 *)(y + i), uimm0);
          break;
        case 2:
          pshuflw((i16 *)(x + i), (const i16 *)(y + i), uimm0);
          break;
        case 3:
          pshufhw((i16 *)(x + i), (const i16 *)(y + i), uimm0);
          break;
        default:
          OpUdImpl(m);
      }
    }
    PutAvxReg(m, RexrReg(rde), Ymm(rde), x);
    return;
  }
  IGNORE_RACES_START();
  switch (Rep(rde) | Osz(rde)) {
    case 0:
      memcpy(q16, GetModrmRegisterXmmPointerRead8(A), 8);
      pshufw(q16, q16, uimm0);
      memcpy(XmmRexrReg(m, rde), q16, 8);
      kernel = 0;
      break;
    case 1:
      pshufd((i32 *)XmmRexrReg(m, rde),
             (i32 *)GetModrmRegisterXmmPointerRead16(A), uimm0);
      kernel = (void *)(uintptr_t)pshufd;
      break;
    case 2:
      pshuflw((i16 *)XmmRexrReg(m, rde),
              (i16 *)GetModrmRegisterXmmPointerRead16(A), uimm0);
      kernel = (void *)(uintptr_t)pshuflw;
      break;
    case 3:
      pshufhw((i16 *)XmmRexrReg(m, rde),
              (i16 *)GetModrmRegisterXmmPointerRead16(A), uimm0);
      kernel = (void *)(uintptr_t)pshufhw;
      break;
    default:
      __builtin_unreachable();
  }
  IGNORE_RACES_END();
  if (IsMakingPath(m) && kernel) {
    Jitter(A,
           "z4P"    // res0 = GetXmmOrMemPointer(RexbRm)
           "r0s1="  // sav1 = res0
           "z4Q"    // res0 = GetXmmPointer(RexrReg)
           "a2i"    // arg2 = uimm0
           "s1a1="  // arg1 = sav1
           "t"      // arg0 = res0
           "c",     // call function
           uimm0, kernel);
  }
}

static void Shufps(P) {
  u8 *p;
  union FloatPun x[4], y[4], z[4];
  p = GetModrmRegisterXmmPointerRead16(A);
  IGNORE_RACES_START();
  y[0].i = Read32(p + 0 * 4);
  y[1].i = Read32(p + 1 * 4);
  y[2].i = Read32(p + 2 * 4);
  y[3].i = Read32(p + 3 * 4);
  p = XmmRexrReg(m, rde);
  x[0].i = Read32(p + 0 * 4);
  x[1].i = Read32(p + 1 * 4);
  x[2].i = Read32(p + 2 * 4);
  x[3].i = Read32(p + 3 * 4);
  z[0].f = x[(uimm0 & 0003) >> 0].f;
  z[1].f = x[(uimm0 & 0014) >> 2].f;
  z[2].f = y[(uimm0 & 0060) >> 4].f;
  z[3].f = y[(uimm0 & 0300) >> 6].f;
  Write32(p + 0 * 4, z[0].i);
  Write32(p + 1 * 4, z[1].i);
  Write32(p + 2 * 4, z[2].i);
  Write32(p + 3 * 4, z[3].i);
  IGNORE_RACES_END();
}

static void Shufpd(P) {
  u8 *p;
  union DoublePun x[2], y[2], z[2];
  p = GetModrmRegisterXmmPointerRead16(A);
  IGNORE_RACES_START();
  y[0].i = Read64(p + 0 * 8);
  y[1].i = Read64(p + 1 * 8);
  p = XmmRexrReg(m, rde);
  x[0].i = Read64(p + 0 * 8);
  x[1].i = Read64(p + 1 * 8);
  z[0].f = x[(uimm0 & 0001) >> 0].f;
  z[1].f = y[(uimm0 & 0002) >> 1].f;
  Write64(p + 0 * 8, z[0].i);
  Write64(p + 1 * 8, z[1].i);
  IGNORE_RACES_END();
}

void OpShufpsd(P) {
  if (rde & RDE_VEX) {
    u8 x[32], y[32], z[32];
    unsigned i, n;
    n = Ymm(rde) ? 32 : 16;
    GetAvxReg(m, Vreg(rde), Ymm(rde), x);
    GetAvxRm(A, y);
    for (i = 0; i < n; i += 16) {
      if (Osz(rde)) {
        Put64(z + i + 0, Get64(x + i + ((uimm0 >> 0) & 1) * 8));
        Put64(z + i + 8, Get64(y + i + ((uimm0 >> 1) & 1) * 8));
      } else {
        Put32(z + i + 0, Get32(x + i + ((uimm0 >> 0) & 3) * 4));
        Put32(z + i + 4, Get32(x + i + ((uimm0 >> 2) & 3) * 4));
        Put32(z + i + 8, Get32(y + i + ((uimm0 >> 4) & 3) * 4));
        Put32(z + i + 12, Get32(y + i + ((uimm0 >> 6) & 3) * 4));
      }
    }
    PutAvxReg(m, RexrReg(rde), Ymm(rde), z);
    return;
  }
  if (Osz(rde)) {
    Shufpd(A);
  } else {
    Shufps(A);
  }
}

static void Movmskps(P) {
  u8 tmp[32];
  unsigned i, n, mask;
  u8 *p;
  if ((rde & RDE_VEX) && Ymm(rde)) {
    GetAvxRm(A, tmp);
    p = tmp;
    n = 8;
  } else {
    p = GetModrmRegisterXmmPointerRead16(A);
    n = 4;
  }
  IGNORE_RACES_START();
  for (mask = i = 0; i < n; ++i) {
    mask |= !!(p[i * 4 + 3] & 0x80) << i;
  }
  Put64(RegRexrReg(m, rde), mask);
  IGNORE_RACES_END();
}

static void Movmskpd(P) {
  u8 tmp[32];
  unsigned i, n, mask;
  u8 *p;
  if ((rde & RDE_VEX) && Ymm(rde)) {
    GetAvxRm(A, tmp);
    p = tmp;
    n = 4;
  } else {
    p = GetModrmRegisterXmmPointerRead16(A);
    n = 2;
  }
  IGNORE_RACES_START();
  for (mask = i = 0; i < n; ++i) {
    mask |= !!(p[i * 8 + 7] & 0x80) << i;
  }
  Put64(RegRexrReg(m, rde), mask);
  IGNORE_RACES_END();
}

void OpMovmskpsd(P) {
  if (Osz(rde)) {
    Movmskpd(A);
  } else {
    Movmskps(A);
  }
}

void OpAvxPermilps(P) {
  u8 ctl[32], src[32], dst[32];
  unsigned i, j, n;
  n = Ymm(rde) ? 32 : 16;
  if (Mopcode(rde) == 0x20c) {
    GetAvxReg(m, Vreg(rde), Ymm(rde), src);
    GetAvxRm(A, ctl);
    for (i = 0; i < n; i += 16) {
      for (j = 0; j < 4; ++j) {
        Put32(dst + i + j * 4,
              Get32(src + i + (Get32(ctl + i + j * 4) & 3) * 4));
      }
    }
  } else {
    GetAvxRm(A, src);
    for (i = 0; i < n; i += 16) {
      for (j = 0; j < 4; ++j) {
        Put32(dst + i + j * 4,
              Get32(src + i + ((uimm0 >> (j * 2)) & 3) * 4));
      }
    }
  }
  PutAvxReg(m, RexrReg(rde), Ymm(rde), dst);
}

void OpAvxPermilpd(P) {
  u8 ctl[32], src[32], dst[32];
  unsigned i, lane, n, sel;
  if (!(rde & RDE_VEX) || !Osz(rde) || Rexw(rde)) {
    OpUdImpl(m);
    return;
  }
  n = Ymm(rde) ? 32 : 16;
  switch (Mopcode(rde)) {
    case 0x20d:
      GetAvxReg(m, Vreg(rde), Ymm(rde), src);
      GetAvxRm(A, ctl);
      for (i = 0; i < n; i += 8) {
        lane = i & -16u;
        sel = Read64(ctl + i) >> 1 & 1;
        Put64(dst + i, Get64(src + lane + sel * 8));
      }
      break;
    case 0x305:
      if (Vreg(rde)) {
        OpUdImpl(m);
        return;
      }
      GetAvxRm(A, src);
      for (i = 0; i < n; i += 8) {
        lane = i & -16u;
        sel = uimm0 >> (i / 8) & 1;
        Put64(dst + i, Get64(src + lane + sel * 8));
      }
      break;
    default:
      __builtin_unreachable();
  }
  PutAvxReg(m, RexrReg(rde), Ymm(rde), dst);
}

void OpAvxTestpsd(P) {
  u8 x[32], y[32];
  bool zf, cf;
  unsigned i, n, z;
  u64 a, b, sign;
  if (!(rde & RDE_VEX) || Vreg(rde) || Rexw(rde)) {
    OpUdImpl(m);
    return;
  }
  switch (Mopcode(rde)) {
    case 0x20e:
      if (!Osz(rde)) {
        OpUdImpl(m);
        return;
      }
      z = 4;
      sign = 0x80000000u;
      break;
    case 0x20f:
      if (!Osz(rde)) {
        OpUdImpl(m);
        return;
      }
      z = 8;
      sign = 0x8000000000000000ull;
      break;
    default:
      __builtin_unreachable();
  }
  n = Ymm(rde) ? 32 : 16;
  GetAvxReg(m, RexrReg(rde), Ymm(rde), x);
  GetAvxRm(A, y);
  zf = true;
  cf = true;
  for (i = 0; i < n; i += z) {
    a = z == 4 ? Get32(x + i) : Get64(x + i);
    b = z == 4 ? Get32(y + i) : Get64(y + i);
    if ((a & b) & sign) zf = false;
    if (((~a) & b) & sign) cf = false;
  }
  m->flags = SetFlag(m->flags, FLAGS_CF, cf);
  m->flags = SetFlag(m->flags, FLAGS_ZF, zf);
  m->flags = SetFlag(m->flags, FLAGS_SF, false);
  m->flags = SetFlag(m->flags, FLAGS_OF, false);
  m->flags = SetFlag(m->flags, FLAGS_AF, false);
  m->flags = SetFlag(m->flags, FLAGS_PF, false);
}

void OpSqrtpsd(P) {
  int i, n;
  u8 x[32], y[32];
  union FloatPun f;
  union DoublePun d;
  IGNORE_RACES_START();
  if (rde & RDE_VEX) {
    switch (Rep(rde) | Osz(rde)) {
      case 0:
        if (Vreg(rde)) OpUdImpl(m);
        n = Ymm(rde) ? 32 : 16;
        GetAvxRm(A, y);
        for (i = 0; i < n; i += 4) {
          f.i = Read32(y + i);
          f.f = sqrtf(f.f);
          Write32(x + i, f.i);
        }
        PutAvxReg(m, RexrReg(rde), Ymm(rde), x);
        break;
      case 1:
        if (Vreg(rde)) OpUdImpl(m);
        n = Ymm(rde) ? 32 : 16;
        GetAvxRm(A, y);
        for (i = 0; i < n; i += 8) {
          d.i = Read64(y + i);
          d.f = sqrt(d.f);
          Write64(x + i, d.i);
        }
        PutAvxReg(m, RexrReg(rde), Ymm(rde), x);
        break;
      case 2:
        GetAvxReg(m, Vreg(rde), false, x);
        if (IsModrmRegister(rde)) {
          d.i = Read64(m->xmm[RexbRm(rde)]);
        } else {
          d.i = Read64(ComputeReserveAddressRead8(A));
        }
        d.f = sqrt(d.f);
        Write64(x, d.i);
        PutAvxReg(m, RexrReg(rde), false, x);
        break;
      case 3:
        GetAvxReg(m, Vreg(rde), false, x);
        if (IsModrmRegister(rde)) {
          f.i = Read32(m->xmm[RexbRm(rde)]);
        } else {
          f.i = Read32(ComputeReserveAddressRead4(A));
        }
        f.f = sqrtf(f.f);
        Write32(x, f.i);
        PutAvxReg(m, RexrReg(rde), false, x);
        break;
      default:
        __builtin_unreachable();
    }
    IGNORE_RACES_END();
    return;
  }
  switch (Rep(rde) | Osz(rde)) {
    case 0: {
      u8 *p;
      union FloatPun u[4];
      p = GetModrmRegisterXmmPointerRead16(A);
      u[0].i = Read32(p + 0 * 4);
      u[1].i = Read32(p + 1 * 4);
      u[2].i = Read32(p + 2 * 4);
      u[3].i = Read32(p + 3 * 4);
      for (i = 0; i < 4; ++i) u[i].f = sqrtf(u[i].f);
      p = XmmRexrReg(m, rde);
      Write32(p + 0 * 4, u[0].i);
      Write32(p + 1 * 4, u[1].i);
      Write32(p + 2 * 4, u[2].i);
      Write32(p + 3 * 4, u[3].i);
      break;
    }
    case 1: {
      u8 *p;
      union DoublePun u[2];
      p = GetModrmRegisterXmmPointerRead16(A);
      u[0].i = Read64(p + 0 * 8);
      u[1].i = Read64(p + 1 * 8);
      for (i = 0; i < 2; ++i) u[i].f = sqrt(u[i].f);
      p = XmmRexrReg(m, rde);
      Write64(p + 0 * 8, u[0].i);
      Write64(p + 1 * 8, u[1].i);
      break;
    }
    case 2: {
      union DoublePun u;
      u.i = Read64(GetModrmRegisterXmmPointerRead8(A));
      u.f = sqrt(u.f);
      Write64(XmmRexrReg(m, rde), u.i);
      break;
    }
    case 3: {
      union FloatPun u;
      u.i = Read32(GetModrmRegisterXmmPointerRead4(A));
      u.f = sqrtf(u.f);
      Write32(XmmRexrReg(m, rde), u.i);
      break;
    }
    default:
      __builtin_unreachable();
  }
  IGNORE_RACES_END();
}

void OpRsqrtps(P) {
  int i, n;
  u8 x[32], y[32];
  union FloatPun u;
  if (Osz(rde) || (Rep(rde) != 0 && Rep(rde) != 3)) OpUdImpl(m);
  IGNORE_RACES_START();
  if (rde & RDE_VEX) {
    if (Rep(rde) == 0) {
      if (Vreg(rde)) OpUdImpl(m);
      n = Ymm(rde) ? 32 : 16;
      GetAvxRm(A, y);
      for (i = 0; i < n; i += 4) {
        u.i = Read32(y + i);
        u.f = 1.f / sqrtf(u.f);
        Write32(x + i, u.i);
      }
      PutAvxReg(m, RexrReg(rde), Ymm(rde), x);
    } else {
      GetAvxReg(m, Vreg(rde), false, x);
      if (IsModrmRegister(rde)) {
        u.i = Read32(m->xmm[RexbRm(rde)]);
      } else {
        u.i = Read32(ComputeReserveAddressRead4(A));
      }
      u.f = 1.f / sqrtf(u.f);
      Write32(x, u.i);
      PutAvxReg(m, RexrReg(rde), false, x);
    }
  } else if (Rep(rde) == 0) {
    u8 *p;
    union FloatPun v[4];
    p = GetModrmRegisterXmmPointerRead16(A);
    v[0].i = Read32(p + 0 * 4);
    v[1].i = Read32(p + 1 * 4);
    v[2].i = Read32(p + 2 * 4);
    v[3].i = Read32(p + 3 * 4);
    for (i = 0; i < 4; ++i) v[i].f = 1.f / sqrtf(v[i].f);
    p = XmmRexrReg(m, rde);
    Write32(p + 0 * 4, v[0].i);
    Write32(p + 1 * 4, v[1].i);
    Write32(p + 2 * 4, v[2].i);
    Write32(p + 3 * 4, v[3].i);
  } else {
    u.i = Read32(GetModrmRegisterXmmPointerRead4(A));
    u.f = 1.f / sqrtf(u.f);
    Write32(XmmRexrReg(m, rde), u.i);
  }
  IGNORE_RACES_END();
}

void OpRcpps(P) {
  int i, n;
  u8 x[32], y[32];
  union FloatPun u;
  if (Osz(rde) || (Rep(rde) != 0 && Rep(rde) != 3)) OpUdImpl(m);
  IGNORE_RACES_START();
  if (rde & RDE_VEX) {
    if (Rep(rde) == 0) {
      if (Vreg(rde)) OpUdImpl(m);
      n = Ymm(rde) ? 32 : 16;
      GetAvxRm(A, y);
      for (i = 0; i < n; i += 4) {
        u.i = Read32(y + i);
        u.f = 1.f / u.f;
        Write32(x + i, u.i);
      }
      PutAvxReg(m, RexrReg(rde), Ymm(rde), x);
    } else {
      GetAvxReg(m, Vreg(rde), false, x);
      if (IsModrmRegister(rde)) {
        u.i = Read32(m->xmm[RexbRm(rde)]);
      } else {
        u.i = Read32(ComputeReserveAddressRead4(A));
      }
      u.f = 1.f / u.f;
      Write32(x, u.i);
      PutAvxReg(m, RexrReg(rde), false, x);
    }
  } else if (Rep(rde) == 0) {
    u8 *p;
    union FloatPun v[4];
    p = GetModrmRegisterXmmPointerRead16(A);
    v[0].i = Read32(p + 0 * 4);
    v[1].i = Read32(p + 1 * 4);
    v[2].i = Read32(p + 2 * 4);
    v[3].i = Read32(p + 3 * 4);
    for (i = 0; i < 4; ++i) v[i].f = 1.f / v[i].f;
    p = XmmRexrReg(m, rde);
    Write32(p + 0 * 4, v[0].i);
    Write32(p + 1 * 4, v[1].i);
    Write32(p + 2 * 4, v[2].i);
    Write32(p + 3 * 4, v[3].i);
  } else {
    u.i = Read32(GetModrmRegisterXmmPointerRead4(A));
    u.f = 1.f / u.f;
    Write32(XmmRexrReg(m, rde), u.i);
  }
  IGNORE_RACES_END();
}

static void ComissKernel(const u8 rxr[8], const u8 reg[8], struct Machine *m) {
  bool zf, cf;
  union DoublePun xd, yd;
  m->mxcsr &= ~kMxcsrIe;
  xd.i = Read64(rxr);
  yd.i = Read64(reg);
  if (!isunordered(xd.f, yd.f)) {
    zf = xd.f == yd.f;
    cf = xd.f < yd.f;
    m->flags = SetFlag(m->flags, FLAGS_ZF, zf);
    m->flags = SetFlag(m->flags, FLAGS_CF, cf);
    m->flags = SetFlag(m->flags, FLAGS_PF, false);
    m->flags = SetFlag(m->flags, FLAGS_SF, false);
    m->flags = SetFlag(m->flags, FLAGS_OF, false);
  } else {
    m->flags = SetFlag(m->flags, FLAGS_ZF, true);
    m->flags = SetFlag(m->flags, FLAGS_CF, true);
    m->flags = SetFlag(m->flags, FLAGS_PF, true);
    m->flags = SetFlag(m->flags, FLAGS_SF, false);
    m->flags = SetFlag(m->flags, FLAGS_OF, false);
    m->mxcsr |= kMxcsrIe;
    if (!(m->mxcsr & kMxcsrIm)) {
      HaltMachine(m, kMachineSimdException);
    }
  }
}

void OpComissVsWs(P) {
  bool isucomiss;
  u8 zf, cf, pf, ie;
  isucomiss = ~Opcode(rde) & 1;
  IGNORE_RACES_START();
  if (!Osz(rde)) {
    union FloatPun xf, yf;
    xf.i = Read32(XmmRexrReg(m, rde));
    yf.i = Read32(GetModrmRegisterXmmPointerRead4(A));
    if (!isunordered(xf.f, yf.f)) {
      zf = xf.f == yf.f;
      cf = xf.f < yf.f;
      pf = false;
      ie = false;
    } else {
      zf = cf = pf = ie = true;
    }
  } else {
    union DoublePun xd, yd;
    xd.i = Read64(XmmRexrReg(m, rde));
    yd.i = Read64(GetModrmRegisterXmmPointerRead8(A));
    if (!isunordered(xd.f, yd.f)) {
      zf = xd.f == yd.f;
      cf = xd.f < yd.f;
      pf = false;
      ie = false;
    } else {
      zf = cf = pf = ie = true;
    }
    if (IsMakingPath(m) && !isucomiss) {
      Jitter(A,
             "z4P"    // res0 = GetXmmOrMemPointer(RexbRm)
             "r0s1="  // sav1 = res0
             "z4Q"    // res0 = GetXmmPointer(RexrReg)
             "s0a2="  // arg2 = sav0 (machine)
             "s1a1="  // arg1 = sav1
             "t"      // arg0 = res0
             "c",     // call function
             ComissKernel);
    }
  }
  m->flags = SetFlag(m->flags, FLAGS_ZF, zf);
  m->flags = SetFlag(m->flags, FLAGS_PF, pf);
  m->flags = SetFlag(m->flags, FLAGS_CF, cf);
  m->flags = SetFlag(m->flags, FLAGS_SF, false);
  m->flags = SetFlag(m->flags, FLAGS_OF, false);
  if (!isucomiss) {
    m->mxcsr &= ~kMxcsrIe;
    if (ie) {
      m->mxcsr |= kMxcsrIe;
      if (!(m->mxcsr & kMxcsrIm)) {
        HaltMachine(m, kMachineSimdException);
      }
    }
  }
  IGNORE_RACES_END();
}

static void OpPsd(P, float fs(float x, float y), double fd(double x, double y),
                  void s1(u8 *, struct Machine *, long),
                  void d1(u8 *, struct Machine *, long)) {
  IGNORE_RACES_START();
  if (rde & RDE_VEX) {
    u8 x[32], y[32];
    unsigned i, n;
    GetAvxReg(m, Vreg(rde), Ymm(rde), x);
    if (Rep(rde) == 2) {
      union DoublePun a, b;
      if (IsModrmRegister(rde)) {
        b.i = Read64(m->xmm[RexbRm(rde)]);
      } else {
        b.i = Read64(ComputeReserveAddressRead8(A));
      }
      a.i = Read64(x);
      a.f = fd(a.f, b.f);
      Write64(x, a.i);
      PutAvxReg(m, RexrReg(rde), false, x);
    } else if (Rep(rde) == 3) {
      union FloatPun a, b;
      if (IsModrmRegister(rde)) {
        b.i = Read32(m->xmm[RexbRm(rde)]);
      } else {
        b.i = Read32(ComputeReserveAddressRead4(A));
      }
      a.i = Read32(x);
      a.f = fs(a.f, b.f);
      Write32(x, a.i);
      PutAvxReg(m, RexrReg(rde), false, x);
    } else if (Osz(rde)) {
      union DoublePun a, b;
      n = Ymm(rde) ? 32 : 16;
      GetAvxRm(A, y);
      for (i = 0; i < n; i += 8) {
        a.i = Read64(x + i);
        b.i = Read64(y + i);
        a.f = fd(a.f, b.f);
        Write64(x + i, a.i);
      }
      PutAvxReg(m, RexrReg(rde), Ymm(rde), x);
    } else {
      union FloatPun a, b;
      n = Ymm(rde) ? 32 : 16;
      GetAvxRm(A, y);
      for (i = 0; i < n; i += 4) {
        a.i = Read32(x + i);
        b.i = Read32(y + i);
        a.f = fs(a.f, b.f);
        Write32(x + i, a.i);
      }
      PutAvxReg(m, RexrReg(rde), Ymm(rde), x);
    }
  } else if (Rep(rde) == 2) {
    d1(GetModrmRegisterXmmPointerRead8(A), m, RexrReg(rde));
    if (IsMakingPath(m)) {
      Jitter(A,
             "z4P"    // res0 = GetXmmOrMemPointer(RexbRm)
             "a2i"    // arg2 = RexrReg(rde)
             "s0a1="  // arg1 = machine
             "t"      // arg0 = res0
             "m",     // call function (d1)
             RexrReg(rde), d1);
    }
  } else if (Rep(rde) == 3) {
    union FloatPun x, y;
    y.i = Read32(GetModrmRegisterXmmPointerRead4(A));
    x.i = Read32(XmmRexrReg(m, rde));
    x.f = fs(x.f, y.f);
    Write32(XmmRexrReg(m, rde), x.i);
    if (IsMakingPath(m)) {
      Jitter(A,
             "z4P"    // res0 = GetXmmOrMemPointer(RexbRm)
             "a2i"    // arg2 = RexrReg(rde)
             "s0a1="  // arg1 = machine
             "t"      // arg0 = res0
             "m",     // call function (d1)
             RexrReg(rde), s1);
    }
  } else if (Osz(rde)) {
    u8 *p;
    union DoublePun x[2], y[2];
    p = GetModrmRegisterXmmPointerRead16(A);
    y[0].i = Read64(p + 0 * 8);
    y[1].i = Read64(p + 1 * 8);
    p = XmmRexrReg(m, rde);
    x[0].i = Read64(p + 0 * 8);
    x[1].i = Read64(p + 1 * 8);
    x[0].f = fd(x[0].f, y[0].f);
    x[1].f = fd(x[1].f, y[1].f);
    Write64(p + 0 * 8, x[0].i);
    Write64(p + 1 * 8, x[1].i);
  } else {
    u8 *p;
    union FloatPun x[4], y[4];
    p = GetModrmRegisterXmmPointerRead16(A);
    y[0].i = Read32(p + 0 * 4);
    y[1].i = Read32(p + 1 * 4);
    y[2].i = Read32(p + 2 * 4);
    y[3].i = Read32(p + 3 * 4);
    p = XmmRexrReg(m, rde);
    x[0].i = Read32(p + 0 * 4);
    x[1].i = Read32(p + 1 * 4);
    x[2].i = Read32(p + 2 * 4);
    x[3].i = Read32(p + 3 * 4);
    x[0].f = fs(x[0].f, y[0].f);
    x[1].f = fs(x[1].f, y[1].f);
    x[2].f = fs(x[2].f, y[2].f);
    x[3].f = fs(x[3].f, y[3].f);
    Write32(p + 0 * 4, x[0].i);
    Write32(p + 1 * 4, x[1].i);
    Write32(p + 2 * 4, x[2].i);
    Write32(p + 3 * 4, x[3].i);
  }
  IGNORE_RACES_END();
}

static inline float Adds(float x, float y) {
  return x + y;
}

static inline double Addd(double x, double y) {
  return x + y;
}

void OpAddpsd(P) {
  OpPsd(A, Adds, Addd, OpPsdAdds1, OpPsdAddd1);
}

static inline float Subs(float x, float y) {
  return x - y;
}

static inline double Subd(double x, double y) {
  return x - y;
}

void OpSubpsd(P) {
  OpPsd(A, Subs, Subd, OpPsdSubs1, OpPsdSubd1);
}

static inline float Muls(float x, float y) {
  return x * y;
}

static inline double Muld(double x, double y) {
  return x * y;
}

void OpMulpsd(P) {
  OpPsd(A, Muls, Muld, OpPsdMuls1, OpPsdMuld1);
}

static inline float Divs(float x, float y) {
  return x / y;
}

static inline double Divd(double x, double y) {
  return x / y;
}

void OpDivpsd(P) {
  OpPsd(A, Divs, Divd, OpPsdDivs1, OpPsdDivd1);
}

static inline float Mins(float x, float y) {
  return MIN(x, y);
}

static inline double Mind(double x, double y) {
  return MIN(x, y);
}

void OpMinpsd(P) {
  OpPsd(A, Mins, Mind, OpPsdMins1, OpPsdMind1);
}

static inline float Maxs(float x, float y) {
  return MAX(x, y);
}

static inline double Maxd(double x, double y) {
  return MAX(x, y);
}

void OpMaxpsd(P) {
  OpPsd(A, Maxs, Maxd, OpPsdMaxs1, OpPsdMaxd1);
}

static int Cmps(int imm, float x, float y) {
  switch (imm) {
    case 0:
      return x == y ? -1 : 0;
    case 1:
      return x < y ? -1 : 0;
    case 2:
      return x <= y ? -1 : 0;
    case 3:
      return isnan(x) || isnan(y) ? -1 : 0;
    case 4:
      return x != y ? -1 : 0;
    case 5:
      return x >= y ? -1 : 0;
    case 6:
      return x > y ? -1 : 0;
    case 7:
      return !(isnan(x) || isnan(y)) ? -1 : 0;
    default:
      return 0;
  }
}

static i32 Cmpd(int imm, double x, double y) {
  switch (imm) {
    case 0:
      return x == y ? -1 : 0;
    case 1:
      return x < y ? -1 : 0;
    case 2:
      return x <= y ? -1 : 0;
    case 3:
      return isnan(x) || isnan(y) ? -1 : 0;
    case 4:
      return x != y ? -1 : 0;
    case 5:
      return x >= y ? -1 : 0;
    case 6:
      return x > y ? -1 : 0;
    case 7:
      return !(isnan(x) || isnan(y)) ? -1 : 0;
    default:
      return 0;
  }
}

void OpCmppsd(P) {
  IGNORE_RACES_START();
  int imm = uimm0;
  if (rde & RDE_VEX) {
    u8 x[32], y[32];
    unsigned i, n;
    GetAvxReg(m, Vreg(rde), Ymm(rde), x);
    if (Rep(rde) == 2) {
      union DoublePun a, b;
      if (IsModrmRegister(rde)) {
        b.i = Read64(m->xmm[RexbRm(rde)]);
      } else {
        b.i = Read64(ComputeReserveAddressRead8(A));
      }
      a.i = Read64(x);
      a.f = Cmpd(imm, a.f, b.f);
      Write64(x, a.i);
      PutAvxReg(m, RexrReg(rde), false, x);
    } else if (Rep(rde) == 3) {
      union FloatPun a, b;
      if (IsModrmRegister(rde)) {
        b.i = Read32(m->xmm[RexbRm(rde)]);
      } else {
        b.i = Read32(ComputeReserveAddressRead4(A));
      }
      a.i = Read32(x);
      a.f = Cmps(imm, a.f, b.f);
      Write32(x, a.i);
      PutAvxReg(m, RexrReg(rde), false, x);
    } else if (Osz(rde)) {
      union DoublePun a, b;
      n = Ymm(rde) ? 32 : 16;
      GetAvxRm(A, y);
      for (i = 0; i < n; i += 8) {
        a.i = Read64(x + i);
        b.i = Read64(y + i);
        a.f = Cmpd(imm, a.f, b.f);
        Write64(x + i, a.i);
      }
      PutAvxReg(m, RexrReg(rde), Ymm(rde), x);
    } else {
      union FloatPun a, b;
      n = Ymm(rde) ? 32 : 16;
      GetAvxRm(A, y);
      for (i = 0; i < n; i += 4) {
        a.i = Read32(x + i);
        b.i = Read32(y + i);
        a.f = Cmps(imm, a.f, b.f);
        Write32(x + i, a.i);
      }
      PutAvxReg(m, RexrReg(rde), Ymm(rde), x);
    }
  } else if (Rep(rde) == 2) {
    union DoublePun x, y;
    y.i = Read64(GetModrmRegisterXmmPointerRead8(A));
    x.i = Read64(XmmRexrReg(m, rde));
    x.f = Cmpd(imm, x.f, y.f);
    Write64(XmmRexrReg(m, rde), x.i);
  } else if (Rep(rde) == 3) {
    union FloatPun x, y;
    y.i = Read32(GetModrmRegisterXmmPointerRead4(A));
    x.i = Read32(XmmRexrReg(m, rde));
    x.f = Cmps(imm, x.f, y.f);
    Write32(XmmRexrReg(m, rde), x.i);
  } else if (Osz(rde)) {
    u8 *p;
    union DoublePun x[2], y[2];
    p = GetModrmRegisterXmmPointerRead16(A);
    y[0].i = Read64(p + 0 * 8);
    y[1].i = Read64(p + 1 * 8);
    p = XmmRexrReg(m, rde);
    x[0].i = Read64(p + 0 * 8);
    x[1].i = Read64(p + 1 * 8);
    x[0].f = Cmpd(imm, x[0].f, y[0].f);
    x[1].f = Cmpd(imm, x[1].f, y[1].f);
    Write64(p + 0 * 8, x[0].i);
    Write64(p + 1 * 8, x[1].i);
  } else {
    u8 *p;
    union FloatPun x[4], y[4];
    p = GetModrmRegisterXmmPointerRead16(A);
    y[0].i = Read32(p + 0 * 4);
    y[1].i = Read32(p + 1 * 4);
    y[2].i = Read32(p + 2 * 4);
    y[3].i = Read32(p + 3 * 4);
    p = XmmRexrReg(m, rde);
    x[0].i = Read32(p + 0 * 4);
    x[1].i = Read32(p + 1 * 4);
    x[2].i = Read32(p + 2 * 4);
    x[3].i = Read32(p + 3 * 4);
    x[0].f = Cmps(imm, x[0].f, y[0].f);
    x[1].f = Cmps(imm, x[1].f, y[1].f);
    x[2].f = Cmps(imm, x[2].f, y[2].f);
    x[3].f = Cmps(imm, x[3].f, y[3].f);
    Write32(p + 0 * 4, x[0].i);
    Write32(p + 1 * 4, x[1].i);
    Write32(p + 2 * 4, x[2].i);
    Write32(p + 3 * 4, x[3].i);
  }
  IGNORE_RACES_END();
}

static void OpAvxBit(P, int op) {
  u8 x[32], y[32];
  unsigned i, n;
  n = Ymm(rde) ? 32 : 16;
  GetAvxReg(m, Vreg(rde), Ymm(rde), x);
  GetAvxRm(A, y);
  for (i = 0; i < n; ++i) {
    switch (op) {
      case 0:
        x[i] &= y[i];
        break;
      case 1:
        x[i] = ~x[i] & y[i];
        break;
      case 2:
        x[i] |= y[i];
        break;
      case 3:
        x[i] ^= y[i];
        break;
    }
  }
  PutAvxReg(m, RexrReg(rde), Ymm(rde), x);
}

void OpAndpsd(P) {
  IGNORE_RACES_START();
  if (rde & RDE_VEX) {
    OpAvxBit(A, 0);
  } else {
    u64 x[2], y[2];
    memcpy(x, XmmRexrReg(m, rde), 16);
    memcpy(y, GetModrmRegisterXmmPointerRead16(A), 16);
    x[0] &= y[0];
    x[1] &= y[1];
    memcpy(XmmRexrReg(m, rde), x, 16);
  }
  IGNORE_RACES_END();
}

void OpAndnpsd(P) {
  IGNORE_RACES_START();
  if (rde & RDE_VEX) {
    OpAvxBit(A, 1);
  } else {
    u64 x[2], y[2];
    memcpy(x, XmmRexrReg(m, rde), 16);
    memcpy(y, GetModrmRegisterXmmPointerRead16(A), 16);
    x[0] = ~x[0] & y[0];
    x[1] = ~x[1] & y[1];
    memcpy(XmmRexrReg(m, rde), x, 16);
  }
  IGNORE_RACES_END();
}

void OpOrpsd(P) {
  IGNORE_RACES_START();
  if (rde & RDE_VEX) {
    OpAvxBit(A, 2);
  } else {
    u64 x[2], y[2];
    memcpy(x, XmmRexrReg(m, rde), 16);
    memcpy(y, GetModrmRegisterXmmPointerRead16(A), 16);
    x[0] |= y[0];
    x[1] |= y[1];
    memcpy(XmmRexrReg(m, rde), x, 16);
  }
  IGNORE_RACES_END();
}

void OpXorpsd(P) {
  IGNORE_RACES_START();
  if (rde & RDE_VEX) {
    OpAvxBit(A, 3);
  } else {
    u64 x[2], y[2];
    memcpy(x, XmmRexrReg(m, rde), 16);
    memcpy(y, GetModrmRegisterXmmPointerRead16(A), 16);
    x[0] ^= y[0];
    x[1] ^= y[1];
    memcpy(XmmRexrReg(m, rde), x, 16);
  }
  IGNORE_RACES_END();
}

void OpHaddpsd(P) {
  IGNORE_RACES_START();
  u8 *p;
  if (Rep(rde) == 2) {
    union FloatPun x[4], y[4], z[4];
    p = GetModrmRegisterXmmPointerRead16(A);
    y[0].i = Read32(p + 0 * 4);
    y[1].i = Read32(p + 1 * 4);
    y[2].i = Read32(p + 2 * 4);
    y[3].i = Read32(p + 3 * 4);
    p = XmmRexrReg(m, rde);
    x[0].i = Read32(p + 0 * 4);
    x[1].i = Read32(p + 1 * 4);
    x[2].i = Read32(p + 2 * 4);
    x[3].i = Read32(p + 3 * 4);
    z[0].f = x[0].f + x[1].f;
    z[1].f = x[2].f + x[3].f;
    z[2].f = y[0].f + y[1].f;
    z[3].f = y[2].f + y[3].f;
    Write32(p + 0 * 4, z[0].i);
    Write32(p + 1 * 4, z[1].i);
    Write32(p + 2 * 4, z[2].i);
    Write32(p + 3 * 4, z[3].i);
  } else if (Osz(rde)) {
    union DoublePun x[2], y[2], z[2];
    p = GetModrmRegisterXmmPointerRead16(A);
    y[0].i = Read64(p + 0 * 8);
    y[1].i = Read64(p + 1 * 8);
    p = XmmRexrReg(m, rde);
    x[0].i = Read64(p + 0 * 8);
    x[1].i = Read64(p + 1 * 8);
    z[0].f = x[0].f + x[1].f;
    z[1].f = y[0].f + y[1].f;
    Write64(p + 0 * 8, z[0].i);
    Write64(p + 1 * 8, z[1].i);
  } else {
    OpUdImpl(m);
  }
  IGNORE_RACES_END();
}

void OpHsubpsd(P) {
  IGNORE_RACES_START();
  u8 *p;
  if (Rep(rde) == 2) {
    union FloatPun x[4], y[4], z[4];
    p = GetModrmRegisterXmmPointerRead16(A);
    y[0].i = Read32(p + 0 * 4);
    y[1].i = Read32(p + 1 * 4);
    y[2].i = Read32(p + 2 * 4);
    y[3].i = Read32(p + 3 * 4);
    p = XmmRexrReg(m, rde);
    x[0].i = Read32(p + 0 * 4);
    x[1].i = Read32(p + 1 * 4);
    x[2].i = Read32(p + 2 * 4);
    x[3].i = Read32(p + 3 * 4);
    z[0].f = x[0].f - x[1].f;
    z[1].f = x[2].f - x[3].f;
    z[2].f = y[0].f - y[1].f;
    z[3].f = y[2].f - y[3].f;
    Write32(p + 0 * 4, z[0].i);
    Write32(p + 1 * 4, z[1].i);
    Write32(p + 2 * 4, z[2].i);
    Write32(p + 3 * 4, z[3].i);
  } else if (Osz(rde)) {
    union DoublePun x[2], y[2], z[2];
    p = GetModrmRegisterXmmPointerRead16(A);
    y[0].i = Read64(p + 0 * 8);
    y[1].i = Read64(p + 1 * 8);
    p = XmmRexrReg(m, rde);
    x[0].i = Read64(p + 0 * 8);
    x[1].i = Read64(p + 1 * 8);
    z[0].f = x[0].f - x[1].f;
    z[1].f = y[0].f - y[1].f;
    Write64(p + 0 * 8, z[0].i);
    Write64(p + 1 * 8, z[1].i);
  } else {
    OpUdImpl(m);
  }
  IGNORE_RACES_END();
}

void OpAddsubpsd(P) {
  IGNORE_RACES_START();
  u8 *p;
  if (Rep(rde) == 2) {
    union FloatPun x[4], y[4], z[4];
    p = GetModrmRegisterXmmPointerRead16(A);
    y[0].i = Read32(p + 0 * 4);
    y[1].i = Read32(p + 1 * 4);
    y[2].i = Read32(p + 2 * 4);
    y[3].i = Read32(p + 3 * 4);
    p = XmmRexrReg(m, rde);
    x[0].i = Read32(p + 0 * 4);
    x[1].i = Read32(p + 1 * 4);
    x[2].i = Read32(p + 2 * 4);
    x[3].i = Read32(p + 3 * 4);
    z[0].f = x[0].f - y[0].f;
    z[1].f = x[1].f + y[1].f;
    z[2].f = x[2].f - y[2].f;
    z[3].f = x[3].f + y[3].f;
    Write32(p + 0 * 4, z[0].i);
    Write32(p + 1 * 4, z[1].i);
    Write32(p + 2 * 4, z[2].i);
    Write32(p + 3 * 4, z[3].i);
  } else if (Osz(rde)) {
    union DoublePun x[2], y[2], z[2];
    p = GetModrmRegisterXmmPointerRead16(A);
    y[0].i = Read64(p + 0 * 8);
    y[1].i = Read64(p + 1 * 8);
    p = XmmRexrReg(m, rde);
    x[0].i = Read64(p + 0 * 8);
    x[1].i = Read64(p + 1 * 8);
    z[0].f = x[0].f - y[0].f;
    z[1].f = x[1].f + y[1].f;
    Write64(p + 0 * 8, z[0].i);
    Write64(p + 1 * 8, z[1].i);
  } else {
    OpUdImpl(m);
  }
  IGNORE_RACES_END();
}
