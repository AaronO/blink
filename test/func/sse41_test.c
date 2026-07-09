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
  uint16_t gotw[8];
  uint32_t gotvps[4];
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
  const uint16_t dw[8] = {0, 1, 2, 3, 4, 5, 6, 7};
  const uint16_t sw[8] = {8, 9, 10, 11, 12, 13, 14, 15};
  const uint16_t wantw[8] = {8, 1, 10, 3, 4, 13, 6, 15};
  const uint32_t dps[4] = {1, 2, 3, 4};
  const uint32_t sps[4] = {5, 6, 7, 8};
  const uint32_t mps[4] = {0x80000000, 0, 0x80000000, 0};
  const uint32_t wantps[4] = {5, 2, 7, 4};
  const uint32_t wantpsi[4] = {5, 2, 3, 8};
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
               : "=m"(gotvps)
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
  asm volatile("movdqu\t%1,%%xmm1\n\t"
               "pblendw\t$0xa5,%2,%%xmm1\n\t"
               "movdqu\t%%xmm1,%0"
               : "=m"(gotw)
               : "m"(dw), "m"(sw)
               : "xmm1", "memory");
  asm volatile("movdqu\t%1,%%xmm1\n\t"
               "blendps\t$0x9,%2,%%xmm1\n\t"
               "movdqu\t%%xmm1,%0"
               : "=m"(gotps)
               : "m"(dps), "m"(sps)
               : "xmm1", "memory");
  asm volatile("movdqu\t%1,%%xmm1\n\t"
               "blendpd\t$0x2,%2,%%xmm1\n\t"
               "movdqu\t%%xmm1,%0"
               : "=m"(gotpd)
               : "m"(dpd), "m"(spd)
               : "xmm1", "memory");
  return Eq(gotb, wantb, sizeof(gotb)) &&
         Eq(gotw, wantw, sizeof(gotw)) &&
         Eq(gotvps, wantps, sizeof(gotvps)) &&
         Eq(gotps, wantpsi, sizeof(gotps)) &&
         Eq(gotpd, wantpd, sizeof(gotpd));
}

static int TestPmovzx(void) {
  uint16_t gotbw[8];
  uint32_t gotbd[4], gotwd[4];
  uint64_t gotbq[2], gotwq[2], gotdq[2];
  const uint8_t b[8] = {0x80, 1, 2, 0xff, 4, 5, 6, 7};
  const uint16_t w[4] = {0x8000, 1, 2, 0xffff};
  const uint32_t d[2] = {0x80000000, 0xffffffff};
  const uint16_t wantbw[8] = {0x80, 1, 2, 0xff, 4, 5, 6, 7};
  const uint32_t wantbd[4] = {0x80, 1, 2, 0xff};
  const uint64_t wantbq[2] = {0x80, 1};
  const uint32_t wantwd[4] = {0x8000, 1, 2, 0xffff};
  const uint64_t wantwq[2] = {0x8000, 1};
  const uint64_t wantdq[2] = {0x80000000, 0xffffffff};
  asm volatile("movq\t%1,%%xmm1\n\t"
               "pmovzxbw\t%%xmm1,%%xmm2\n\t"
               "movdqu\t%%xmm2,%0"
               : "=m"(gotbw)
               : "m"(b)
               : "xmm1", "xmm2", "memory");
  asm volatile("movq\t%1,%%xmm2\n\t"
               "pmovzxbd\t%%xmm2,%%xmm2\n\t"
               "movdqu\t%%xmm2,%0"
               : "=m"(gotbd)
               : "m"(b)
               : "xmm2", "memory");
  asm volatile("movq\t%1,%%xmm1\n\t"
               "pmovzxbq\t%%xmm1,%%xmm2\n\t"
               "movdqu\t%%xmm2,%0"
               : "=m"(gotbq)
               : "m"(b)
               : "xmm1", "xmm2", "memory");
  asm volatile("movq\t%1,%%xmm1\n\t"
               "pmovzxwd\t%%xmm1,%%xmm2\n\t"
               "movdqu\t%%xmm2,%0"
               : "=m"(gotwd)
               : "m"(w)
               : "xmm1", "xmm2", "memory");
  asm volatile("movq\t%1,%%xmm1\n\t"
               "pmovzxwq\t%%xmm1,%%xmm2\n\t"
               "movdqu\t%%xmm2,%0"
               : "=m"(gotwq)
               : "m"(w)
               : "xmm1", "xmm2", "memory");
  asm volatile("movq\t%1,%%xmm1\n\t"
               "pmovzxdq\t%%xmm1,%%xmm2\n\t"
               "movdqu\t%%xmm2,%0"
               : "=m"(gotdq)
               : "m"(d)
               : "xmm1", "xmm2", "memory");
  return Eq(gotbw, wantbw, sizeof(gotbw)) &&
         Eq(gotbd, wantbd, sizeof(gotbd)) &&
         Eq(gotbq, wantbq, sizeof(gotbq)) &&
         Eq(gotwd, wantwd, sizeof(gotwd)) &&
         Eq(gotwq, wantwq, sizeof(gotwq)) &&
         Eq(gotdq, wantdq, sizeof(gotdq));
}

