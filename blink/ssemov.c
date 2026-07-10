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
#include <string.h>

#include "blink/biosrom.h"
#include "blink/builtin.h"
#include "blink/endian.h"
#include "blink/intrin.h"
#include "blink/machine.h"
#include "blink/modrm.h"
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

static void GetAvxExtendSource(P, u8 p[16], unsigned n) {
  if (IsModrmRegister(rde)) {
    memcpy(p, m->xmm[RexbRm(rde)], n);
  } else {
    memcpy(p, ComputeReserveAddressRead(A, n), n);
  }
}

static void PutAvxRm(P, const u8 p[32]) {
  unsigned n = Ymm(rde) ? 32 : 16;
  if (IsModrmRegister(rde)) {
    PutAvxReg(m, RexbRm(rde), Ymm(rde), p);
  } else {
    memcpy(ComputeReserveAddressWrite(A, n), p, n);
  }
}

static u8 *GetAlignedAvxAddress(P, size_t n) {
  i64 v;
  u8 *p;
  if (IsModrmRegister(rde)) {
    return XmmRexbRm(m, rde);
  }
  v = ComputeAddress(A);
  SetReadAddr(m, v, n);
  if ((v & (n - 1)) || !(p = LookupAddress(m, v))) {
    ThrowSegmentationFault(m, v);
  }
  return p;
}

static u32 pmovmskb(const u8 p[16]) {
#if X86_INTRINSICS
  return __builtin_ia32_pmovmskb128(*(char_xmma_t *)p);
#else
  u32 i, m;
  for (m = i = 0; i < 16; ++i) {
    if (p[i] & 0x80) m |= 1 << i;
  }
  return m;
#endif
}

static void MovdquVdqWdq(P) {
  if (rde & RDE_VEX) {
    u8 x[32];
    IGNORE_RACES_START();
    GetAvxRm(A, x);
    PutAvxReg(m, RexrReg(rde), Ymm(rde), x);
    IGNORE_RACES_END();
    return;
  }
  IGNORE_RACES_START();
  memcpy(XmmRexrReg(m, rde), GetModrmRegisterXmmPointerRead16(A), 16);
  IGNORE_RACES_END();
  if (IsMakingPath(m)) {
    Jitter(A, "z4B"    // 128-bit GetRegOrMem
              "z4C");  // 128-bit PutReg
  }
}

static void MovdquWdqVdq(P) {
  if (rde & RDE_VEX) {
    u8 x[32];
    IGNORE_RACES_START();
    GetAvxReg(m, RexrReg(rde), Ymm(rde), x);
    PutAvxRm(A, x);
    IGNORE_RACES_END();
    return;
  }
  IGNORE_RACES_START();
  memcpy(GetModrmRegisterXmmPointerWrite16(A), XmmRexrReg(m, rde), 16);
  IGNORE_RACES_END();
  if (IsMakingPath(m)) {
    Jitter(A, "z4A"    // 128-bit GetReg
              "z4D");  // 128-bit PutRegOrMem
  }
}

static void MovupsVpsWps(P) {
  MovdquVdqWdq(A);
}

static void MovupsWpsVps(P) {
  MovdquWdqVdq(A);
}

static void MovupdVpsWps(P) {
  MovdquVdqWdq(A);
}

static void MovupdWpsVps(P) {
  MovdquWdqVdq(A);
}

void OpLddquVdqMdq(P) {
  MovdquVdqWdq(A);
}

void OpMovntiMdqpGdqp(P) {
  IGNORE_RACES_START();
  if (Rexw(rde)) {
    memcpy(ComputeReserveAddressWrite8(A), XmmRexrReg(m, rde), 8);
  } else {
    memcpy(ComputeReserveAddressWrite4(A), XmmRexrReg(m, rde), 4);
  }
  IGNORE_RACES_END();
}

