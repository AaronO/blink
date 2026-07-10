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
#include "blink/sse.h"

#include <string.h>

#include "blink/case.h"
#include "blink/endian.h"
#include "blink/flags.h"
#include "blink/intrin.h"
#include "blink/likely.h"
#include "blink/machine.h"
#include "blink/macros.h"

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

static void MmxPaddusb(u8 x[8], const u8 y[8]) {
  unsigned i;
  for (i = 0; i < 8; ++i) {
    x[i] = MIN(255, x[i] + y[i]);
  }
}

static void MmxPsubusb(u8 x[8], const u8 y[8]) {
  unsigned i;
  for (i = 0; i < 8; ++i) {
    x[i] = MIN(255, MAX(0, x[i] - y[i]));
  }
}

static void MmxPsubsb(u8 x[8], const u8 y[8]) {
  unsigned i;
  for (i = 0; i < 8; ++i) {
    x[i] = MAX(-128, MIN(127, (i8)x[i] - (i8)y[i]));
  }
}

static void MmxPaddsb(u8 x[8], const u8 y[8]) {
  unsigned i;
  for (i = 0; i < 8; ++i) {
    x[i] = MAX(-128, MIN(127, (i8)x[i] + (i8)y[i]));
  }
}

static void MmxPmulhrsw(u8 x[8], const u8 y[8]) {
  i16 a, b;
  unsigned i;
  for (i = 0; i < 4; ++i) {
    a = Get16(x + i * 2);
    b = Get16(y + i * 2);
    Put16(x + i * 2, (((a * b) >> 14) + 1) >> 1);
  }
}

static void MmxPmaddubsw(u8 x[8], const u8 y[8]) {
  unsigned i;
  for (i = 0; i < 4; ++i) {
    Put16(x + i * 2,
          MAX(-32768, MIN(32767, (x[i * 2 + 0] * (i8)y[i * 2 + 0] +
                                  x[i * 2 + 1] * (i8)y[i * 2 + 1]))));
  }
}

static void MmxPsraw(u8 x[8], unsigned k) {
  unsigned i;
  if (k > 15) k = 15;
  for (i = 0; i < 4; ++i) {
    Put16(x + i * 2, (i16)Get16(x + i * 2) >> k);
  }
}

static void MmxPsrad(u8 x[8], unsigned k) {
  unsigned i;
  if (k > 31) k = 31;
  for (i = 0; i < 2; ++i) {
    Put32(x + i * 4, (i32)Get32(x + i * 4) >> k);
  }
}

static void MmxPsrlw(u8 x[8], unsigned k) {
  unsigned i;
  if (k < 16) {
    for (i = 0; i < 4; ++i) {
      Put16(x + i * 2, Get16(x + i * 2) >> k);
    }
  } else {
    memset(x, 0, 8);
  }
}

static void MmxPsllw(u8 x[8], unsigned k) {
  unsigned i;
  if (k <= 15) {
    for (i = 0; i < 4; ++i) {
      Put16(x + i * 2, Get16(x + i * 2) << k);
    }
  } else {
    memset(x, 0, 8);
  }
}

static void MmxPsrld(u8 x[8], unsigned k) {
  unsigned i;
  if (k <= 31) {
    for (i = 0; i < 2; ++i) {
      Put32(x + i * 4, Get32(x + i * 4) >> k);
    }
  } else {
    memset(x, 0, 8);
  }
}

static void MmxPslld(u8 x[8], unsigned k) {
  unsigned i;
  if (k <= 31) {
    for (i = 0; i < 2; ++i) {
      Put32(x + i * 4, Get32(x + i * 4) << k);
    }
  } else {
    memset(x, 0, 8);
  }
}

static void MmxPsrlq(u8 x[8], unsigned k) {
  if (k <= 63) {
    Put64(x, Get64(x) >> k);
  } else {
    memset(x, 0, 8);
  }
}

static void MmxPsllq(u8 x[8], unsigned k) {
  if (k <= 63) {
    Put64(x, Get64(x) << k);
  } else {
    memset(x, 0, 8);
  }
}

static void MmxPslldq(u8 x[8], unsigned k) {
  u8 t[8];
  unsigned i;
  if (k > 8) k = 8;
  for (i = 0; i < k; ++i) t[i] = 0;
  for (i = 0; i < 8 - k; ++i) t[k + i] = x[i];
  memcpy(x, t, 8);
}

static void MmxPsrldq(u8 x[8], unsigned k) {
  u8 t[8];
  if (k > 8) k = 8;
  memcpy(t, x + k, 8 - k);
  memset(t + (8 - k), 0, k);
  memcpy(x, t, 8);
}

static void MmxPalignr(u8 x[8], const u8 y[8], unsigned k) {
  u8 t[24];
  memcpy(t, y, 8);
  memcpy(t + 8, x, 8);
  memset(t + 16, 0, 8);
  memcpy(x, t + MIN(k, 16), 8);
}

static void MmxPsubd(u8 x[8], const u8 y[8]) {
  unsigned i;
  for (i = 0; i < 2; ++i) {
    Put32(x + i * 4, Get32(x + i * 4) - Get32(y + i * 4));
  }
}

static void MmxPaddd(u8 x[8], const u8 y[8]) {
  unsigned i;
  for (i = 0; i < 2; ++i) {
    Put32(x + i * 4, Get32(x + i * 4) + Get32(y + i * 4));
  }
}

static void MmxPaddq(u8 x[8], const u8 y[8]) {
  Put64(x, Get64(x) + Get64(y));
}

static void MmxPsubq(u8 x[8], const u8 y[8]) {
  Put64(x, Get64(x) - Get64(y));
}

static void MmxPsubusw(u8 x[8], const u8 y[8]) {
  unsigned i;
  for (i = 0; i < 4; ++i) {
    Put16(x + i * 2, MIN(65535, MAX(0, Get16(x + i * 2) - Get16(y + i * 2))));
  }
}

static void MmxPminsw(u8 x[8], const u8 y[8]) {
  unsigned i;
  for (i = 0; i < 4; ++i) {
    Put16(x + i * 2, MIN((i16)Get16(x + i * 2), (i16)Get16(y + i * 2)));
  }
}

static void MmxPminuw(u8 x[8], const u8 y[8]) {
  unsigned i;
  for (i = 0; i < 4; ++i) {
    Put16(x + i * 2, MIN(Get16(x + i * 2), Get16(y + i * 2)));
  }
}

static void MmxPminsb(u8 x[8], const u8 y[8]) {
  unsigned i;
  for (i = 0; i < 8; ++i) {
    x[i] = MIN((i8)x[i], (i8)y[i]);
  }
}

static void MmxPminsd(u8 x[8], const u8 y[8]) {
  unsigned i;
  for (i = 0; i < 2; ++i) {
    Put32(x + i * 4, MIN((i32)Get32(x + i * 4), (i32)Get32(y + i * 4)));
  }
}

static void MmxPminud(u8 x[8], const u8 y[8]) {
  unsigned i;
  for (i = 0; i < 2; ++i) {
    Put32(x + i * 4, MIN(Get32(x + i * 4), Get32(y + i * 4)));
  }
}

static void MmxPmaxsw(u8 x[8], const u8 y[8]) {
  unsigned i;
  for (i = 0; i < 4; ++i) {
    Put16(x + i * 2, MAX((i16)Get16(x + i * 2), (i16)Get16(y + i * 2)));
  }
}

static void MmxPmaxsb(u8 x[8], const u8 y[8]) {
  unsigned i;
  for (i = 0; i < 8; ++i) {
    x[i] = MAX((i8)x[i], (i8)y[i]);
  }
}

static void MmxPmaxsd(u8 x[8], const u8 y[8]) {
  unsigned i;
  for (i = 0; i < 2; ++i) {
    Put32(x + i * 4, MAX((i32)Get32(x + i * 4), (i32)Get32(y + i * 4)));
  }
}

static void MmxPmaxuw(u8 x[8], const u8 y[8]) {
  unsigned i;
  for (i = 0; i < 4; ++i) {
    Put16(x + i * 2, MAX(Get16(x + i * 2), Get16(y + i * 2)));
  }
}

static void MmxPmaxud(u8 x[8], const u8 y[8]) {
  unsigned i;
  for (i = 0; i < 2; ++i) {
    Put32(x + i * 4, MAX(Get32(x + i * 4), Get32(y + i * 4)));
  }
}

static void MmxPmuldq(u8 x[8], const u8 y[8]) {
  Put64(x, (i64)(i32)Get32(x) * (i64)(i32)Get32(y));
}

static void MmxPhminposuw(u8 x[8], const u8 y[8]) {
  unsigned i, index;
  u16 value, candidate;
  value = Get16(y);
  index = 0;
  for (i = 1; i < 4; ++i) {
    candidate = Get16(y + i * 2);
    if (candidate < value) {
      value = candidate;
      index = i;
    }
  }
  memset(x, 0, 8);
  Put16(x + 0, value);
  Put16(x + 2, index);
}

static void MmxPackuswb(u8 x[8], const u8 y[8]) {
  u8 t[8];
  unsigned i;
  for (i = 0; i < 4; ++i) {
    t[i + 0] = MIN(255, MAX(0, (i16)Get16(x + i * 2)));
  }
  for (i = 0; i < 4; ++i) {
    t[i + 4] = MIN(255, MAX(0, (i16)Get16(y + i * 2)));
  }
  memcpy(x, t, 8);
}