static int TestPextr(void) {
  uint64_t gotb, gotw, gotd, gotq, gotbm;
  uint8_t gotmemb;
  uint16_t gotmemw;
  uint32_t gotmemd;
  uint64_t gotmemq;
  const uint8_t v[16] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
                         0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f};
  // register destinations must be zero-extended to 64 bits
  asm volatile("movdqu\t%4,%%xmm1\n\t"
               "mov\t$-1,%%rax\n\t"
               "pextrb\t$5,%%xmm1,%%eax\n\t"
               "mov\t%%rax,%0\n\t"
               "mov\t$-1,%%rax\n\t"
               "pextrw\t$3,%%xmm1,%%eax\n\t"
               "mov\t%%rax,%1\n\t"
               "mov\t$-1,%%rax\n\t"
               "pextrd\t$2,%%xmm1,%%eax\n\t"
               "mov\t%%rax,%2\n\t"
               "pextrq\t$1,%%xmm1,%%rax\n\t"
               "mov\t%%rax,%3"
               : "=m"(gotb), "=m"(gotw), "=m"(gotd), "=m"(gotq)
               : "m"(v)
               : "rax", "xmm1", "memory");
  // imm8 index is taken modulo the element count (21 & 15 == 5)
  asm volatile("movdqu\t%1,%%xmm1\n\t"
               "mov\t$-1,%%rax\n\t"
               "pextrb\t$21,%%xmm1,%%eax\n\t"
               "mov\t%%rax,%0"
               : "=m"(gotbm)
               : "m"(v)
               : "rax", "xmm1", "memory");
  // memory destinations store exactly 1/2/4/8 bytes
  asm volatile("movdqu\t%4,%%xmm1\n\t"
               "pextrb\t$15,%%xmm1,%0\n\t"
               "pextrw\t$1,%%xmm1,%1\n\t"
               "pextrd\t$1,%%xmm1,%2\n\t"
               "pextrq\t$0,%%xmm1,%3"
               : "=m"(gotmemb), "=m"(gotmemw), "=m"(gotmemd), "=m"(gotmemq)
               : "m"(v)
               : "xmm1", "memory");
  return gotb == 0x05 && gotw == 0x0706 && gotd == 0x0b0a0908 &&
         gotq == 0x0f0e0d0c0b0a0908 && gotbm == 0x05 && gotmemb == 0x0f &&
         gotmemw == 0x0302 && gotmemd == 0x07060504 &&
         gotmemq == 0x0706050403020100;
}

int main(int argc, char *argv[]) {
  if (!IsBlink()) return 0;
  if (!TestPinsr()) return 1;
  if (!TestRound()) return 2;
  if (!TestBlend()) return 3;
  if (!TestPmovzx()) return 4;
  if (!TestPextr()) return 5;
  return 0;
}