static void MovdqaVdqWdq(P) {
  if (rde & RDE_VEX) {
    u8 x[32], *p;
    unsigned n;
    n = Ymm(rde) ? 32 : 16;
    IGNORE_RACES_START();
    if (IsModrmRegister(rde)) {
      GetAvxReg(m, RexbRm(rde), Ymm(rde), x);
    } else {
      p = GetAlignedAvxAddress(A, n);
      memcpy(x, p, n);
      if (n < 32) memset(x + n, 0, 32 - n);
    }
    PutAvxReg(m, RexrReg(rde), Ymm(rde), x);
    IGNORE_RACES_END();
    return;
  }
  IGNORE_RACES_START();
  memcpy(XmmRexrReg(m, rde), GetXmmAddress(A), 16);
  IGNORE_RACES_END();
  if (IsMakingPath(m)) {
    Jitter(A, "z4B"    // 128-bit GetRegOrMem
              "z4C");  // 128-bit PutReg
  }
}

static void MovdqaWdqVdq(P) {
  u8 *dst;
  if (rde & RDE_VEX) {
    u8 x[32];
    unsigned n;
    n = Ymm(rde) ? 32 : 16;
    IGNORE_RACES_START();
    GetAvxReg(m, RexrReg(rde), Ymm(rde), x);
    if (IsModrmRegister(rde)) {
      PutAvxReg(m, RexbRm(rde), Ymm(rde), x);
    } else {
      dst = GetAlignedAvxAddress(A, n);
      if (!IsRomAddress(m, dst)) {
        memcpy(dst, x, n);
      }
      SetWriteAddr(m, ComputeAddress(A), n);
    }
    IGNORE_RACES_END();
    return;
  }
  IGNORE_RACES_START();
  dst = GetXmmAddress(A);
  if (!IsRomAddress(m, dst)) {
    memcpy(dst, XmmRexrReg(m, rde), 16);
  }
  IGNORE_RACES_END();
  if (IsMakingPath(m)) {
    Jitter(A, "z4A"    // 128-bit GetReg
              "z4D");  // 128-bit PutRegOrMem
  }
}

static void MovntdqMdqVdq(P) {
  MovdqaWdqVdq(A);
}

static void MovntpsMpsVps(P) {
  MovdqaWdqVdq(A);
}

static void MovntpdMpdVpd(P) {
  MovdqaWdqVdq(A);
}

void OpMovntdqaVdqMdq(P) {
  if (!Osz(rde) || IsModrmRegister(rde) ||
      ((rde & RDE_VEX) && Vreg(rde))) {
    OpUdImpl(m);
  }
  MovdqaVdqWdq(A);
}

static void MovqPqQq(P) {
  IGNORE_RACES_START();
  memcpy(MmReg(m, rde), GetModrmRegisterMmPointerRead8(A), 8);
  IGNORE_RACES_END();
}

static void MovqQqPq(P) {
  IGNORE_RACES_START();
  memcpy(GetModrmRegisterMmPointerWrite8(A), MmReg(m, rde), 8);
  IGNORE_RACES_END();
}

static void MovqVdqEqp(P) {
  if (rde & RDE_VEX) {
    memset(XmmRexrReg(m, rde), 0, 16);
    memset(m->ymmh[RexrReg(rde)], 0, 16);
  }
  IGNORE_RACES_START();
  memcpy(XmmRexrReg(m, rde), GetModrmRegisterWordPointerRead8(A), 8);
  IGNORE_RACES_END();
  memset(XmmRexrReg(m, rde) + 8, 0, 8);
  if (IsMakingPath(m)) {
    Jitter(A,
           "z3B"   // res0 = GetRegOrMem[force64bit](RexbRm)
           "r1i"   // res1 = zero
           "z4C",  // PutReg[force128bit](RexrReg, res0, res1)
           0);
  }
}

static void MovdVdqEd(P) {
  memset(XmmRexrReg(m, rde), 0, 16);
  if (rde & RDE_VEX) {
    memset(m->ymmh[RexrReg(rde)], 0, 16);
  }
  IGNORE_RACES_START();
  memcpy(XmmRexrReg(m, rde), GetModrmRegisterWordPointerRead4(A), 4);
  IGNORE_RACES_END();
}

