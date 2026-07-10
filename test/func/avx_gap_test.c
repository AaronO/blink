/*-*- mode:c;indent-tabs-mode:nil;c-basic-offset:2;tab-width:8;coding:utf-8 -*-│
│ vi: set et ft=c ts=2 sts=2 sw=2 fenc=utf-8                               :vi │
╞═════════════════════════════════════════════════════════════════════════════╡
│ Copyright 2026 Justine Alexandra Roberts Tunney                              │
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
╚═══════════════════════════════════════════════════════════════════════════════════╝*/
#include <stdint.h>
#include <string.h>

static int IsBlink(void) {
  uint32_t ax, bx, cx, dx;
  ax = 0x40000000;
  cx = 0;
  asm volatile("cpuid" : "+a"(ax), "=b"(bx), "+c"(cx), "=d"(dx));
  return bx == 0x756e6547 && cx == 0x42656e69 && dx == 0x6b6e696c;
}

static int Eq(const void *a, const void *b, unsigned n) {
  return !memcmp(a, b, n);
}

static int Near(float x, float y) {
  float d = x - y;
  return (d < 0 ? -d : d) < .001f;
}

static int TestPermilpd(void) {
  uint64_t gotvar[4], gotimm[4], gotxmm[4];
  const uint64_t src[4] = {10, 11, 20, 21};
  const uint64_t ctl[4] = {0, 2, 2, 0};
  const uint64_t dirty[4] = {91, 92, 93, 94};
  const uint64_t wantvar[4] = {10, 11, 21, 20};
  const uint64_t wantimm[4] = {11, 10, 20, 21};
  const uint64_t wantxmm[4] = {11, 11, 0, 0};
  asm volatile("vmovdqu\t%3,%%ymm1\n\t"
               "vmovdqu\t%4,%%ymm2\n\t"
               "vpermilpd\t%%ymm2,%%ymm1,%%ymm3\n\t"
               "vmovdqu\t%%ymm3,%0\n\t"
               "vpermilpd\t$9,%%ymm1,%%ymm4\n\t"
               "vmovdqu\t%%ymm4,%1\n\t"
               "vmovdqu\t%5,%%ymm5\n\t"
               "vpermilpd\t$3,%%xmm1,%%xmm5\n\t"
               "vmovdqu\t%%ymm5,%2"
               : "=m"(gotvar), "=m"(gotimm), "=m"(gotxmm)
               : "m"(src), "m"(ctl), "m"(dirty)
               : "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "memory");
  return Eq(gotvar, wantvar, sizeof(gotvar)) &&
         Eq(gotimm, wantimm, sizeof(gotimm)) &&
         Eq(gotxmm, wantxmm, sizeof(gotxmm));
}

static int TestBroadcastsd(void) {
  uint64_t got[4];
  const uint64_t value = 0x0123456789abcdef;
  const uint64_t want[4] = {0x0123456789abcdef, 0x0123456789abcdef,
                            0x0123456789abcdef, 0x0123456789abcdef};
  asm volatile("vbroadcastsd\t%1,%%ymm1\n\t"
               "vmovdqu\t%%ymm1,%0"
               : "=m"(got)
               : "m"(value)
               : "xmm1", "memory");
  return Eq(got, want, sizeof(got));
}

static int TestVtest(void) {
  uint64_t flags1, flags2, flags3;
  const uint32_t clearps[8] = {0};
  const uint32_t signps[8] = {0x80000000u, 0, 0, 0,
                              0, 0, 0, 0x80000000u};
  const uint64_t leftpd[2] = {0x8000000000000000ull, 0};
  const uint64_t rightpd[2] = {0, 0x8000000000000000ull};
  asm volatile("vmovdqu\t%3,%%ymm1\n\t"
               "vmovdqu\t%4,%%ymm2\n\t"
               "mov\t$0x8d5,%%rax\n\t"
               "push\t%%rax\n\t"
               "popfq\n\t"
               "vtestps\t%%ymm2,%%ymm1\n\t"
               "pushfq\n\t"
               "pop\t%0\n\t"
               "vmovdqu\t%4,%%ymm1\n\t"
               "mov\t$0x8d5,%%rax\n\t"
               "push\t%%rax\n\t"
               "popfq\n\t"
               "vtestps\t%%ymm1,%%ymm1\n\t"
               "pushfq\n\t"
               "pop\t%1\n\t"
               "vmovdqu\t%5,%%xmm1\n\t"
               "vmovdqu\t%6,%%xmm2\n\t"
               "mov\t$0x8d5,%%rax\n\t"
               "push\t%%rax\n\t"
               "popfq\n\t"
               "vtestpd\t%%xmm2,%%xmm1\n\t"
               "pushfq\n\t"
               "pop\t%2"
               : "=r"(flags1), "=r"(flags2), "=r"(flags3)
               : "m"(clearps), "m"(signps), "m"(leftpd), "m"(rightpd)
               : "rax", "xmm1", "xmm2", "cc", "memory");
  return (flags1 & 0x8d5) == 0x40 && (flags2 & 0x8d5) == 0x01 &&
         (flags3 & 0x8d5) == 0x40;
}

static int TestRound(void) {
  float gotps[8], gotss[8];
  double gotpd[4], gotsd[4];
  const float inps[8] = {1.8f, -1.2f, 2.5f, -2.5f,
                         3.9f, -3.1f, 4.0f, -4.0f};
  const float wantps[8] = {1, -2, 2, -3, 3, -4, 4, -4};
  const double inpd[4] = {1.2, -1.8, 2.0, -2.1};
  const double wantpd[4] = {2, -1, 2, -2};
  const float mergess[4] = {100, 6, 7, 8};
  const float valuess = 3.75f;
  const float wantss[8] = {3, 6, 7, 8, 0, 0, 0, 0};
  const double mergesd[2] = {100, 9};
  const double valuesd = -3.75;
  const double wantsd[4] = {-3, 9, 0, 0};
  const uint64_t dirty[4] = {~0ull, ~0ull, ~0ull, ~0ull};
  asm volatile("vmovdqu\t%4,%%ymm1\n\t"
               "vroundps\t$1,%%ymm1,%%ymm2\n\t"
               "vmovdqu\t%%ymm2,%0\n\t"
               "vmovdqu\t%5,%%ymm1\n\t"
               "vroundpd\t$2,%%ymm1,%%ymm2\n\t"
               "vmovdqu\t%%ymm2,%1\n\t"
               "vmovdqu\t%8,%%ymm3\n\t"
               "vmovdqu\t%6,%%xmm1\n\t"
               "vmovss\t%7,%%xmm2\n\t"
               "vroundss\t$3,%%xmm2,%%xmm1,%%xmm3\n\t"
               "vmovdqu\t%%ymm3,%2\n\t"
               "vmovdqu\t%8,%%ymm3\n\t"
               "vmovdqu\t%9,%%xmm1\n\t"
               "vmovsd\t%10,%%xmm2\n\t"
               "vroundsd\t$3,%%xmm2,%%xmm1,%%xmm3\n\t"
               "vmovdqu\t%%ymm3,%3"
               : "=m"(gotps), "=m"(gotpd), "=m"(gotss), "=m"(gotsd)
               : "m"(inps), "m"(inpd), "m"(mergess), "m"(valuess),
                 "m"(dirty), "m"(mergesd), "m"(valuesd)
               : "xmm1", "xmm2", "xmm3", "memory");
  return Eq(gotps, wantps, sizeof(gotps)) &&
         Eq(gotpd, wantpd, sizeof(gotpd)) &&
         Eq(gotss, wantss, sizeof(gotss)) &&
         Eq(gotsd, wantsd, sizeof(gotsd));
}

static int TestSqrt(void) {
  float gotps[8], gotss[8];
  double gotpd[4], gotsd[4], gotlegacy[2];
  const float inps[8] = {1, 4, 9, 16, 25, 36, 49, 64};
  const float wantps[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  const double inpd[4] = {4, 9, 16, 25};
  const double wantpd[4] = {2, 3, 4, 5};
  const float mergess[4] = {100, 6, 7, 8};
  const float valuess = 9;
  const float wantss[8] = {3, 6, 7, 8, 0, 0, 0, 0};
  const double mergesd[2] = {100, 9};
  const double valuesd = 16;
  const double wantsd[4] = {4, 9, 0, 0};
  const double legacy[2] = {4, 9};
  const double wantlegacy[2] = {2, 3};
  const uint64_t dirty[4] = {~0ull, ~0ull, ~0ull, ~0ull};
  asm volatile("vmovdqu\t%5,%%ymm1\n\t"
               "vsqrtps\t%%ymm1,%%ymm2\n\t"
               "vmovdqu\t%%ymm2,%0\n\t"
               "vmovdqu\t%6,%%ymm1\n\t"
               "vsqrtpd\t%%ymm1,%%ymm2\n\t"
               "vmovdqu\t%%ymm2,%1\n\t"
               "vmovdqu\t%9,%%ymm3\n\t"
               "vmovdqu\t%7,%%xmm1\n\t"
               "vmovss\t%8,%%xmm2\n\t"
               "vsqrtss\t%%xmm2,%%xmm1,%%xmm3\n\t"
               "vmovdqu\t%%ymm3,%2\n\t"
               "vmovdqu\t%9,%%ymm3\n\t"
               "vmovdqu\t%10,%%xmm1\n\t"
               "vmovsd\t%11,%%xmm2\n\t"
               "vsqrtsd\t%%xmm2,%%xmm1,%%xmm3\n\t"
               "vmovdqu\t%%ymm3,%3\n\t"
               "movdqu\t%12,%%xmm1\n\t"
               "sqrtpd\t%%xmm1,%%xmm2\n\t"
               "movdqu\t%%xmm2,%4"
               : "=m"(gotps), "=m"(gotpd), "=m"(gotss), "=m"(gotsd),
                 "=m"(gotlegacy)
               : "m"(inps), "m"(inpd), "m"(mergess), "m"(valuess),
                 "m"(dirty), "m"(mergesd), "m"(valuesd), "m"(legacy)
               : "xmm1", "xmm2", "xmm3", "memory");
  return Eq(gotps, wantps, sizeof(gotps)) &&
         Eq(gotpd, wantpd, sizeof(gotpd)) &&
         Eq(gotss, wantss, sizeof(gotss)) &&
         Eq(gotsd, wantsd, sizeof(gotsd)) &&
         Eq(gotlegacy, wantlegacy, sizeof(gotlegacy));
}

static int TestReciprocal(void) {
  float gotrsqrt[8], gotrcp[8], gotrsqrtss[8], gotrcpss[8];
  const float inrsqrt[8] = {4, 16, 64, 256, 1, .25f, .0625f, 1024};
  const float wantrsqrt[8] = {.5f, .25f, .125f, .0625f,
                              1, 2, 4, .03125f};
  const float inrcp[8] = {2, 4, 8, 16, .5f, .25f, .125f, 32};
  const float wantrcp[8] = {.5f, .25f, .125f, .0625f, 2, 4, 8, .03125f};
  const float merge[4] = {100, 6, 7, 8};
  const float rsqrtvalue = 16;
  const float rcpvalue = 4;
  const float wantss[8] = {.25f, 6, 7, 8, 0, 0, 0, 0};
  const uint64_t dirty[4] = {~0ull, ~0ull, ~0ull, ~0ull};
  unsigned i;
  asm volatile("vmovdqu\t%4,%%ymm1\n\t"
               "vrsqrtps\t%%ymm1,%%ymm2\n\t"
               "vmovdqu\t%%ymm2,%0\n\t"
               "vmovdqu\t%5,%%ymm1\n\t"
               "vrcpps\t%%ymm1,%%ymm2\n\t"
               "vmovdqu\t%%ymm2,%1\n\t"
               "vmovdqu\t%9,%%ymm3\n\t"
               "vmovdqu\t%6,%%xmm1\n\t"
               "vmovss\t%7,%%xmm2\n\t"
               "vrsqrtss\t%%xmm2,%%xmm1,%%xmm3\n\t"
               "vmovdqu\t%%ymm3,%2\n\t"
               "vmovdqu\t%9,%%ymm3\n\t"
               "vmovss\t%8,%%xmm2\n\t"
               "vrcpss\t%%xmm2,%%xmm1,%%xmm3\n\t"
               "vmovdqu\t%%ymm3,%3"
               : "=m"(gotrsqrt), "=m"(gotrcp), "=m"(gotrsqrtss),
                 "=m"(gotrcpss)
               : "m"(inrsqrt), "m"(inrcp), "m"(merge), "m"(rsqrtvalue),
                 "m"(rcpvalue), "m"(dirty)
               : "xmm1", "xmm2", "xmm3", "memory");
  for (i = 0; i < 8; ++i) {
    if (!Near(gotrsqrt[i], wantrsqrt[i])) return 0;
    if (!Near(gotrcp[i], wantrcp[i])) return 0;
  }
  return Near(gotrsqrtss[0], wantss[0]) &&
         Eq(gotrsqrtss + 1, wantss + 1, 7 * sizeof(float)) &&
         Near(gotrcpss[0], wantss[0]) &&
         Eq(gotrcpss + 1, wantss + 1, 7 * sizeof(float));
}

static int TestScalarLig(void) {
  float gotroundss[8], gotsqrtss[8], gotrsqrtss[8], gotrcpss[8];
  double gotroundsd[4], gotsqrtsd[4];
  const float mergef[4] = {100, 6, 7, 8};
  const double merged[2] = {100, 9};
  const float roundf = 3.75f, sqrtf = 9, rsqrtf = 16, rcpf = 4;
  const double roundd = -3.75, sqrtd = 16;
  const float wantroundss[8] = {3, 6, 7, 8};
  const double wantroundsd[4] = {-3, 9};
  const float wantsqrtss[8] = {3, 6, 7, 8};
  const double wantsqrtsd[4] = {4, 9};
  const float wantrecip[8] = {.25f, 6, 7, 8};
  const uint64_t dirty[4] = {~0ull, ~0ull, ~0ull, ~0ull};
  asm volatile("vmovdqu\t%6,%%ymm3\n\t"
               "vmovdqu\t%7,%%xmm1\n\t"
               "vmovss\t%8,%%xmm2\n\t"
               ".byte\t0xc4,0xe3,0x75,0x0a,0xda,0x03\n\t"
               "vmovdqu\t%%ymm3,%0\n\t"
               "vmovdqu\t%6,%%ymm3\n\t"
               "vmovdqu\t%9,%%xmm1\n\t"
               "vmovsd\t%10,%%xmm2\n\t"
               ".byte\t0xc4,0xe3,0x75,0x0b,0xda,0x03\n\t"
               "vmovdqu\t%%ymm3,%1\n\t"
               "vmovdqu\t%6,%%ymm3\n\t"
               "vmovdqu\t%7,%%xmm1\n\t"
               "vmovss\t%11,%%xmm2\n\t"
               ".byte\t0xc5,0xf6,0x51,0xda\n\t"
               "vmovdqu\t%%ymm3,%2\n\t"
               "vmovdqu\t%6,%%ymm3\n\t"
               "vmovdqu\t%9,%%xmm1\n\t"
               "vmovsd\t%12,%%xmm2\n\t"
               ".byte\t0xc5,0xf7,0x51,0xda\n\t"
               "vmovdqu\t%%ymm3,%3\n\t"
               "vmovdqu\t%6,%%ymm3\n\t"
               "vmovdqu\t%7,%%xmm1\n\t"
               "vmovss\t%13,%%xmm2\n\t"
               ".byte\t0xc5,0xf6,0x52,0xda\n\t"
               "vmovdqu\t%%ymm3,%4\n\t"
               "vmovdqu\t%6,%%ymm3\n\t"
               "vmovdqu\t%7,%%xmm1\n\t"
               "vmovss\t%14,%%xmm2\n\t"
               ".byte\t0xc5,0xf6,0x53,0xda\n\t"
               "vmovdqu\t%%ymm3,%5"
               : "=m"(gotroundss), "=m"(gotroundsd), "=m"(gotsqrtss),
                 "=m"(gotsqrtsd), "=m"(gotrsqrtss), "=m"(gotrcpss)
               : "m"(dirty), "m"(mergef), "m"(roundf), "m"(merged),
                 "m"(roundd), "m"(sqrtf), "m"(sqrtd), "m"(rsqrtf),
                 "m"(rcpf)
               : "xmm1", "xmm2", "xmm3", "memory");
  return Eq(gotroundss, wantroundss, sizeof(gotroundss)) &&
         Eq(gotroundsd, wantroundsd, sizeof(gotroundsd)) &&
         Eq(gotsqrtss, wantsqrtss, sizeof(gotsqrtss)) &&
         Eq(gotsqrtsd, wantsqrtsd, sizeof(gotsqrtsd)) &&
         Near(gotrsqrtss[0], wantrecip[0]) &&
         Eq(gotrsqrtss + 1, wantrecip + 1, 7 * sizeof(float)) &&
         Near(gotrcpss[0], wantrecip[0]) &&
         Eq(gotrcpss + 1, wantrecip + 1, 7 * sizeof(float));
}

int main(int argc, char *argv[]) {
  if (!IsBlink()) return 0;
  if (!TestPermilpd()) return 1;
  if (!TestBroadcastsd()) return 2;
  if (!TestVtest()) return 3;
  if (!TestRound()) return 4;
  if (!TestSqrt()) return 5;
  if (!TestReciprocal()) return 6;
  if (!TestScalarLig()) return 7;
  return 0;
}