static void MmxPacksswb(u8 x[8], const u8 y[8]) {
  unsigned i;
  u8 t[8];
  for (i = 0; i < 4; ++i) {
    t[i + 0] = MAX(-128, MIN(127, (i16)Get16(x + i * 2)));
  }
  for (i = 0; i < 4; ++i) {
    t[i + 4] = MAX(-128, MIN(127, (i16)Get16(y + i * 2)));
  }
  memcpy(x, t, 8);
}

static void MmxPackssdw(u8 x[8], const u8 y[8]) {
  u8 t[8];
  unsigned i;
  for (i = 0; i < 2; ++i) {
    Put16(t + i * 2 + 0, MAX(-32768, MIN(32767, (i32)Get32(x + i * 4))));
  }
  for (i = 0; i < 2; ++i) {
    Put16(t + i * 2 + 4, MAX(-32768, MIN(32767, (i32)Get32(y + i * 4))));
  }
  memcpy(x, t, 8);
}

static void MmxPackusdw(u8 x[8], const u8 y[8]) {
  u8 t[8];
  unsigned i;
  for (i = 0; i < 2; ++i) {
    Put16(t + i * 2 + 0, MIN(65535, MAX(0, (i32)Get32(x + i * 4))));
  }
  for (i = 0; i < 2; ++i) {
    Put16(t + i * 2 + 4, MIN(65535, MAX(0, (i32)Get32(y + i * 4))));
  }
  memcpy(x, t, 8);
}

static void MmxPcmpgtd(u8 x[8], const u8 y[8]) {
  unsigned i;
  for (i = 0; i < 2; ++i) {
    Put32(x + i * 4, -((i32)Get32(x + i * 4) > (i32)Get32(y + i * 4)));
  }
}

static void MmxPcmpeqd(u8 x[8], const u8 y[8]) {
  unsigned i;
  for (i = 0; i < 2; ++i) {
    Put32(x + i * 4, -(Get32(x + i * 4) == Get32(y + i * 4)));
  }
}

static void MmxPsrawv(u8 x[8], const u8 y[8]) {
  u64 k;
  unsigned i;
  k = Get64(y);
  if (k > 15) k = 15;
  for (i = 0; i < 4; ++i) {
    Put16(x + i * 2, (i16)Get16(x + i * 2) >> k);
  }
}

static void MmxPsradv(u8 x[8], const u8 y[8]) {
  u64 k;
  unsigned i;
  k = Get64(y);
  if (k > 31) k = 31;
  for (i = 0; i < 2; ++i) {
    Put32(x + i * 4, (i32)Get32(x + i * 4) >> k);
  }
}

static void MmxPsrlwv(u8 x[8], const u8 y[8]) {
  u64 k;
  unsigned i;
  k = Get64(y);
  if (k < 16) {
    for (i = 0; i < 4; ++i) {
      Put16(x + i * 2, Get16(x + i * 2) >> k);
    }
  } else {
    memset(x, 0, 8);
  }
}

static void MmxPsllwv(u8 x[8], const u8 y[8]) {
  u64 k;
  unsigned i;
  k = Get64(y);
  if (k < 16) {
    for (i = 0; i < 4; ++i) {
      Put16(x + i * 2, Get16(x + i * 2) << k);
    }
  } else {
    memset(x, 0, 8);
  }
}

static void MmxPsrldv(u8 x[8], const u8 y[8]) {
  u64 k;
  unsigned i;
  k = Get64(y);
  if (k < 32) {
    for (i = 0; i < 2; ++i) {
      Put32(x + i * 4, Get32(x + i * 4) >> k);
    }
  } else {
    memset(x, 0, 8);
  }
}

static void MmxPslldv(u8 x[8], const u8 y[8]) {
  u64 k;
  unsigned i;
  k = Get64(y);
  if (k < 32) {
    for (i = 0; i < 2; ++i) {
      Put32(x + i * 4, Get32(x + i * 4) << k);
    }
  } else {
    memset(x, 0, 8);
  }
}

static void MmxPsrlqv(u8 x[8], const u8 y[8]) {
  u64 k;
  k = Get64(y);
  if (k < 64) {
    Put64(x, Get64(x) >> k);
  } else {
    memset(x, 0, 8);
  }
}

static void MmxPsllqv(u8 x[8], const u8 y[8]) {
  u64 k;
  k = Get64(y);
  if (k < 64) {
    Put64(x, Get64(x) << k);
  } else {
    memset(x, 0, 8);
  }
}

static void MmxPsadbw(u8 x[8], const u8 y[8]) {
  unsigned i, s, t;
  for (s = i = 0; i < 4; ++i) {
    s += ABS(x[i] - y[i]);
  }
  for (t = 0; i < 8; ++i) {
    t += ABS(x[i] - y[i]);
  }
  Put32(x + 0, s);
  Put32(x + 4, t);
}

static void MmxPmaddwd(u8 x[8], const u8 y[8]) {
  unsigned i;
  for (i = 0; i < 2; ++i) {
    Put32(x + i * 4, ((i16)Get16(x + i * 4 + 0) * (i16)Get16(y + i * 4 + 0) +
                      (i16)Get16(x + i * 4 + 2) * (i16)Get16(y + i * 4 + 2)));
  }
}

static void MmxPmulhuw(u8 x[8], const u8 y[8]) {
  u32 v;
  unsigned i;
  for (i = 0; i < 4; ++i) {
    v = Get16(x + i * 2);
    v *= Get16(y + i * 2);
    v >>= 16;
    Put16(x + i * 2, v);
  }
}

static void MmxPmuludq(u8 x[8], const u8 y[8]) {
  Put64(x, (u64)Get32(x) * Get32(y));
}

static void MmxPmulld(u8 x[8], const u8 y[8]) {
  unsigned i;
  for (i = 0; i < 2; ++i) {
    Put32(x + i * 4, Get32(x + i * 4) * Get32(y + i * 4));
  }
}

static void MmxPshufb(u8 x[8], const u8 y[8]) {
  unsigned i;
  u8 t[8];
  for (i = 0; i < 8; ++i) {
    t[i] = (y[i] & 128) ? 0 : x[y[i] & 7];
  }
  memcpy(x, t, 8);
}

static void MmxPsignb(u8 x[8], const u8 y[8]) {
  unsigned i;
  int v;
  for (i = 0; i < 8; ++i) {
    v = (i8)y[i];
    if (!v) {
      x[i] = 0;
    } else if (v < 0) {
      x[i] = -(i8)x[i];
    }
  }
}

static void MmxPsignw(u8 x[8], const u8 y[8]) {
  unsigned i;
  int v;
  for (i = 0; i < 4; ++i) {
    v = (i16)Get16(y + i * 2);
    if (!v) {
      Put16(x + i * 2, 0);
    } else if (v < 0) {
      Put16(x + i * 2, -(i16)Get16(x + i * 2));
    }
  }
}

static void MmxPsignd(u8 x[8], const u8 y[8]) {
  unsigned i;
  i32 v;
  for (i = 0; i < 2; ++i) {
    v = Get32(y + i * 4);
    if (!v) {
      Put32(x + i * 4, 0);
    } else if (v < 0) {
      Put32(x + i * 4, -Get32(x + i * 4));
    }
  }
}

static void MmxPabsw(u8 x[8], const u8 y[8]) {
  unsigned i;
  for (i = 0; i < 4; ++i) {
    Put16(x + i * 2, ABS((i16)Get16(y + i * 2)));
  }
}

static void MmxPabsd(u8 x[8], const u8 y[8]) {
  i32 v;
  unsigned i;
  for (i = 0; i < 2; ++i) {
    v = Get32(y + i * 4);
    Put32(x + i * 4, v >= 0 ? v : -(u32)v);
  }
}

static void MmxPhaddw(u8 x[8], const u8 y[8]) {
  u8 t[8];
  Put16(t + 0 * 2, Get16(x + 0 * 2) + Get16(x + 1 * 2));
  Put16(t + 1 * 2, Get16(x + 2 * 2) + Get16(x + 3 * 2));
  Put16(t + 2 * 2, Get16(y + 0 * 2) + Get16(y + 1 * 2));
  Put16(t + 3 * 2, Get16(y + 2 * 2) + Get16(y + 3 * 2));
  memcpy(x, t, 8);
}

static void MmxPhsubw(u8 x[8], const u8 y[8]) {
  u8 t[8];
  Put16(t + 0 * 2, Get16(x + 0 * 2) - Get16(x + 1 * 2));
  Put16(t + 1 * 2, Get16(x + 2 * 2) - Get16(x + 3 * 2));
  Put16(t + 2 * 2, Get16(y + 0 * 2) - Get16(y + 1 * 2));
  Put16(t + 3 * 2, Get16(y + 2 * 2) - Get16(y + 3 * 2));
  memcpy(x, t, 8);
}

static void MmxPhaddd(u8 x[8], const u8 y[8]) {
  u8 t[8];
  Put32(t + 0 * 4, Get32(x + 0 * 4) + Get32(x + 1 * 4));
  Put32(t + 1 * 4, Get32(y + 0 * 4) + Get32(y + 1 * 4));
  memcpy(x, t, 8);
}

