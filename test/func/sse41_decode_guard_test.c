/*-*- mode:c;indent-tabs-mode:nil;c-basic-offset:2;tab-width:8;coding:utf-8 -*-│
│ vi: set et ft=c ts=2 sts=2 sw=2 fenc=utf-8                               :vi │
╞════════════════════════════════════════════════════════════════════════════╡
│ Copyright 2026 Justine Alexandra Roberts Tunney                              │
│                                                                              │
│ Permission to use, copy, modify, and/or distribute this software for         │
│ any purpose with or without fee is hereby granted, provided that the above   │
│ copyright notice and this permission notice appear in all copies.            │
│                                                                              │
│ THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES    │
│ WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF             │
│ MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY  │
│ SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES           │
│ WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN ACTION │
│ OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN       │
│ CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.                     │
╚══════════════════════════════════════════════════════════════════════════════╝*/
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <string.h>

static sigjmp_buf g_jmp;
static volatile sig_atomic_t g_got_sigill;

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

static void OnSigill(int sig) {
  g_got_sigill = sig == SIGILL;
  siglongjmp(g_jmp, 1);
}

static int ExpectSigill(void (*fn)(void)) {
  int rc;
  struct sigaction oldsa;
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = OnSigill;
  sigemptyset(&sa.sa_mask);
  if (sigaction(SIGILL, &sa, &oldsa) == -1) return 0;
  g_got_sigill = 0;
  if (!sigsetjmp(g_jmp, 1)) fn();
  rc = g_got_sigill;
  sigaction(SIGILL, &oldsa, 0);
  return rc;
}

__attribute__((__noinline__)) static void PtestMissing66(void) {
  asm volatile(".byte\t0x0f,0x38,0x17,0xc1" : : : "xmm0", "xmm1");
}

__attribute__((__noinline__)) static void VptestNonreservedVvvv(void) {
  asm volatile(".byte\t0xc4,0xe2,0x71,0x17,0xc1" : : : "xmm0", "xmm1");
}

__attribute__((__noinline__)) static void PcmpeqqMissing66(void) {
  asm volatile(".byte\t0x0f,0x38,0x29,0xc1" : : : "xmm0", "xmm1");
}

static int TestPtest(void) {
  uint64_t legacyflags, vex128flags, vex256flags;
  const uint64_t low[2] = {0x0f0f0f0f0f0f0f0f, 0x0f0f0f0f0f0f0f0f};
  const uint64_t high[2] = {0xf0f0f0f0f0f0f0f0, 0xf0f0f0f0f0f0f0f0};
  const uint64_t ones[2] = {~0ull, ~0ull};
  const uint64_t bit[2] = {1, 0};
  const uint64_t split[4] = {~0ull, ~0ull, 0, 0};
  const uint64_t upperbit[4] = {0, 0, 1, 0};
  asm volatile("movdqu\t%3,%%xmm1\n\t"
               "movdqu\t%4,%%xmm2\n\t"
               "mov\t$0x8d5,%%rax\n\t"
               "push\t%%rax\n\t"
               "popfq\n\t"
               "ptest\t%%xmm2,%%xmm1\n\t"
               "pushfq\n\t"
               "pop\t%0\n\t"
               "vmovdqu\t%5,%%xmm1\n\t"
               "vmovdqu\t%6,%%xmm2\n\t"
               "mov\t$0x8d5,%%rax\n\t"
               "push\t%%rax\n\t"
               "popfq\n\t"
               "vptest\t%%xmm2,%%xmm1\n\t"
               "pushfq\n\t"
               "pop\t%1\n\t"
               "vmovdqu\t%7,%%ymm1\n\t"
               "vmovdqu\t%8,%%ymm2\n\t"
               "mov\t$0x8d5,%%rax\n\t"
               "push\t%%rax\n\t"
               "popfq\n\t"
               "vptest\t%%ymm2,%%ymm1\n\t"
               "pushfq\n\t"
               "pop\t%2"
               : "=r"(legacyflags), "=r"(vex128flags), "=r"(vex256flags)
               : "m"(low), "m"(high), "m"(ones), "m"(bit), "m"(split),
                 "m"(upperbit)
               : "rax", "xmm1", "xmm2", "cc", "memory");
  return (legacyflags & 0x8d5) == 0x40 &&
         (vex128flags & 0x8d5) == 0x01 &&
         (vex256flags & 0x8d5) == 0x40;
}

static int TestArithmetic(void) {
  uint64_t gotcmp[2], gotgt[2];
  uint32_t gotmul[4];
  const uint64_t cmpa[2] = {1, 2};
  const uint64_t cmpb[2] = {1, 3};
  const uint64_t wantcmp[2] = {~0ull, 0};
  const int32_t mula[4] = {2, -3, 0x40000000, INT32_MIN};
  const int32_t mulb[4] = {4, 5, 4, -1};
  const uint32_t wantmul[4] = {8, (uint32_t)-15, 0, 0x80000000u};
  const int64_t gta[2] = {5, -2};
  const int64_t gtb[2] = {4, -1};
  const uint64_t wantgt[2] = {~0ull, 0};
  asm volatile("movdqu\t%3,%%xmm1\n\t"
               "pcmpeqq\t%4,%%xmm1\n\t"
               "movdqu\t%%xmm1,%0\n\t"
               "movdqu\t%5,%%xmm1\n\t"
               "pmulld\t%6,%%xmm1\n\t"
               "movdqu\t%%xmm1,%1\n\t"
               "movdqu\t%7,%%xmm1\n\t"
               "pcmpgtq\t%8,%%xmm1\n\t"
               "movdqu\t%%xmm1,%2"
               : "=m"(gotcmp), "=m"(gotmul), "=m"(gotgt)
               : "m"(cmpa), "m"(cmpb), "m"(mula), "m"(mulb), "m"(gta),
                 "m"(gtb)
               : "xmm1", "memory");
  return Eq(gotcmp, wantcmp, sizeof(gotcmp)) &&
         Eq(gotmul, wantmul, sizeof(gotmul)) &&
         Eq(gotgt, wantgt, sizeof(gotgt));
}

int main(void) {
  if (!IsBlink()) return 0;
  if (!TestPtest()) return 1;
  if (!TestArithmetic()) return 2;
  if (!ExpectSigill(PtestMissing66)) return 3;
  if (!ExpectSigill(VptestNonreservedVvvv)) return 4;
  if (!ExpectSigill(PcmpeqqMissing66)) return 5;
  return 0;
}