static void MovqPqEqp(P) {
  IGNORE_RACES_START();
  memcpy(MmReg(m, rde), GetModrmRegisterWordPointerRead8(A), 8);
  IGNORE_RACES_END();
}

static void MovdPqEd(P) {
  IGNORE_RACES_START();
  memcpy(MmReg(m, rde), GetModrmRegisterWordPointerRead4(A), 4);
  IGNORE_RACES_END();
  memset(MmReg(m, rde) + 4, 0, 4);
}

static void MovdEdVdq(P) {
  if (IsModrmRegister(rde)) {
    Put64(RegRexbRm(m, rde), Read32(XmmRexrReg(m, rde)));
  } else {
    IGNORE_RACES_START();
    memcpy(ComputeReserveAddressWrite4(A), XmmRexrReg(m, rde), 4);
    IGNORE_RACES_END();
  }
}

static void MovqEqpVdq(P) {
  IGNORE_RACES_START();
  memcpy(GetModrmRegisterWordPointerWrite8(A), XmmRexrReg(m, rde), 8);
  IGNORE_RACES_END();
  if (IsMakingPath(m)) {
    Jitter(A, "z4A"      // res0,res1 = GetReg[force128bit](RexrReg)
              "r0z3D");  // PutRegOrMem[force64bit](RexbRm, res0)
  }
}

static void MovdEdPq(P) {
  if (IsModrmRegister(rde)) {
    Put64(RegRexbRm(m, rde), Read32(MmReg(m, rde)));
  } else {
    IGNORE_RACES_START();
    memcpy(ComputeReserveAddressWrite4(A), MmReg(m, rde), 4);
    IGNORE_RACES_END();
  }
}

static void MovqEqpPq(P) {
  IGNORE_RACES_START();
  memcpy(GetModrmRegisterWordPointerWrite8(A), MmReg(m, rde), 8);
  IGNORE_RACES_END();
}

static void MovntqMqPq(P) {
  IGNORE_RACES_START();
  memcpy(ComputeReserveAddressWrite8(A), MmReg(m, rde), 8);
  IGNORE_RACES_END();
}

static void MovqVqWq(P) {
  IGNORE_RACES_START();
  memcpy(XmmRexrReg(m, rde), GetModrmRegisterXmmPointerRead8(A), 8);
  IGNORE_RACES_END();
  memset(XmmRexrReg(m, rde) + 8, 0, 8);
}

static void MovssVpsWps(P) {
  if (rde & RDE_VEX) {
    u8 x[32];
    GetAvxReg(m, Vreg(rde), false, x);
    if (IsModrmRegister(rde)) {
      memcpy(x, XmmRexbRm(m, rde), 4);
    } else {
      IGNORE_RACES_START();
      memcpy(x, ComputeReserveAddressRead4(A), 4);
      IGNORE_RACES_END();
    }
    PutAvxReg(m, RexrReg(rde), false, x);
    return;
  }
  if (IsModrmRegister(rde)) {
    memcpy(XmmRexrReg(m, rde), XmmRexbRm(m, rde), 4);
  } else {
    IGNORE_RACES_START();
    memcpy(XmmRexrReg(m, rde), ComputeReserveAddressRead4(A), 4);
    IGNORE_RACES_END();
    memset(XmmRexrReg(m, rde) + 4, 0, 12);
  }
}

static void MovssWpsVps(P) {
  if ((rde & RDE_VEX) && IsModrmRegister(rde)) {
    memcpy(XmmRexbRm(m, rde), XmmRexrReg(m, rde), 4);
    memset(m->ymmh[RexbRm(rde)], 0, 16);
    return;
  }
  IGNORE_RACES_START();
  memcpy(GetModrmRegisterXmmPointerWrite4(A), XmmRexrReg(m, rde), 4);
  IGNORE_RACES_END();
}

