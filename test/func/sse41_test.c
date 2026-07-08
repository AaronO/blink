/*-*- mode:c;indent-tabs-mode:nil;c-basic-offset:2;tab-width:8;coding:utf-8 -*-│
│ vi: set et ft=c ts=2 sts=2 sw=2 fenc=utf-8                               :vi │
╞══════════════════════════════════════════════════════════════════════════════╡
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
╚─────────────────────────────────────────────────────────────────────────────*/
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

static int TestPinsr(void) {
  uint64_t got[2];
  const uint64_t want[2] = {0x5566778800880000, 0x1122334455667788};
  asm volatile("pxor\t%%xmm1,%%xmm1\n\t"
               "mov\t$0x1122334455667788,%%rax\n\t"
               "pinsrb\t$2,%%eax,%%xmm1\n\t"
               "pinsrd\t$1,%%eax,%%xmm1\n\t"
               "pinsrq\t$1,%%rax,%%xmm1\n\t"
               "movdqu\t%%xmm1,%0"
               : "=m"(got)
               :
               : "rax", "xmm1", "memory");
  return Eq(got, want, sizeof(got));
}

static int TestRound(void) {
  float gotps[4], gotss[4];
  double gotpd[2], gotsd[2];
  const float inps[4] = {1.2f, 1.8f, -1.2f, -1.8f};
  const float inss[4] = {-1.2f, 8.0f, 9.0f, 10.0f};
  const float wantps[4] = {1.0f, 1.0f, -2.0f, -2.0f};
  const float wantss[4] = {-1.0f, 8.0f, 9.0f, 10.0f};
  const double inpd[2] = {2.5, -2.5};
  const double insd[2] = {3.75, 10.5};
  const double wantpd[2] = {2.0, -2.0};
  const double wantsd[2] = {3.0, 10.5};
  asm volatile("movaps\t%2,%%xmm1\n\t"
               "roundps\t$1,%%xmm1,%%xmm2\n\t"
               "movaps\t%%xmm2,%0\n\t"
               "movaps\t%3,%%xmm3\n\t"
               "roundss\t$2,%%xmm3,%%xmm3\n\t"
               "movaps\t%%xmm3,%1"
               : "=m"(gotps), "=m"(gotss)
               : "m"(inps), "m"(inss)
               : "xmm1", "xmm2", "xmm3", "memory");
  asm volatile("movapd\t%2,%%xmm1\n\t"
               "roundpd\t$0,%%xmm1,%%xmm2\n\t"
               "movapd\t%%xmm2,%0\n\t"
               "movapd\t%3,%%xmm5\n\t"
               "movsd\t%3,%%xmm6\n\t"
               "roundsd\t$3,%%xmm6,%%xmm5\n\t"
               "movapd\t%%xmm5,%1"
               : "=m"(gotpd), "=m"(gotsd)
               : "m"(inpd), "m"(insd)
               : "xmm1", "xmm2", "xmm5", "xmm6", "memory");
  return Eq(gotps, wantps, sizeof(gotps)) &&
         Eq(gotss, wantss, sizeof(gotss)) &&
         Eq(gotpd, wantpd, sizeof(gotpd)) &&
         Eq(gotsd, wantsd, sizeof(gotsd));
}

static int TestBlend(void) {
  uint8_t gotb[16];
  uint32_t gotps[4];
  uint64_t gotpd[2];
  const uint8_t db[16] = {0, 1, 2, 3, 4, 5, 6, 7,
                          8, 9, 10, 11, 12, 13, 14, 15};
  const uint8_t sb[16] = {16, 17, 18, 19, 20, 21, 22, 23,
                          24, 25, 26, 27, 28, 29, 30, 31};
  const uint8_t mb[16] = {0, 0x80, 0, 0x80, 0, 0x80, 0, 0x80,
                          0, 0x80, 0, 0x80, 0, 0x80, 0, 0x80};
  const uint8_t wantb[16] = {0, 17, 2, 19, 4, 21, 6, 23,
                             8, 25, 10, 27, 12, 29, 14, 31};
  const uint32_t dps[4] = {1, 2, 3, 4};
  const uint32_t sps[4] = {5, 6, 7, 8};
  const uint32_t mps[4] = {0x80000000, 0, 0x80000000, 0};
  const uint32_t wantps[4] = {5, 2, 7, 4};
  const uint64_t dpd[2] = {0x1111111111111111, 0x2222222222222222};
  const uint64_t spd[2] = {0xaaaaaaaaaaaaaaaa, 0xbbbbbbbbbbbbbbbb};
  const uint64_t mpd[2] = {0, 0x8000000000000000};
  const uint64_t wantpd[2] = {0x1111111111111111, 0xbbbbbbbbbbbbbbbb};
  asm volatile("movdqu\t%1,%%xmm0\n\t"
               "movdqu\t%2,%%xmm1\n\t"
               "movdqu\t%3,%%xmm2\n\t"
               "pblendvb\t%%xmm2,%%xmm1\n\t"
               "movdqu\t%%xmm1,%0"
               : "=m"(gotb)
               : "m"(mb), "m"(db), "m"(sb)
               : "xmm0", "xmm1", "xmm2", "memory");
  asm volatile("movdqu\t%1,%%xmm0\n\t"
               "movdqu\t%2,%%xmm1\n\t"
               "movdqu\t%3,%%xmm2\n\t"
               "blendvps\t%%xmm2,%%xmm1\n\t"
               "movdqu\t%%xmm1,%0"
               : "=m"(gotps)
               : "m"(mps), "m"(dps), "m"(sps)
               : "xmm0", "xmm1", "xmm2", "memory");
  asm volatile("movdqu\t%1,%%xmm0\n\t"
               "movdqu\t%2,%%xmm1\n\t"
               "movdqu\t%3,%%xmm2\n\t"
               "blendvpd\t%%xmm2,%%xmm1\n\t"
               "movdqu\t%%xmm1,%0"
               : "=m"(gotpd)
               : "m"(mpd), "m"(dpd), "m"(spd)
               : "xmm0", "xmm1", "xmm2", "memory");
  return Eq(gotb, wantb, sizeof(gotb)) &&
         Eq(gotps, wantps, sizeof(gotps)) &&
         Eq(gotpd, wantpd, sizeof(gotpd));
}

int main(int argc, char *argv[]) {
  if (!IsBlink()) return 0;
  if (!TestPinsr()) return 1;
  if (!TestRound()) return 2;
  if (!TestBlend()) return 3;
  return 0;
}