static void MmxPhsubd(u8 x[8], const u8 y[8]) {
  u8 t[8];
  Put32(t + 0 * 4, Get32(x + 0 * 4) - Get32(x + 1 * 4));
  Put32(t + 1 * 4, Get32(y + 0 * 4) - Get32(y + 1 * 4));
  memcpy(x, t, 8);
}

static void MmxPunpcklbw(u8 x[8], const u8 y[8]) {
  x[7] = y[3];
  x[6] = x[3];
  x[5] = y[2];
  x[4] = x[2];
  x[3] = y[1];
  x[2] = x[1];
  x[1] = y[0];
  x[0] = x[0];
}

static void MmxPunpckhbw(u8 x[8], const u8 y[8]) {
  x[0] = x[4];
  x[1] = y[4];
  x[2] = x[5];
  x[3] = y[5];
  x[4] = x[6];
  x[5] = y[6];
  x[6] = x[7];
  x[7] = y[7];
}

static void MmxPunpcklwd(u8 x[8], const u8 y[8]) {
  x[6] = y[2];
  x[7] = y[3];
  x[4] = x[2];
  x[5] = x[3];
  x[2] = y[0];
  x[3] = y[1];
  x[0] = x[0];
  x[1] = x[1];
}

static void MmxPunpckldq(u8 x[8], const u8 y[8]) {
  x[4] = y[0];
  x[5] = y[1];
  x[6] = y[2];
  x[7] = y[3];
  x[0] = x[0];
  x[1] = x[1];
  x[2] = x[2];
  x[3] = x[3];
}

static void MmxPunpckhwd(u8 x[8], const u8 y[8]) {
  x[0] = x[4];
  x[1] = x[5];
  x[2] = y[4];
  x[3] = y[5];
  x[4] = x[6];
  x[5] = x[7];
  x[6] = y[6];
  x[7] = y[7];
}

static void MmxPunpckhdq(u8 x[8], const u8 y[8]) {
  x[0] = x[4];
  x[1] = x[5];
  x[2] = x[6];
  x[3] = x[7];
  x[4] = y[4];
  x[5] = y[5];
  x[6] = y[6];
  x[7] = y[7];
}

static void MmxPunpcklqdq(u8 x[8], const u8 y[8]) {
}

static void MmxPunpckhqdq(u8 x[8], const u8 y[8]) {
}

static void SsePslldq(u8 x[16], unsigned k) {
  u8 t[16];
  unsigned i;
  if (k > 16) k = 16;
  for (i = 0; i < k; ++i) t[i] = 0;
  for (i = 0; i < 16 - k; ++i) t[k + i] = x[i];
  memcpy(x, t, 16);
}

static void SsePsrldq(u8 x[16], unsigned k) {
  u8 t[16];
  if (k > 16) k = 16;
  memcpy(t, x + k, 16 - k);
  memset(t + (16 - k), 0, k);
  memcpy(x, t, 16);
}

static void SsePalignr(u8 x[16], const u8 y[16], unsigned k) {
  u8 t[48];
  memcpy(t, y, 16);
  memcpy(t + 16, x, 16);
  memset(t + 32, 0, 16);
  memcpy(x, t + MIN(k, 32), 16);
}

static void SsePsubd(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("psubd\t%1,%0" : "+x"(*(char_xmma_t *)x) : "xm"(*(const char_xmma_t *)y));
#else
  unsigned i;
  for (i = 0; i < 4; ++i) {
    Put32(x + i * 4, Get32(x + i * 4) - Get32(y + i * 4));
  }
#endif
}

static void SsePaddd(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("paddd\t%1,%0" : "+x"(*(char_xmma_t *)x) : "xm"(*(const char_xmma_t *)y));
#else
  unsigned i;
  for (i = 0; i < 4; ++i) {
    Put32(x + i * 4, Get32(x + i * 4) + Get32(y + i * 4));
  }
#endif
}

static void SsePaddq(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("paddq\t%1,%0" : "+x"(*(char_xmma_t *)x) : "xm"(*(const char_xmma_t *)y));
#else
  unsigned i;
  for (i = 0; i < 2; ++i) {
    Put64(x + i * 8, Get64(x + i * 8) + Get64(y + i * 8));
  }
#endif
}

static void SsePsubq(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("psubq\t%1,%0" : "+x"(*(char_xmma_t *)x) : "xm"(*(const char_xmma_t *)y));
#else
  unsigned i;
  for (i = 0; i < 2; ++i) {
    Put64(x + i * 8, Get64(x + i * 8) - Get64(y + i * 8));
  }
#endif
}