static void MovsdVpsWps(P) {
  if (rde & RDE_VEX) {
    u8 x[32];
    GetAvxReg(m, Vreg(rde), false, x);
    if (IsModrmRegister(rde)) {
      memcpy(x, XmmRexbRm(m, rde), 8);
    } else {
      IGNORE_RACES_START();
      memcpy(x, ComputeReserveAddressRead8(A), 8);
      IGNORE_RACES_END();
    }
    PutAvxReg(m, RexrReg(rde), false, x);
    return;
  }
  if (IsModrmRegister(rde)) {
    memcpy(XmmRexrReg(m, rde), XmmRexbRm(m, rde), 8);
  } else {
    IGNORE_RACES_START();
    memcpy(XmmRexrReg(m, rde), ComputeReserveAddressRead8(A), 8);
    IGNORE_RACES_END();
    memset(XmmRexrReg(m, rde) + 8, 0, 8);
    if (IsMakingPath(m)) {
      Jitter(A,
             "z3B"   // res0 = Get.....Mem[force64bit](RexbRm)
             "r1i"   // res1 = 0
             "z4C",  // 128-bit PutReg
             (u64)0);
    }
  }
}

static void MovsdWpsVps(P) {
  if ((rde & RDE_VEX) && IsModrmRegister(rde)) {
    memcpy(XmmRexbRm(m, rde), XmmRexrReg(m, rde), 8);
    memset(m->ymmh[RexbRm(rde)], 0, 16);
    return;
  }
  IGNORE_RACES_START();
  memcpy(GetModrmRegisterXmmPointerWrite8(A), XmmRexrReg(m, rde), 8);
  IGNORE_RACES_END();
  if (IsMakingPath(m)) {
    Jitter(A,
           "z4P"    // res0 = GetXmmOrMemPointer(RexbRm)
           "a2i"    // arg2 = RexrReg(rde)
           "s0a1="  // arg1 = machine
           "t"      // arg0 = res0
           "m",     // call function (d1)
           RexrReg(rde), MovsdWpsVpsOp);
  }
}

static void MovhlpsVqUq(P) {
  memcpy(XmmRexrReg(m, rde), XmmRexbRm(m, rde) + 8, 8);
}

static void MovlpsVqMq(P) {
  IGNORE_RACES_START();
  memcpy(XmmRexrReg(m, rde), ComputeReserveAddressRead8(A), 8);
  IGNORE_RACES_END();
}

static void MovlpdVqMq(P) {
  IGNORE_RACES_START();
  memcpy(XmmRexrReg(m, rde), ComputeReserveAddressRead8(A), 8);
  IGNORE_RACES_END();
}

static void MovddupVqWq(P) {
  u8 *src = GetModrmRegisterXmmPointerRead8(A);
  IGNORE_RACES_START();
  memcpy(XmmRexrReg(m, rde) + 0, src, 8);
  memcpy(XmmRexrReg(m, rde) + 8, src, 8);
  IGNORE_RACES_END();
}

static void MovsldupVqWq(P) {
  u8 *dst, *src;
  dst = XmmRexrReg(m, rde);
  src = GetModrmRegisterXmmPointerRead16(A);
  IGNORE_RACES_START();
  memcpy(dst + 0 + 0, src + 0, 4);
  memcpy(dst + 0 + 4, src + 0, 4);
  memcpy(dst + 8 + 0, src + 8, 4);
  memcpy(dst + 8 + 4, src + 8, 4);
  IGNORE_RACES_END();
}

static void MovlpsMqVq(P) {
  IGNORE_RACES_START();
  memcpy(ComputeReserveAddressWrite8(A), XmmRexrReg(m, rde), 8);
  IGNORE_RACES_END();
}

static void MovlpdMqVq(P) {
  IGNORE_RACES_START();
  memcpy(ComputeReserveAddressWrite8(A), XmmRexrReg(m, rde), 8);
  IGNORE_RACES_END();
}

static void MovlhpsVqUq(P) {
  memcpy(XmmRexrReg(m, rde) + 8, XmmRexbRm(m, rde), 8);
}

static void MovhpsVqMq(P) {
  IGNORE_RACES_START();
  memcpy(XmmRexrReg(m, rde) + 8, ComputeReserveAddressRead8(A), 8);
  IGNORE_RACES_END();
}

static void MovhpdVqMq(P) {
  IGNORE_RACES_START();
  memcpy(XmmRexrReg(m, rde) + 8, ComputeReserveAddressRead8(A), 8);
  IGNORE_RACES_END();
}

static void MovshdupVqWq(P) {
  u8 *dst, *src;
  dst = XmmRexrReg(m, rde);
  src = GetModrmRegisterXmmPointerRead16(A);
  IGNORE_RACES_START();
  memcpy(dst + 0 + 0, src + 04, 4);
  memcpy(dst + 0 + 4, src + 04, 4);
  memcpy(dst + 8 + 0, src + 12, 4);
  memcpy(dst + 8 + 4, src + 12, 4);
  IGNORE_RACES_END();
}

static void MovhpsMqVq(P) {
  IGNORE_RACES_START();
  memcpy(ComputeReserveAddressWrite8(A), XmmRexrReg(m, rde) + 8, 8);
  IGNORE_RACES_END();
}

static void MovhpdMqVq(P) {
  IGNORE_RACES_START();
  memcpy(ComputeReserveAddressWrite8(A), XmmRexrReg(m, rde) + 8, 8);
  IGNORE_RACES_END();
}

static void MovqWqVq(P) {
  if (IsModrmRegister(rde)) {
    memcpy(XmmRexbRm(m, rde), XmmRexrReg(m, rde), 8);
    memset(XmmRexbRm(m, rde) + 8, 0, 8);
  } else {
    IGNORE_RACES_START();
    memcpy(ComputeReserveAddressWrite8(A), XmmRexrReg(m, rde), 8);
    IGNORE_RACES_END();
  }
}

static void Movq2dqVdqNq(P) {
  memcpy(XmmRexrReg(m, rde), MmRm(m, rde), 8);
  memset(XmmRexrReg(m, rde) + 8, 0, 8);
}

static void Movdq2qPqUq(P) {
  memcpy(MmReg(m, rde), XmmRexbRm(m, rde), 8);
}

static void MovapsVpsWps(P) {
  MovdqaVdqWdq(A);
}

static void MovapdVpdWpd(P) {
  MovdqaVdqWdq(A);
}

static void MovapsWpsVps(P) {
  MovdqaWdqVdq(A);
}

static void MovapdWpdVpd(P) {
  MovdqaWdqVdq(A);
}

void OpMovWpsVps(P) {
  switch (Rep(rde) | Osz(rde)) {
    case 0:
      MovupsWpsVps(A);
      break;
    case 1:
      MovupdWpsVps(A);
      break;
    case 2:
      MovsdWpsVps(A);  // hot
      break;
    case 3:
      MovssWpsVps(A);
      break;
    default:
      __builtin_unreachable();
  }
}

void OpMov0f28(P) {
  if (!Osz(rde)) {
    MovapsVpsWps(A);
  } else {
    MovapdVpdWpd(A);
  }
}

void OpMov0f6e(P) {
  if (Osz(rde)) {
    if (Rexw(rde)) {
      MovqVdqEqp(A);
    } else {
      MovdVdqEd(A);
    }
  } else {
    if (Rexw(rde)) {
      MovqPqEqp(A);
    } else {
      MovdPqEd(A);
    }
  }
}

void OpMov0f6f(P) {
  if (Osz(rde)) {
    MovdqaVdqWdq(A);
  } else if (Rep(rde) == 3) {
    MovdquVdqWdq(A);
  } else {
    MovqPqQq(A);
  }
}

void OpMov0fE7(P) {
  if (!Osz(rde)) {
    MovntqMqPq(A);
  } else {
    MovntdqMdqVdq(A);
  }
}

void OpMov0f7e(P) {
  if (Rep(rde) == 3) {
    MovqVqWq(A);
  } else if (Osz(rde)) {
    if (Rexw(rde)) {
      MovqEqpVdq(A);
    } else {
      MovdEdVdq(A);
    }
  } else {
    if (Rexw(rde)) {
      MovqEqpPq(A);
    } else {
      MovdEdPq(A);
    }
  }
}