static void SsePackuswb(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("packuswb\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  unsigned i;
  u8 t[16];
  for (i = 0; i < 8; ++i) {
    t[i + 0] = MIN(255, MAX(0, (i16)Get16(x + i * 2)));
  }
  for (i = 0; i < 8; ++i) {
    t[i + 8] = MIN(255, MAX(0, (i16)Get16(y + i * 2)));
  }
  memcpy(x, t, 16);
#endif
}

static void SsePacksswb(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("packsswb\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  unsigned i;
  u8 t[16];
  for (i = 0; i < 8; ++i) {
    t[i + 0] = MAX(-128, MIN(127, (i16)Get16(x + i * 2)));
  }
  for (i = 0; i < 8; ++i) {
    t[i + 8] = MAX(-128, MIN(127, (i16)Get16(y + i * 2)));
  }
  memcpy(x, t, 16);
#endif
}

static void SsePackssdw(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("packssdw\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  unsigned i;
  u8 t[16];
  for (i = 0; i < 4; ++i) {
    Put16(t + i * 2 + 0, MAX(-32768, MIN(32767, (i32)Get32(x + i * 4))));
  }
  for (i = 0; i < 4; ++i) {
    Put16(t + i * 2 + 8, MAX(-32768, MIN(32767, (i32)Get32(y + i * 4))));
  }
  memcpy(x, t, 16);
#endif
}

static void SsePackusdw(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("packusdw\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  unsigned i;
  u8 t[16];
  for (i = 0; i < 4; ++i) {
    Put16(t + i * 2 + 0, MIN(65535, MAX(0, (i32)Get32(x + i * 4))));
  }
  for (i = 0; i < 4; ++i) {
    Put16(t + i * 2 + 8, MIN(65535, MAX(0, (i32)Get32(y + i * 4))));
  }
  memcpy(x, t, 16);
#endif
}

static void SsePsadbw(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("psadbw\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  unsigned i, s, t;
  for (s = i = 0; i < 8; ++i) s += ABS(x[i] - y[i]);
  for (t = 0; i < 16; ++i) t += ABS(x[i] - y[i]);
  Put64(x + 0, s);
  Put64(x + 8, t);
#endif
}

static void SsePmuludq(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("pmuludq\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  unsigned i;
  for (i = 0; i < 2; ++i) {
    Put64(x + i * 8, (u64)Get32(x + i * 8) * Get32(y + i * 8));
  }
#endif
}

static void SsePshufb(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("pshufb\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  u8 t[16];
  unsigned i;
  for (i = 0; i < 16; ++i) {
    t[i] = (y[i] & 128) ? 0 : x[y[i] & 15];
  }
  memcpy(x, t, 16);
#endif
}

static void SsePhaddd(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("phaddd\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  u8 t[16];
  Put32(t + 0 * 4, Get32(x + 0 * 4) + Get32(x + 1 * 4));
  Put32(t + 1 * 4, Get32(x + 2 * 4) + Get32(x + 3 * 4));
  Put32(t + 2 * 4, Get32(y + 0 * 4) + Get32(y + 1 * 4));
  Put32(t + 3 * 4, Get32(y + 2 * 4) + Get32(y + 3 * 4));
  memcpy(x, t, 16);
#endif
}

static void SsePhsubd(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("phsubd\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  u8 t[16];
  Put32(t + 0 * 4, Get32(x + 0 * 4) - Get32(x + 1 * 4));
  Put32(t + 1 * 4, Get32(x + 2 * 4) - Get32(x + 3 * 4));
  Put32(t + 2 * 4, Get32(y + 0 * 4) - Get32(y + 1 * 4));
  Put32(t + 3 * 4, Get32(y + 2 * 4) - Get32(y + 3 * 4));
  memcpy(x, t, 16);
#endif
}

static void SsePhaddw(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("phaddw\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  u8 t[16];
  Put16(t + 0 * 2, Get16(x + 0 * 2) + Get16(x + 1 * 2));
  Put16(t + 1 * 2, Get16(x + 2 * 2) + Get16(x + 3 * 2));
  Put16(t + 2 * 2, Get16(x + 4 * 2) + Get16(x + 5 * 2));
  Put16(t + 3 * 2, Get16(x + 6 * 2) + Get16(x + 7 * 2));
  Put16(t + 4 * 2, Get16(y + 0 * 2) + Get16(y + 1 * 2));
  Put16(t + 5 * 2, Get16(y + 2 * 2) + Get16(y + 3 * 2));
  Put16(t + 6 * 2, Get16(y + 4 * 2) + Get16(y + 5 * 2));
  Put16(t + 7 * 2, Get16(y + 6 * 2) + Get16(y + 7 * 2));
  memcpy(x, t, 16);
#endif
}

static void SsePhsubw(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("phsubw\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  u8 t[16];
  Put16(t + 0 * 2, Get16(x + 0 * 2) - Get16(x + 1 * 2));
  Put16(t + 1 * 2, Get16(x + 2 * 2) - Get16(x + 3 * 2));
  Put16(t + 2 * 2, Get16(x + 4 * 2) - Get16(x + 5 * 2));
  Put16(t + 3 * 2, Get16(x + 6 * 2) - Get16(x + 7 * 2));
  Put16(t + 4 * 2, Get16(y + 0 * 2) - Get16(y + 1 * 2));
  Put16(t + 5 * 2, Get16(y + 2 * 2) - Get16(y + 3 * 2));
  Put16(t + 6 * 2, Get16(y + 4 * 2) - Get16(y + 5 * 2));
  Put16(t + 7 * 2, Get16(y + 6 * 2) - Get16(y + 7 * 2));
  memcpy(x, t, 16);
#endif
}

static void SsePunpcklbw(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("punpcklbw\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  x[0xf] = y[0x7];
  x[0xe] = x[0x7];
  x[0xd] = y[0x6];
  x[0xc] = x[0x6];
  x[0xb] = y[0x5];
  x[0xa] = x[0x5];
  x[0x9] = y[0x4];
  x[0x8] = x[0x4];
  x[0x7] = y[0x3];
  x[0x6] = x[0x3];
  x[0x5] = y[0x2];
  x[0x4] = x[0x2];
  x[0x3] = y[0x1];
  x[0x2] = x[0x1];
  x[0x1] = y[0x0];
  x[0x0] = x[0x0];
#endif
}

static void SsePunpckhbw(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("punpckhbw\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  x[0x0] = x[0x8];
  x[0x1] = y[0x8];
  x[0x2] = x[0x9];
  x[0x3] = y[0x9];
  x[0x4] = x[0xa];
  x[0x5] = y[0xa];
  x[0x6] = x[0xb];
  x[0x7] = y[0xb];
  x[0x8] = x[0xc];
  x[0x9] = y[0xc];
  x[0xa] = x[0xd];
  x[0xb] = y[0xd];
  x[0xc] = x[0xe];
  x[0xd] = y[0xe];
  x[0xe] = x[0xf];
  x[0xf] = y[0xf];
#endif
}

static void SsePunpcklwd(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("punpcklwd\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  x[0xe] = y[0x6];
  x[0xf] = y[0x7];
  x[0xc] = x[0x6];
  x[0xd] = x[0x7];
  x[0xa] = y[0x4];
  x[0xb] = y[0x5];
  x[0x8] = x[0x4];
  x[0x9] = x[0x5];
  x[0x6] = y[0x2];
  x[0x7] = y[0x3];
  x[0x4] = x[0x2];
  x[0x5] = x[0x3];
  x[0x2] = y[0x0];
  x[0x3] = y[0x1];
  x[0x0] = x[0x0];
  x[0x1] = x[0x1];
#endif
}

static void SsePunpckldq(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("punpckldq\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  x[0xc] = y[0x4];
  x[0xd] = y[0x5];
  x[0xe] = y[0x6];
  x[0xf] = y[0x7];
  x[0x8] = x[0x4];
  x[0x9] = x[0x5];
  x[0xa] = x[0x6];
  x[0xb] = x[0x7];
  x[0x4] = y[0x0];
  x[0x5] = y[0x1];
  x[0x6] = y[0x2];
  x[0x7] = y[0x3];
  x[0x0] = x[0x0];
  x[0x1] = x[0x1];
  x[0x2] = x[0x2];
  x[0x3] = x[0x3];
#endif
}

static void SsePunpckhwd(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("punpckhwd\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  x[0x0] = x[0x8];
  x[0x1] = x[0x9];
  x[0x2] = y[0x8];
  x[0x3] = y[0x9];
  x[0x4] = x[0xa];
  x[0x5] = x[0xb];
  x[0x6] = y[0xa];
  x[0x7] = y[0xb];
  x[0x8] = x[0xc];
  x[0x9] = x[0xd];
  x[0xa] = y[0xc];
  x[0xb] = y[0xd];
  x[0xc] = x[0xe];
  x[0xd] = x[0xf];
  x[0xe] = y[0xe];
  x[0xf] = y[0xf];
#endif
}

static void SsePunpckhdq(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("punpckhdq\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  x[0x0] = x[0x8];
  x[0x1] = x[0x9];
  x[0x2] = x[0xa];
  x[0x3] = x[0xb];
  x[0x4] = y[0x8];
  x[0x5] = y[0x9];
  x[0x6] = y[0xa];
  x[0x7] = y[0xb];
  x[0x8] = x[0xc];
  x[0x9] = x[0xd];
  x[0xa] = x[0xe];
  x[0xb] = x[0xf];
  x[0xc] = y[0xc];
  x[0xd] = y[0xd];
  x[0xe] = y[0xe];
  x[0xf] = y[0xf];
#endif
}

static void SsePunpcklqdq(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("punpcklqdq\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  x[0x8] = y[0x0];
  x[0x9] = y[0x1];
  x[0xa] = y[0x2];
  x[0xb] = y[0x3];
  x[0xc] = y[0x4];
  x[0xd] = y[0x5];
  x[0xe] = y[0x6];
  x[0xf] = y[0x7];
  x[0x0] = x[0x0];
  x[0x1] = x[0x1];
  x[0x2] = x[0x2];
  x[0x3] = x[0x3];
  x[0x4] = x[0x4];
  x[0x5] = x[0x5];
  x[0x6] = x[0x6];
  x[0x7] = x[0x7];
#endif
}

static void SsePunpckhqdq(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("punpckhqdq\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  x[0x0] = x[0x8];
  x[0x1] = x[0x9];
  x[0x2] = x[0xa];
  x[0x3] = x[0xb];
  x[0x4] = x[0xc];
  x[0x5] = x[0xd];
  x[0x6] = x[0xe];
  x[0x7] = x[0xf];
  x[0x8] = y[0x8];
  x[0x9] = y[0x9];
  x[0xa] = y[0xa];
  x[0xb] = y[0xb];
  x[0xc] = y[0xc];
  x[0xd] = y[0xd];
  x[0xe] = y[0xe];
  x[0xf] = y[0xf];
#endif
}

static void SsePsrlw(u8 x[16], unsigned k) {
  MmxPsrlw(x + 0, k);
  MmxPsrlw(x + 8, k);
}

static void SsePsraw(u8 x[16], unsigned k) {
  MmxPsraw(x + 0, k);
  MmxPsraw(x + 8, k);
}

static void SsePsllw(u8 x[16], unsigned k) {
  MmxPsllw(x + 0, k);
  MmxPsllw(x + 8, k);
}

static void SsePsrld(u8 x[16], unsigned k) {
  MmxPsrld(x + 0, k);
  MmxPsrld(x + 8, k);
}

static void SsePsrad(u8 x[16], unsigned k) {
  MmxPsrad(x + 0, k);
  MmxPsrad(x + 8, k);
}

static void SsePslld(u8 x[16], unsigned k) {
  MmxPslld(x + 0, k);
  MmxPslld(x + 8, k);
}

static void SsePsrlq(u8 x[16], unsigned k) {
  MmxPsrlq(x + 0, k);
  MmxPsrlq(x + 8, k);
}

static void SsePsllq(u8 x[16], unsigned k) {
  MmxPsllq(x + 0, k);
  MmxPsllq(x + 8, k);
}

static void SsePsubsb(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("psubsb\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  unsigned i;
  i8 X[16], Y[16];
  memcpy(X, x, 16);
  memcpy(Y, y, 16);
  for (i = 0; i < 16; ++i) {
    X[i] = MAX(-128, MIN(127, X[i] - Y[i]));
  }
  memcpy(x, X, 16);
#endif
}

static void SsePaddsb(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("paddsb\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  unsigned i;
  i8 X[16], Y[16];
  memcpy(X, x, 16);
  memcpy(Y, y, 16);
  for (i = 0; i < 16; ++i) {
    X[i] = MAX(-128, MIN(127, X[i] + Y[i]));
  }
  memcpy(x, X, 16);
#endif
}

static void SsePaddusb(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("paddusb\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  unsigned i;
  u8 X[16], Y[16];
  memcpy(X, x, 16);
  memcpy(Y, y, 16);
  for (i = 0; i < 16; ++i) {
    X[i] = MIN(255, X[i] + Y[i]);
  }
  memcpy(x, X, 16);
#endif
}

static void SsePsubusb(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("psubusb\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  unsigned i;
  u8 X[16], Y[16];
  memcpy(X, x, 16);
  memcpy(Y, y, 16);
  for (i = 0; i < 16; ++i) {
    X[i] = MIN(255, MAX(0, X[i] - Y[i]));
  }
  memcpy(x, X, 16);
#endif
}

static void SsePsubusw(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("psubusw\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  MmxPsubusw(x + 0, y + 0);
  MmxPsubusw(x + 8, y + 8);
#endif
}

static void SsePminsw(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("pminsw\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  MmxPminsw(x + 0, y + 0);
  MmxPminsw(x + 8, y + 8);
#endif
}

static void SsePminuw(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("pminuw\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  MmxPminuw(x + 0, y + 0);
  MmxPminuw(x + 8, y + 8);
#endif
}

static void SsePminsb(u8 x[16], const u8 y[16]) {
  MmxPminsb(x + 0, y + 0);
  MmxPminsb(x + 8, y + 8);
}

static void SsePminsd(u8 x[16], const u8 y[16]) {
  MmxPminsd(x + 0, y + 0);
  MmxPminsd(x + 8, y + 8);
}

static void SsePminud(u8 x[16], const u8 y[16]) {
  MmxPminud(x + 0, y + 0);
  MmxPminud(x + 8, y + 8);
}

static void SsePmaxsw(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("pmaxsw\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  MmxPmaxsw(x + 0, y + 0);
  MmxPmaxsw(x + 8, y + 8);
#endif
}

static void SsePmaxsb(u8 x[16], const u8 y[16]) {
  MmxPmaxsb(x + 0, y + 0);
  MmxPmaxsb(x + 8, y + 8);
}

static void SsePmaxsd(u8 x[16], const u8 y[16]) {
  MmxPmaxsd(x + 0, y + 0);
  MmxPmaxsd(x + 8, y + 8);
}

static void SsePmaxuw(u8 x[16], const u8 y[16]) {
  MmxPmaxuw(x + 0, y + 0);
  MmxPmaxuw(x + 8, y + 8);
}

static void SsePmaxud(u8 x[16], const u8 y[16]) {
  MmxPmaxud(x + 0, y + 0);
  MmxPmaxud(x + 8, y + 8);
}

static void SsePmuldq(u8 x[16], const u8 y[16]) {
  u8 z[16];
  Put64(z + 0, (i64)(i32)Get32(x + 0) * (i64)(i32)Get32(y + 0));
  Put64(z + 8, (i64)(i32)Get32(x + 8) * (i64)(i32)Get32(y + 8));
  memcpy(x, z, 16);
}

static void SsePhminposuw(u8 x[16], const u8 y[16]) {
  unsigned i, index;
  u16 value, candidate;
  value = Get16(y);
  index = 0;
  for (i = 1; i < 8; ++i) {
    candidate = Get16(y + i * 2);
    if (candidate < value) {
      value = candidate;
      index = i;
    }
  }
  memset(x, 0, 16);
  Put16(x + 0, value);
  Put16(x + 2, index);
}

static void SsePsignb(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("psignb\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  MmxPsignb(x + 0, y + 0);
  MmxPsignb(x + 8, y + 8);
#endif
}

static void SsePsignw(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("psignw\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  MmxPsignw(x + 0, y + 0);
  MmxPsignw(x + 8, y + 8);
#endif
}

static void SsePsignd(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("psignd\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  MmxPsignd(x + 0, y + 0);
  MmxPsignd(x + 8, y + 8);
#endif
}

static void SsePmulhrsw(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("pmulhrsw\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  MmxPmulhrsw(x + 0, y + 0);
  MmxPmulhrsw(x + 8, y + 8);
#endif
}

static void SsePabsw(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("pabsw\t%1,%0" : "+x"(*(char_xmma_t *)x) : "xm"(*(const char_xmma_t *)y));
#else
  MmxPabsw(x + 0, y + 0);
  MmxPabsw(x + 8, y + 8);
#endif
}

static void SsePabsd(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("pabsd\t%1,%0" : "+x"(*(char_xmma_t *)x) : "xm"(*(const char_xmma_t *)y));
#else
  MmxPabsd(x + 0, y + 0);
  MmxPabsd(x + 8, y + 8);
#endif
}

static void SsePcmpgtd(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("pcmpgtd\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  MmxPcmpgtd(x + 0, y + 0);
  MmxPcmpgtd(x + 8, y + 8);
#endif
}

static void SsePcmpeqd(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("pcmpeqd\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  MmxPcmpeqd(x + 0, y + 0);
  MmxPcmpeqd(x + 8, y + 8);
#endif
}

static void SsePcmpeqq(u8 x[16], const u8 y[16]) {
  int i;
  for (i = 0; i < 2; ++i) {
    Put64(x + i * 8, -(Get64(x + i * 8) == Get64(y + i * 8)));
  }
}

static void SsePcmpgtq(u8 x[16], const u8 y[16]) {
  int i;
  for (i = 0; i < 2; ++i) {
    Put64(x + i * 8,
          (i64)Get64(x + i * 8) > (i64)Get64(y + i * 8) ? -1 : 0);
  }
}

static void MmxPcmpgtq(u8 x[8], const u8 y[8]) {
  Put64(x, (i64)Get64(x) > (i64)Get64(y) ? -1 : 0);
}

static void MmxPcmpeqq(u8 x[8], const u8 y[8]) {
  Put64(x, -(Get64(x) == Get64(y)));
}

static void SsePsrawv(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("psraw\t%1,%0" : "+x"(*(char_xmma_t *)x) : "xm"(*(const char_xmma_t *)y));
#else
  MmxPsrawv(x + 0, y);
  MmxPsrawv(x + 8, y);
#endif
}

static void SsePsradv(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("psrad\t%1,%0" : "+x"(*(char_xmma_t *)x) : "xm"(*(const char_xmma_t *)y));
#else
  MmxPsradv(x + 0, y);
  MmxPsradv(x + 8, y);
#endif
}

static void SsePsrlwv(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("psrlw\t%1,%0" : "+x"(*(char_xmma_t *)x) : "xm"(*(const char_xmma_t *)y));
#else
  MmxPsrlwv(x + 0, y);
  MmxPsrlwv(x + 8, y);
#endif
}

static void SsePsllwv(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("psllw\t%1,%0" : "+x"(*(char_xmma_t *)x) : "xm"(*(const char_xmma_t *)y));
#else
  MmxPsllwv(x + 0, y);
  MmxPsllwv(x + 8, y);
#endif
}

static void SsePsrldv(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("psrld\t%1,%0" : "+x"(*(char_xmma_t *)x) : "xm"(*(const char_xmma_t *)y));
#else
  MmxPsrldv(x + 0, y);
  MmxPsrldv(x + 8, y);
#endif
}

static void SsePslldv(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("pslld\t%1,%0" : "+x"(*(char_xmma_t *)x) : "xm"(*(const char_xmma_t *)y));
#else
  MmxPslldv(x + 0, y);
  MmxPslldv(x + 8, y);
#endif
}

static void SsePsrlqv(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("psrlq\t%1,%0" : "+x"(*(char_xmma_t *)x) : "xm"(*(const char_xmma_t *)y));
#else
  MmxPsrlqv(x + 0, y);
  MmxPsrlqv(x + 8, y);
#endif
}

static void SsePsllqv(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("psllq\t%1,%0" : "+x"(*(char_xmma_t *)x) : "xm"(*(const char_xmma_t *)y));
#else
  MmxPsllqv(x + 0, y);
  MmxPsllqv(x + 8, y);
#endif
}

static void SsePmaddwd(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("pmaddwd\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  MmxPmaddwd(x + 0, y + 0);
  MmxPmaddwd(x + 8, y + 8);
#endif
}

static void SsePmulhuw(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("pmulhuw\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  MmxPmulhuw(x + 0, y + 0);
  MmxPmulhuw(x + 8, y + 8);
#endif
}

static void SsePmulld(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("pmulld\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  int i;
  u32 X[4] = {Get32(x), Get32(x + 4), Get32(x + 8), Get32(x + 12)};
  u32 Y[4] = {Get32(y), Get32(y + 4), Get32(y + 8), Get32(y + 12)};
  for (i = 0; i < 4; ++i) {
    X[i] *= Y[i];
  }
  for (i = 0; i < 4; ++i) {
    Put32(x + i * 4, X[i]);
  }
#endif
}

static u8 *GetModrmRegisterXmmPointerRead2(P) {
  if (IsModrmRegister(rde)) {
    return XmmRexbRm(m, rde);
  } else {
    return ComputeReserveAddressRead(A, 2);
  }
}

void OpSsePmovzx(P) {
  int i;
  u8 q[8];
  u8 *p;
  if (!Osz(rde)) OpUdImpl(m);
  p = XmmRexrReg(m, rde);
  IGNORE_RACES_START();
  switch (Mopcode(rde)) {
    case 0x230:
      memcpy(q, GetModrmRegisterXmmPointerRead8(A), 8);
      for (i = 0; i < 8; ++i) Put16(p + i * 2, q[i]);
      break;
    case 0x231:
      memcpy(q, GetModrmRegisterXmmPointerRead4(A), 4);
      for (i = 0; i < 4; ++i) Put32(p + i * 4, q[i]);
      break;
    case 0x232:
      memcpy(q, GetModrmRegisterXmmPointerRead2(A), 2);
      for (i = 0; i < 2; ++i) Put64(p + i * 8, q[i]);
      break;
    case 0x233:
      memcpy(q, GetModrmRegisterXmmPointerRead8(A), 8);
      for (i = 0; i < 4; ++i) Put32(p + i * 4, Read16(q + i * 2));
      break;
    case 0x234:
      memcpy(q, GetModrmRegisterXmmPointerRead4(A), 4);
      for (i = 0; i < 2; ++i) Put64(p + i * 8, Read16(q + i * 2));
      break;
    case 0x235:
      memcpy(q, GetModrmRegisterXmmPointerRead8(A), 8);
      for (i = 0; i < 2; ++i) Put64(p + i * 8, Read32(q + i * 4));
      break;
    default:
      OpUdImpl(m);
  }
  IGNORE_RACES_END();
}

static void SsePmaddubsw(u8 x[16], const u8 y[16]) {
#if X86_INTRINSICS
  asm("pmaddubsw\t%1,%0"
      : "+x"(*(char_xmma_t *)x)
      : "xm"(*(const char_xmma_t *)y));
#else
  MmxPmaddubsw(x + 0, y + 0);
  MmxPmaddubsw(x + 8, y + 8);
#endif
}

#ifdef DISABLE_MMX
relegated void NoMmx(u8 x[8], const u8 y[8]) {
  OpUdImpl(g_machine);
}
static void NoMmxK(u8 x[8], unsigned k) {
  OpUdImpl(g_machine);
}
#define MmxKernel     NoMmx
#define MmxPabsd      NoMmx
#define MmxPabsw      NoMmx
#define MmxPackssdw   NoMmx
#define MmxPacksswb   NoMmx
#define MmxPackusdw   NoMmx
#define MmxPackuswb   NoMmx
#define MmxPaddd      NoMmx
#define MmxPaddq      NoMmx
#define MmxPaddsb     NoMmx
#define MmxPaddusb    NoMmx
#define MmxPalignr    NoMmx
#define MmxPcmpeqd    NoMmx
#define MmxPcmpgtd    NoMmx
#define MmxPhaddd     NoMmx
#define MmxPhaddw     NoMmx
#define MmxPhminposuw NoMmx
#define MmxPhsubd     NoMmx
#define MmxPhsubw     NoMmx
#define MmxPmaddubsw  NoMmx
#define MmxPmaddwd    NoMmx
#define MmxPmaxsb     NoMmx
#define MmxPmaxsd     NoMmx
#define MmxPmaxsw     NoMmx
#define MmxPmaxud     NoMmx
#define MmxPmaxuw     NoMmx
#define MmxPminsb     NoMmx
#define MmxPminsd     NoMmx
#define MmxPminsw     NoMmx
#define MmxPminud     NoMmx
#define MmxPminuw     NoMmx
#define MmxPmulhrsw   NoMmx
#define MmxPmulhuw    NoMmx
#define MmxPmuldq     NoMmx
#define MmxPmulld     NoMmx
#define MmxPmuludq    NoMmx
#define MmxPsadbw     NoMmx
#define MmxPshufb     NoMmx
#define MmxPsignb     NoMmx
#define MmxPsignd     NoMmx
#define MmxPsignw     NoMmx
#define MmxPslld      NoMmxK
#define MmxPslldq     NoMmxK
#define MmxPslldv     NoMmx
#define MmxPsllq      NoMmxK
#define MmxPsllqv     NoMmx
#define MmxPsllw      NoMmxK
#define MmxPsllwv     NoMmx
#define MmxPsrad      NoMmxK
#define MmxPsradv     NoMmx
#define MmxPsraw      NoMmxK
#define MmxPsrawv     NoMmx
#define MmxPsrld      NoMmxK
#define MmxPsrldq     NoMmxK
#define MmxPsrldv     NoMmx
#define MmxPsrlq      NoMmxK
#define MmxPsrlqv     NoMmx
#define MmxPsrlw      NoMmxK
#define MmxPsrlwv     NoMmx
#define MmxPsubd      NoMmx
#define MmxPsubq      NoMmx
#define MmxPsubsb     NoMmx
#define MmxPsubusb    NoMmx
#define MmxPsubusw    NoMmx
#define MmxPunpckhbw  NoMmx
#define MmxPunpckhdq  NoMmx
#define MmxPunpckhqdq NoMmx
#define MmxPunpckhwd  NoMmx
#define MmxPunpcklbw  NoMmx
#define MmxPunpckldq  NoMmx
#define MmxPunpcklqdq NoMmx
#define MmxPunpcklwd  NoMmx
#endif

static void OpPsb(P, void MmxKernel(u8[8], unsigned),
                  void SseKernel(u8[16], unsigned)) {
  if (Osz(rde)) {
    SseKernel(XmmRexbRm(m, rde), uimm0);
  } else {
    MmxKernel(XmmRexbRm(m, rde), uimm0);
  }
}

static void OpAvxPsb(P, void SseKernel(u8[16], unsigned)) {
  // This handles the VEX shift-by-immediate group forms (0F 71/72/73,
  // e.g. VPSRLD/VPSLLD/VPSRLDQ/VPSLLDQ/...). ModRM.reg is NOT a register
  // operand here -- it's the fixed /2,/3,/4,/6,/7 opcode-extension digit
  // that selects the shift kernel (already dispatched by the caller).
  // Per the Intel SDM (Op/En "VMI"), the actual operands are: destination
  // = VEX.vvvv, source = ModRM.rm, count = imm8. Writing to RexrReg(rde)
  // (derived from ModRM.reg) would target a bogus register picked out by
  // the opcode-extension bits instead of the true VEX.vvvv destination.
  u8 x[32];
  unsigned i, n;
  n = Ymm(rde) ? 32 : 16;
  GetAvxRm(A, x);
  for (i = 0; i < n; i += 16) {
    SseKernel(x + i, uimm0);
  }
  PutAvxReg(m, Vreg(rde), Ymm(rde), x);
}

optimizesize void Op171(P) {
  switch (ModrmReg(rde)) {
    case 2:
      if (rde & RDE_VEX) {
        OpAvxPsb(A, SsePsrlw);
      } else {
        OpPsb(A, MmxPsrlw, SsePsrlw);
      }
      break;
    case 4:
      if (rde & RDE_VEX) {
        OpAvxPsb(A, SsePsraw);
      } else {
        OpPsb(A, MmxPsraw, SsePsraw);
      }
      break;
    case 6:
      if (rde & RDE_VEX) {
        OpAvxPsb(A, SsePsllw);
      } else {
        OpPsb(A, MmxPsllw, SsePsllw);
      }
      break;
    default:
      OpUdImpl(m);
  }
}

optimizesize void Op172(P) {
  switch (ModrmReg(rde)) {
    case 2:
      if (rde & RDE_VEX) {
        OpAvxPsb(A, SsePsrld);
      } else {
        OpPsb(A, MmxPsrld, SsePsrld);
      }
      break;
    case 4:
      if (rde & RDE_VEX) {
        OpAvxPsb(A, SsePsrad);
      } else {
        OpPsb(A, MmxPsrad, SsePsrad);
      }
      break;
    case 6:
      if (rde & RDE_VEX) {
        OpAvxPsb(A, SsePslld);
      } else {
        OpPsb(A, MmxPslld, SsePslld);
      }
      break;
    default:
      OpUdImpl(m);
  }
}

optimizesize void Op173(P) {
  switch (ModrmReg(rde)) {
    case 2:
      if (rde & RDE_VEX) {
        OpAvxPsb(A, SsePsrlq);
      } else {
        OpPsb(A, MmxPsrlq, SsePsrlq);
      }
      break;
    case 3:
      if (rde & RDE_VEX) {
        OpAvxPsb(A, SsePsrldq);
      } else {
        OpPsb(A, MmxPsrldq, SsePsrldq);
      }
      break;
    case 6:
      if (rde & RDE_VEX) {
        OpAvxPsb(A, SsePsllq);
      } else {
        OpPsb(A, MmxPsllq, SsePsllq);
      }
      break;
    case 7:
      if (rde & RDE_VEX) {
        OpAvxPsb(A, SsePslldq);
      } else {
        OpPsb(A, MmxPslldq, SsePslldq);
      }
      break;
    default:
      OpUdImpl(m);
  }
}

void OpSsePalignr(P) {
  if (rde & RDE_VEX) {
    // VPALIGNR is non-destructive 3-operand: src1 comes from VEX.vvvv (NOT
    // the destination register, unlike legacy 2-operand PALIGNR), and the
    // 256-bit YMM form operates on each 128-bit lane independently using
    // the same imm8 (Intel SDM: VPALIGNR-VEX.256 pseudocode processes
    // SRC1[127:0]/SRC2[127:0] and SRC1[255:128]/SRC2[255:128] separately).
    u8 x[32], y[32];
    unsigned i, n;
    n = Ymm(rde) ? 32 : 16;
    GetAvxReg(m, Vreg(rde), Ymm(rde), x);
    GetAvxRm(A, y);
    for (i = 0; i < n; i += 16) {
      SsePalignr(x + i, y + i, uimm0);
    }
    PutAvxReg(m, RexrReg(rde), Ymm(rde), x);
  } else if (Osz(rde)) {
    SsePalignr(XmmRexrReg(m, rde), GetModrmRegisterXmmPointerRead16(A), uimm0);
  } else {
#ifndef DISABLE_MMX
    MmxPalignr(XmmRexrReg(m, rde), GetModrmRegisterXmmPointerRead8(A), uimm0);
#else
    OpUdImpl(m);
#endif
  }
}

void OpSse(P, void MmxKernel(u8[8], const u8[8]),
           void SseKernel(u8[16], const u8[16])) {
  IGNORE_RACES_START();
  if (rde & RDE_VEX) {
    u8 x[32], y[32];
    unsigned i, n;
    n = Ymm(rde) ? 32 : 16;
    GetAvxReg(m, Vreg(rde), Ymm(rde), x);
    GetAvxRm(A, y);
    for (i = 0; i < n; i += 16) {
      SseKernel(x + i, y + i);
    }
    PutAvxReg(m, RexrReg(rde), Ymm(rde), x);
  } else if (Osz(rde)) {
    SseKernel(XmmRexrReg(m, rde), GetXmmAddress(A));
  } else {
#ifndef DISABLE_MMX
    MmxKernel(XmmRexrReg(m, rde), GetMmxAddress(A));
#else
    OpUdImpl(m);
#endif
  }
  IGNORE_RACES_END();
  if (!(rde & RDE_VEX) && IsMakingPath(m)) {
    Jitter(A,
           "z4P"    // res0 = GetXmmOrMemPointer(RexbRm)
           "r0s1="  // sav1 = res0
           "z4Q"    // res0 = GetXmmPointer(RexrReg)
           "s1a1="  // arg1 = sav1
           "t"      // arg0 = res0
           "c",     // call function
           Osz(rde) ? SseKernel : MmxKernel);
  }
}

void OpSsePtest(P) {
  u8 x[32], y[32];
  unsigned i, n;
  bool zf, cf;
  if (!Osz(rde) || ((rde & RDE_VEX) && Vreg(rde))) {
    OpUdImpl(m);
  }
  n = Ymm(rde) ? 32 : 16;
  GetAvxReg(m, RexrReg(rde), Ymm(rde), x);
  GetAvxRm(A, y);
  zf = true;
  cf = true;
  for (i = 0; i < n; ++i) {
    if (x[i] & y[i]) zf = false;
    if ((~x[i]) & y[i]) cf = false;
  }
  m->flags = SetFlag(m->flags, FLAGS_CF, cf);
  m->flags = SetFlag(m->flags, FLAGS_ZF, zf);
  m->flags = SetFlag(m->flags, FLAGS_SF, false);
  m->flags = SetFlag(m->flags, FLAGS_OF, false);
  m->flags = SetFlag(m->flags, FLAGS_AF, false);
  m->flags = SetFlag(m->flags, FLAGS_PF, false);
}

static unsigned PcmpExplicitLength(const u8 reg[8], bool qword,
                                   unsigned limit) {
  i64 value;
  value = qword ? (i64)Get64(reg) : (i32)Get32(reg);
  if (value <= -(i64)limit || value >= (i64)limit) return limit;
  return value < 0 ? -value : value;
}

static unsigned PcmpImplicitLength(const u8 x[16], bool words,
                                   unsigned limit) {
  unsigned i;
  for (i = 0; i < limit; ++i) {
    if (words ? !Get16(x + i * 2) : !x[i]) return i;
  }
  return limit;
}

static i32 PcmpElement(const u8 x[16], unsigned i, bool words,
                       bool is_signed) {
  if (words) {
    u16 value = Get16(x + i * 2);
    return is_signed ? (i16)value : value;
  } else {
    return is_signed ? (i8)x[i] : x[i];
  }
}

static bool PcmpOverride(unsigned mode, bool valid_a, bool valid_b,
                         bool comparison) {
  switch (mode) {
    case 0:  // equal any
    case 1:  // ranges
      return valid_a && valid_b && comparison;
    case 2:  // equal each
      return valid_a == valid_b && (!valid_a || comparison);
    case 3:  // equal ordered
      return !valid_a || (valid_b && comparison);
    default:
      __builtin_unreachable();
  }
}

static unsigned PcmpAggregate(const u8 a[16], const u8 b[16], unsigned len_a,
                              unsigned len_b, unsigned imm, unsigned limit) {
  bool words, is_signed, valid_a, valid_b, comparison;
  unsigned i, j, k, mode, intres1, intres2, valid_b_mask;
  words = imm & 1;
  is_signed = imm & 2;
  mode = imm >> 2 & 3;
  intres1 = 0;
  switch (mode) {
    case 0:  // equal any
      for (j = 0; j < limit; ++j) {
        valid_b = j < len_b;
        for (i = 0; i < limit; ++i) {
          valid_a = i < len_a;
          comparison = PcmpElement(a, i, words, is_signed) ==
                       PcmpElement(b, j, words, is_signed);
          if (PcmpOverride(mode, valid_a, valid_b, comparison)) {
            intres1 |= 1u << j;
            break;
          }
        }
      }
      break;
    case 1:  // ranges
      for (j = 0; j < limit; ++j) {
        valid_b = j < len_b;
        for (i = 0; i < limit; i += 2) {
          i32 value = PcmpElement(b, j, words, is_signed);
          bool lower = PcmpOverride(
              mode, i < len_a, valid_b,
              value >= PcmpElement(a, i, words, is_signed));
          bool upper = PcmpOverride(
              mode, i + 1 < len_a, valid_b,
              value <= PcmpElement(a, i + 1, words, is_signed));
          if (lower && upper) {
            intres1 |= 1u << j;
            break;
          }
        }
      }
      break;
    case 2:  // equal each
      for (i = 0; i < limit; ++i) {
        valid_a = i < len_a;
        valid_b = i < len_b;
        comparison = PcmpElement(a, i, words, is_signed) ==
                     PcmpElement(b, i, words, is_signed);
        if (PcmpOverride(mode, valid_a, valid_b, comparison)) {
          intres1 |= 1u << i;
        }
      }
      break;
    case 3:  // equal ordered
      for (j = 0; j < limit; ++j) {
        bool match = true;
        for (i = 0, k = j; k < limit; ++i, ++k) {
          valid_a = i < len_a;
          valid_b = k < len_b;
          comparison = PcmpElement(a, i, words, is_signed) ==
                       PcmpElement(b, k, words, is_signed);
          if (!PcmpOverride(mode, valid_a, valid_b, comparison)) {
            match = false;
            break;
          }
        }
        if (match) intres1 |= 1u << j;
      }
      break;
    default:
      __builtin_unreachable();
  }
  intres2 = intres1;
  if (imm & 0x10) {
    if (imm & 0x20) {
      valid_b_mask = len_b == limit ? (1u << limit) - 1 : (1u << len_b) - 1;
      intres2 ^= valid_b_mask;
    } else {
      intres2 ^= (1u << limit) - 1;
    }
  }
  return intres2 & ((1u << limit) - 1);
}

void OpPcmpxstrx(P) {
  bool explicit_length, mask_result, words;
  unsigned i, index, len_a, len_b, limit, intres2;
  u8 a[16], b[16];
  if (!Osz(rde) || Ymm(rde) || ((rde & RDE_VEX) && Vreg(rde))) {
    OpUdImpl(m);
  }
  words = uimm0 & 1;
  limit = words ? 8 : 16;
  explicit_length = Mopcode(rde) < 0x362;
  mask_result = !(Mopcode(rde) & 1);
  memcpy(a, XmmRexrReg(m, rde), 16);
  memcpy(b, GetModrmRegisterXmmPointerRead16(A), 16);
  if (explicit_length) {
    len_a = PcmpExplicitLength(m->ax, Rexw(rde), limit);
    len_b = PcmpExplicitLength(m->dx, Rexw(rde), limit);
  } else {
    len_a = PcmpImplicitLength(a, words, limit);
    len_b = PcmpImplicitLength(b, words, limit);
  }
  intres2 = PcmpAggregate(a, b, len_a, len_b, uimm0, limit);
  if (mask_result) {
    memset(m->xmm[0], 0, 16);
    if (uimm0 & 0x40) {
      for (i = 0; i < limit; ++i) {
        if (words) {
          Put16(m->xmm[0] + i * 2, -(!!(intres2 & (1u << i))));
        } else {
          m->xmm[0][i] = -(!!(intres2 & (1u << i)));
        }
      }
    } else {
      Put16(m->xmm[0], intres2);
    }
    if (rde & RDE_VEX) memset(m->ymmh[0], 0, 16);
  } else {
    index = limit;
    if (intres2) {
      if (uimm0 & 0x40) {
        for (i = limit; i--;) {
          if (intres2 & (1u << i)) {
            index = i;
            break;
          }
        }
      } else {
        for (i = 0; i < limit; ++i) {
          if (intres2 & (1u << i)) {
            index = i;
            break;
          }
        }
      }
    }
    Put64(m->cx, (u32)index);
  }
  m->flags = SetFlag(m->flags, FLAGS_CF, intres2 != 0);
  m->flags = SetFlag(m->flags, FLAGS_ZF, len_b < limit);
  m->flags = SetFlag(m->flags, FLAGS_SF, len_a < limit);
  m->flags = SetFlag(m->flags, FLAGS_OF, intres2 & 1);
  m->flags = SetFlag(m->flags, FLAGS_AF, false);
  m->flags = SetFlag(m->flags, FLAGS_PF, false);
}

void OpAvxPermd(P) {
  u8 idx[32], src[32], dst[32];
  unsigned i, n, lanes;
  n = Ymm(rde) ? 32 : 16;
  lanes = n / 4;
  GetAvxReg(m, Vreg(rde), Ymm(rde), idx);
  GetAvxRm(A, src);
  for (i = 0; i < lanes; ++i) {
    Put32(dst + i * 4, Get32(src + (Get32(idx + i * 4) & (lanes - 1)) * 4));
  }
  PutAvxReg(m, RexrReg(rde), Ymm(rde), dst);
}

void OpAvxVarShift(P) {
  u8 x[32], y[32], z[32];
  unsigned i, n;
  u32 s32;
  u64 s64;
  n = Ymm(rde) ? 32 : 16;
  GetAvxReg(m, Vreg(rde), Ymm(rde), x);
  GetAvxRm(A, y);
  switch (Mopcode(rde)) {
    case 0x245:  // vpsrlvd/vpsrlvq
      if (Rexw(rde)) {
        for (i = 0; i < n; i += 8) {
          s64 = Read64(y + i);
          Put64(z + i, s64 > 63 ? 0 : Read64(x + i) >> s64);
        }
      } else {
        for (i = 0; i < n; i += 4) {
          s32 = Read32(y + i);
          Put32(z + i, s32 > 31 ? 0 : Read32(x + i) >> s32);
        }
      }
      break;
    case 0x246:  // vpsravd
#ifndef TINY
      if (Rexw(rde)) OpUdImpl(m);
#endif
      for (i = 0; i < n; i += 4) {
        s32 = Read32(y + i);
        Put32(z + i,
              s32 > 31 ? -((i32)Read32(x + i) < 0) : (i32)Read32(x + i) >> s32);
      }
      break;
    case 0x247:  // vpsllvd/vpsllvq
      if (Rexw(rde)) {
        for (i = 0; i < n; i += 8) {
          s64 = Read64(y + i);
          Put64(z + i, s64 > 63 ? 0 : Read64(x + i) << s64);
        }
      } else {
        for (i = 0; i < n; i += 4) {
          s32 = Read32(y + i);
          Put32(z + i, s32 > 31 ? 0 : Read32(x + i) << s32);
        }
      }
      break;
    default:
      OpUdImpl(m);
      return;
  }
  PutAvxReg(m, RexrReg(rde), Ymm(rde), z);
}

static void OpSse4(P, void MmxKernel(u8[8], const u8[8]),
                   void SseKernel(u8[16], const u8[16])) {
  if (!Osz(rde)) OpUdImpl(m);
  OpSse(A, MmxKernel, SseKernel);
}

void OpAvxBlendd(P) {
  u8 x[32], y[32], z[32];
  unsigned i, n, mask;
  n = Ymm(rde) ? 32 : 16;
  mask = uimm0;
  GetAvxReg(m, Vreg(rde), Ymm(rde), x);
  GetAvxRm(A, y);
  for (i = 0; i < n; i += 4) {
    memcpy(z + i, mask & (1u << (i / 4)) ? y + i : x + i, 4);
  }
  PutAvxReg(m, RexrReg(rde), Ymm(rde), z);
}

void OpAvxPermq(P) {
  u8 x[32], z[32];
  unsigned i;
  if (!Ymm(rde) || !Rexw(rde)) {
    OpUdImpl(m);
    return;
  }
  GetAvxRm(A, x);
  for (i = 0; i < 4; ++i) {
    memcpy(z + i * 8, x + ((uimm0 >> (i * 2)) & 3) * 8, 8);
  }
  PutAvxReg(m, RexrReg(rde), true, z);
}

// clang-format off
void OpSsePunpcklbw(P) { OpSse(A, MmxPunpcklbw, SsePunpcklbw); }
void OpSsePunpcklwd(P) { OpSse(A, MmxPunpcklwd, SsePunpcklwd); }
void OpSsePunpckldq(P) { OpSse(A, MmxPunpckldq, SsePunpckldq); }
void OpSsePacksswb(P) { OpSse(A, MmxPacksswb, SsePacksswb); }
void OpSsePcmpgtd(P) { OpSse(A, MmxPcmpgtd, SsePcmpgtd); }
void OpSsePcmpgtq(P) { OpSse4(A, MmxPcmpgtq, SsePcmpgtq); }
void OpSsePhminposuw(P) {
  if (!Osz(rde) || Ymm(rde) || ((rde & RDE_VEX) && Vreg(rde))) {
    OpUdImpl(m);
  }
  OpSse(A, MmxPhminposuw, SsePhminposuw);
}
void OpSsePackusdw(P) { OpSse4(A, MmxPackusdw, SsePackusdw); }
void OpSsePackuswb(P) { OpSse(A, MmxPackuswb, SsePackuswb); }
void OpSsePunpckhbw(P) { OpSse(A, MmxPunpckhbw, SsePunpckhbw); }
void OpSsePunpckhwd(P) { OpSse(A, MmxPunpckhwd, SsePunpckhwd); }
void OpSsePunpckhdq(P) { OpSse(A, MmxPunpckhdq, SsePunpckhdq); }
void OpSsePackssdw(P) { OpSse(A, MmxPackssdw, SsePackssdw); }
void OpSsePunpcklqdq(P) { OpSse(A, MmxPunpcklqdq, SsePunpcklqdq); }
void OpSsePunpckhqdq(P) { OpSse(A, MmxPunpckhqdq, SsePunpckhqdq); }
void OpSsePcmpeqd(P) { OpSse(A, MmxPcmpeqd, SsePcmpeqd); }
void OpSsePcmpeqq(P) { OpSse4(A, MmxPcmpeqq, SsePcmpeqq); }
void OpSsePsrlwv(P) { OpSse(A, MmxPsrlwv, SsePsrlwv); }
void OpSsePsrldv(P) { OpSse(A, MmxPsrldv, SsePsrldv); }
void OpSsePsrlqv(P) { OpSse(A, MmxPsrlqv, SsePsrlqv); }
void OpSsePaddq(P) { OpSse(A, MmxPaddq, SsePaddq); }
void OpSsePsubusb(P) { OpSse(A, MmxPsubusb, SsePsubusb); }
void OpSsePsubusw(P) { OpSse(A, MmxPsubusw, SsePsubusw); }
void OpSsePaddusb(P) { OpSse(A, MmxPaddusb, SsePaddusb); }
void OpSsePsrawv(P) { OpSse(A, MmxPsrawv, SsePsrawv); }
void OpSsePsradv(P) { OpSse(A, MmxPsradv, SsePsradv); }
void OpSsePmulhuw(P) { OpSse(A, MmxPmulhuw, SsePmulhuw); }
void OpSsePsubsb(P) { OpSse(A, MmxPsubsb, SsePsubsb); }
void OpSsePminsb(P) { OpSse4(A, MmxPminsb, SsePminsb); }
void OpSsePminsd(P) { OpSse4(A, MmxPminsd, SsePminsd); }
void OpSsePminsw(P) { OpSse(A, MmxPminsw, SsePminsw); }
void OpSsePminud(P) { OpSse4(A, MmxPminud, SsePminud); }
void OpSsePminuw(P) { OpSse4(A, MmxPminuw, SsePminuw); }
void OpSsePaddsb(P) { OpSse(A, MmxPaddsb, SsePaddsb); }
void OpSsePmaxsb(P) { OpSse4(A, MmxPmaxsb, SsePmaxsb); }
void OpSsePmaxsd(P) { OpSse4(A, MmxPmaxsd, SsePmaxsd); }
void OpSsePmaxsw(P) { OpSse(A, MmxPmaxsw, SsePmaxsw); }
void OpSsePmaxud(P) { OpSse4(A, MmxPmaxud, SsePmaxud); }
void OpSsePmaxuw(P) { OpSse4(A, MmxPmaxuw, SsePmaxuw); }
void OpSsePsllwv(P) { OpSse(A, MmxPsllwv, SsePsllwv); }
void OpSsePslldv(P) { OpSse(A, MmxPslldv, SsePslldv); }
void OpSsePsllqv(P) { OpSse(A, MmxPsllqv, SsePsllqv); }
void OpSsePmuludq(P) { OpSse(A, MmxPmuludq, SsePmuludq); }
void OpSsePmuldq(P) { OpSse4(A, MmxPmuldq, SsePmuldq); }
void OpSsePmaddwd(P) { OpSse(A, MmxPmaddwd, SsePmaddwd); }
void OpSsePsadbw(P) { OpSse(A, MmxPsadbw, SsePsadbw); }
void OpSsePsubd(P) { OpSse(A, MmxPsubd, SsePsubd); }
void OpSsePsubq(P) { OpSse(A, MmxPsubq, SsePsubq); }
void OpSsePaddd(P) { OpSse(A, MmxPaddd, SsePaddd); }
void OpSsePshufb(P) { OpSse(A, MmxPshufb, SsePshufb); }
void OpSsePhaddw(P) { OpSse(A, MmxPhaddw, SsePhaddw); }
void OpSsePhaddd(P) { OpSse(A, MmxPhaddd, SsePhaddd); }
void OpSsePmaddubsw(P) { OpSse(A, MmxPmaddubsw, SsePmaddubsw); }
void OpSsePhsubw(P) { OpSse(A, MmxPhsubw, SsePhsubw); }
void OpSsePhsubd(P) { OpSse(A, MmxPhsubd, SsePhsubd); }
void OpSsePsignb(P) { OpSse(A, MmxPsignb, SsePsignb); }
void OpSsePsignw(P) { OpSse(A, MmxPsignw, SsePsignw); }
void OpSsePsignd(P) { OpSse(A, MmxPsignd, SsePsignd); }
void OpSsePmulhrsw(P) { OpSse(A, MmxPmulhrsw, SsePmulhrsw); }
void OpSsePabsw(P) { OpSse(A, MmxPabsw, SsePabsw); }
void OpSsePabsd(P) { OpSse(A, MmxPabsd, SsePabsd); }
void OpSsePmulld(P) { OpSse4(A, MmxPmulld, SsePmulld); }