void OpMov0f7f(P) {
  if (Rep(rde) == 3) {
    MovdquWdqVdq(A);
  } else if (Osz(rde)) {
    MovdqaWdqVdq(A);
  } else {
    MovqQqPq(A);
  }
}

void OpMov0f10(P) {
  switch (Rep(rde) | Osz(rde)) {
    case 0:
      MovupsVpsWps(A);
      break;
    case 1:
      MovupdVpsWps(A);
      break;
    case 2:
      MovsdVpsWps(A);
      break;
    case 3:
      MovssVpsWps(A);
      break;
    default:
      __builtin_unreachable();
  }
}

void OpMov0f29(P) {
  if (!Osz(rde)) {
    MovapsWpsVps(A);
  } else {
    MovapdWpdVpd(A);
  }
}

void OpMov0f2b(P) {
  if (!Osz(rde)) {
    MovntpsMpsVps(A);
  } else {
    MovntpdMpdVpd(A);
  }
}

void OpMov0f12(P) {
  switch (Rep(rde) | Osz(rde)) {
    case 0:
      if (IsModrmRegister(rde)) {
        MovhlpsVqUq(A);
      } else {
        MovlpsVqMq(A);
      }
      break;
    case 1:
      MovlpdVqMq(A);
      break;
    case 2:
      MovddupVqWq(A);
      break;
    case 3:
      MovsldupVqWq(A);
      break;
    default:
      __builtin_unreachable();
  }
}

void OpMov0f13(P) {
  if (Osz(rde)) {
    MovlpdMqVq(A);
  } else {
    MovlpsMqVq(A);
  }
}

void OpMov0f16(P) {
  switch (Rep(rde) | Osz(rde)) {
    case 0:
      if (IsModrmRegister(rde)) {
        MovlhpsVqUq(A);
      } else {
        MovhpsVqMq(A);
      }
      break;
    case 1:
      MovhpdVqMq(A);
      break;
    case 3:
      MovshdupVqWq(A);
      break;
    default:
      OpUdImpl(m);
      break;
  }
}

void OpMov0f17(P) {
  if (Osz(rde)) {
    MovhpdMqVq(A);
  } else {
    MovhpsMqVq(A);
  }
}

void OpMov0fD6(P) {
  if (Rep(rde) == 3) {
    Movq2dqVdqNq(A);
  } else if (Rep(rde) == 2) {
    Movdq2qPqUq(A);
  } else if (Osz(rde)) {
    MovqWqVq(A);
  } else {
    OpUdImpl(m);
  }
}

void OpPmovmskbGdqpNqUdq(P) {
  if ((rde & RDE_VEX) && Ymm(rde)) {
    u8 x[32];
    u32 mask;
    GetAvxRm(A, x);
    mask = pmovmskb(x);
    mask |= pmovmskb(x + 16) << 16;
    Put64(RegRexrReg(m, rde), mask);
  } else {
    Put64(RegRexrReg(m, rde),
          pmovmskb(XmmRexbRm(m, rde)) & (Osz(rde) ? 0xffff : 0xff));
  }
}

void OpAvxPmovsx(P) {
  u8 src[16], dst[32];
  unsigned i, n, elems;
  bool sign;
  if (!Osz(rde) || ((rde & RDE_VEX) && Vreg(rde))) {
    OpUdImpl(m);
  }
  sign = !(Mopcode(rde) & 0x10);
  n = Ymm(rde) ? 32 : 16;
  elems = 0;
  switch (Mopcode(rde) & 0x2ff) {
    case 0x220:
    case 0x230:
      elems = n / 2;
      GetAvxExtendSource(A, src, elems);
      for (i = 0; i < elems; ++i) {
        Put16(dst + i * 2, sign ? (i16)(i8)src[i] : src[i]);
      }
      break;
    case 0x221:
    case 0x231:
      elems = n / 4;
      GetAvxExtendSource(A, src, elems);
      for (i = 0; i < elems; ++i) {
        Put32(dst + i * 4, sign ? (i32)(i8)src[i] : src[i]);
      }
      break;
    case 0x222:
    case 0x232:
      elems = n / 8;
      GetAvxExtendSource(A, src, elems);
      for (i = 0; i < elems; ++i) {
        Put64(dst + i * 8, sign ? (i64)(i8)src[i] : src[i]);
      }
      break;
    case 0x223:
    case 0x233:
      elems = n / 4;
      GetAvxExtendSource(A, src, elems * 2);
      for (i = 0; i < elems; ++i) {
        Put32(dst + i * 4,
              sign ? (i32)(i16)Read16(src + i * 2) : Read16(src + i * 2));
      }
      break;
    case 0x224:
    case 0x234:
      elems = n / 8;
      GetAvxExtendSource(A, src, elems * 2);
      for (i = 0; i < elems; ++i) {
        Put64(dst + i * 8,
              sign ? (i64)(i16)Read16(src + i * 2) : Read16(src + i * 2));
      }
      break;
    case 0x225:
    case 0x235:
      elems = n / 8;
      GetAvxExtendSource(A, src, elems * 4);
      for (i = 0; i < elems; ++i) {
        Put64(dst + i * 8,
              sign ? (i64)(i32)Read32(src + i * 4) : Read32(src + i * 4));
      }
      break;
    default:
      OpUdImpl(m);
      return;
  }
  if (rde & RDE_VEX) {
    PutAvxReg(m, RexrReg(rde), Ymm(rde), dst);
  } else {
    memcpy(XmmRexrReg(m, rde), dst, 16);
  }
}

void OpAvxMaskMov(P) {
  u8 x[32], mask[32], mem[32];
  u8 *p;
  unsigned i, n, z;
  if (IsModrmRegister(rde)) {
    OpUdImpl(m);
    return;
  }
  n = Ymm(rde) ? 32 : 16;
  z = Rexw(rde) ? 8 : 4;
  GetAvxReg(m, Vreg(rde), Ymm(rde), mask);
  switch (Mopcode(rde)) {
    case 0x28c:
      memcpy(mem, ComputeReserveAddressRead(A, n), n);
      memset(x, 0, sizeof(x));
      for (i = 0; i < n; i += z) {
        if (Rexw(rde) ? Read64(mask + i) >> 63 : Read32(mask + i) >> 31) {
          memcpy(x + i, mem + i, z);
        }
      }
      PutAvxReg(m, RexrReg(rde), Ymm(rde), x);
      break;
    case 0x28e:
      GetAvxReg(m, RexrReg(rde), Ymm(rde), x);
      p = ComputeReserveAddressWrite(A, n);
      for (i = 0; i < n; i += z) {
        if (Rexw(rde) ? Read64(mask + i) >> 63 : Read32(mask + i) >> 31) {
          memcpy(p + i, x + i, z);
        }
      }
      break;
    default:
      OpUdImpl(m);
      return;
  }
}

void OpAvxBroadcast(P) {
  u8 x[32], v[16];
  unsigned i, n, z;
  n = Ymm(rde) ? 32 : 16;
  switch (Mopcode(rde)) {
    case 0x278:
      z = 1;
      if (IsModrmRegister(rde)) {
        v[0] = m->xmm[RexbRm(rde)][0];
      } else {
        v[0] = Read8(ComputeReserveAddressRead1(A));
      }
      break;
    case 0x279:
      z = 2;
      if (IsModrmRegister(rde)) {
        memcpy(v, m->xmm[RexbRm(rde)], 2);
      } else {
        memcpy(v, ComputeReserveAddressRead(A, 2), 2);
      }
      break;
    case 0x218:
    case 0x258:
      z = 4;
      if (IsModrmRegister(rde)) {
        memcpy(v, m->xmm[RexbRm(rde)], 4);
      } else {
        memcpy(v, ComputeReserveAddressRead4(A), 4);
      }
      break;
    case 0x219:
      if (!(rde & RDE_VEX) || !Osz(rde) || !Ymm(rde) || Vreg(rde) ||
          Rexw(rde)) {
        OpUdImpl(m);
        return;
      }
      z = 8;
      if (IsModrmRegister(rde)) {
        memcpy(v, m->xmm[RexbRm(rde)], 8);
      } else {
        memcpy(v, ComputeReserveAddressRead8(A), 8);
      }
      break;
    case 0x259:
      z = 8;
      if (IsModrmRegister(rde)) {
        memcpy(v, m->xmm[RexbRm(rde)], 8);
      } else {
        memcpy(v, ComputeReserveAddressRead8(A), 8);
      }
      break;
    case 0x21a:
    case 0x25a:
      if (!Ymm(rde) || IsModrmRegister(rde)) {
        OpUdImpl(m);
        return;
      }
      z = 16;
      memcpy(v, ComputeReserveAddressRead(A, 16), 16);
      break;
    default:
      OpUdImpl(m);
      return;
  }
  for (i = 0; i < n; i += z) {
    memcpy(x + i, v, z);
  }
  PutAvxReg(m, RexrReg(rde), Ymm(rde), x);
}

void OpAvxInsertExtract128(P) {
  u8 x[32], y[16];
  unsigned lane;
  if (!(rde & RDE_VEX) || !Osz(rde) || !Ymm(rde) || Rexw(rde)) {
    OpUdImpl(m);
    return;
  }
  lane = (uimm0 & 1) * 16;
  switch (Mopcode(rde)) {
    case 0x318:
    case 0x338:
      GetAvxReg(m, Vreg(rde), true, x);
      if (IsModrmRegister(rde)) {
        memcpy(y, m->xmm[RexbRm(rde)], 16);
      } else {
        memcpy(y, ComputeReserveAddressRead(A, 16), 16);
      }
      memcpy(x + lane, y, 16);
      PutAvxReg(m, RexrReg(rde), true, x);
      break;
    case 0x319:
    case 0x339:
      if (Vreg(rde)) {
        OpUdImpl(m);
        return;
      }
      GetAvxReg(m, RexrReg(rde), true, x);
      if (IsModrmRegister(rde)) {
        memcpy(m->xmm[RexbRm(rde)], x + lane, 16);
        memset(m->ymmh[RexbRm(rde)], 0, 16);
      } else {
        memcpy(ComputeReserveAddressWrite(A, 16), x + lane, 16);
      }
      break;
    default:
      OpUdImpl(m);
  }
}

void OpAvxPerm2x128(P) {
  u8 x[32], y[32], z[32];
  unsigned i, sel[2];
  if (!Ymm(rde)) {
    OpUdImpl(m);
    return;
  }
  GetAvxReg(m, Vreg(rde), true, x);
  GetAvxRm(A, y);
  sel[0] = uimm0 & 3;
  sel[1] = (uimm0 >> 4) & 3;
  memset(z, 0, sizeof(z));
  for (i = 0; i < 2; ++i) {
    if (!(uimm0 & (8 << (i * 4)))) {
      switch (sel[i]) {
        case 0:
          memcpy(z + i * 16, x, 16);
          break;
        case 1:
          memcpy(z + i * 16, x + 16, 16);
          break;
        case 2:
          memcpy(z + i * 16, y, 16);
          break;
        case 3:
          memcpy(z + i * 16, y + 16, 16);
          break;
      }
    }
  }
  PutAvxReg(m, RexrReg(rde), true, z);
}

void OpMaskMovDiXmmRegXmmRm(P) {
  void *p[2];
  u64 v;
  unsigned i, n;
  u8 *mem, b[16];
  v = AddressDi(A);
  n = Osz(rde) ? 16 : 8;
  mem = BeginStore(m, v, n, p, b);
  for (i = 0; i < n; ++i) {
    if (XmmRexbRm(m, rde)[i] & 0x80) {
      mem[i] = XmmRexrReg(m, rde)[i];
    }
  }
  EndStore(m, v, n, p, b);
}
