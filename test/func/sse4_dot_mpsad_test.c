/*-*- mode:c;indent-tabs-mode:nil;c-basic-offset:2;tab-width:8;coding:utf-8 -*-│
│ vi: set et ft=c ts=2 sts=2 sw=2 fenc=utf-8                               :vi │
╞══════════════════════════════════════════════════════════════════════════════╡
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
╚─────────────────────────────────────────────────────────────────────────────*/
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

__attribute__((__noinline__)) static void VdppdL1(void) {
  asm volatile(".byte\t0xc4,0xe3,0x75,0x41,0xda,0x33"
               :
               :
               : "xmm1", "xmm2", "xmm3");
}

__attribute__((__noinline__)) static void VdppdMissing66(void) {
  asm volatile(".byte\t0xc4,0xe3,0x70,0x41,0xda,0x33"
               :
               :
               : "xmm1", "xmm2", "xmm3");
}

static int TestDpps(void) {
  float gotlegacy[8], gotvex128[8], gotvex256[8], gotorder[8];
  const float a[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  const float b[8] = {10, 20, 30, 40, 1, 2, 3, 4};
  const float order[4] = {1e20f, 3, -1e20f, 4};
  const uint32_t dirty[8] = {0x7f123456, 0x7f123456, 0x7f123456,
                             0x7f123456, 0x7f123456, 0x7f123456,
                             0x7f123456, 0x7f123456};
  const uint32_t zero[4] = {0};
  asm volatile("vmovdqu\t%2,%%ymm3\n\t"
               "movups\t%1,%%xmm3\n\t"
               "dpps\t$0xf5,%3,%%xmm3\n\t"
               "vmovups\t%%ymm3,%0"
               : "=m"(gotlegacy)
               : "m"(a), "m"(dirty), "m"(b)
               : "xmm3", "memory");
  asm volatile("vmovdqu\t%2,%%ymm3\n\t"
               "vmovups\t%1,%%xmm1\n\t"
               "vdpps\t$0xf5,%3,%%xmm1,%%xmm3\n\t"
               "vmovups\t%%ymm3,%0"
               : "=m"(gotvex128)
               : "m"(a), "m"(dirty), "m"(b)
               : "xmm1", "xmm3", "memory");
  asm volatile("vmovups\t%1,%%ymm1\n\t"
               "vmovups\t%2,%%ymm2\n\t"
               "vdpps\t$0xf9,%%ymm2,%%ymm1,%%ymm3\n\t"
               "vmovups\t%%ymm3,%0"
               : "=m"(gotvex256)
               : "m"(a), "m"(b)
               : "xmm1", "xmm2", "xmm3", "memory");
  asm volatile("vmovups\t%1,%%xmm1\n\t"
               "vdpps\t$0xf1,%2,%%xmm1,%%xmm3\n\t"
               "vmovups\t%%ymm3,%0"
               : "=m"(gotorder)
               : "m"(order), "m"((const float[4]){1, 1, 1, 1})
               : "xmm1", "xmm3", "memory");
  return gotlegacy[0] == 300 && gotlegacy[1] == 0 &&
         gotlegacy[2] == 300 && gotlegacy[3] == 0 &&
         !memcmp(gotlegacy + 4, dirty + 4, 16) && gotvex128[0] == 300 &&
         gotvex128[1] == 0 && gotvex128[2] == 300 && gotvex128[3] == 0 &&
         !memcmp(gotvex128 + 4, zero, 16) && gotvex256[0] == 300 &&
         gotvex256[1] == 0 && gotvex256[2] == 0 && gotvex256[3] == 300 &&
         gotvex256[4] == 70 && gotvex256[5] == 0 && gotvex256[6] == 0 &&
         gotvex256[7] == 70 && gotorder[0] == 0 &&
         !memcmp(gotorder + 4, zero, 16);
}

static int TestDppd(void) {
  double gotlegacy[4], gotvex[4], gotw1[4];
  const double a[2] = {2, 3};
  const double b[2] = {4, 5};
  const uint64_t dirty[4] = {0x7fe123456789abcd, 0x7fe123456789abcd,
                             0x7fe123456789abcd, 0x7fe123456789abcd};
  const uint64_t zero[2] = {0};
  asm volatile("vmovdqu\t%2,%%ymm3\n\t"
               "movupd\t%1,%%xmm3\n\t"
               "dppd\t$0x31,%3,%%xmm3\n\t"
               "vmovupd\t%%ymm3,%0"
               : "=m"(gotlegacy)
               : "m"(a), "m"(dirty), "m"(b)
               : "xmm3", "memory");
  asm volatile("vmovdqu\t%2,%%ymm3\n\t"
               "vmovupd\t%1,%%xmm1\n\t"
               "vdppd\t$0x33,%3,%%xmm1,%%xmm3\n\t"
               "vmovupd\t%%ymm3,%0"
               : "=m"(gotvex)
               : "m"(a), "m"(dirty), "m"(b)
               : "xmm1", "xmm3", "memory");
  asm volatile("vmovdqu\t%3,%%ymm3\n\t"
               "vmovupd\t%1,%%xmm1\n\t"
               "vmovupd\t%2,%%xmm2\n\t"
               ".byte\t0xc4,0xe3,0xf1,0x41,0xda,0x33\n\t"
               "vmovupd\t%%ymm3,%0"
               : "=m"(gotw1)
               : "m"(a), "m"(b), "m"(dirty)
               : "xmm1", "xmm2", "xmm3", "memory");
  return gotlegacy[0] == 23 && gotlegacy[1] == 0 &&
         !memcmp(gotlegacy + 2, dirty + 2, 16) && gotvex[0] == 23 &&
         gotvex[1] == 23 && !memcmp(gotvex + 2, zero, 16) &&
         gotw1[0] == 23 && gotw1[1] == 23 &&
         !memcmp(gotw1 + 2, zero, 16);
}

static void ReferenceMpsadbw(uint16_t z[16], const uint8_t x[32],
                             const uint8_t y[32], unsigned control,
                             unsigned lanes) {
  unsigned i, j, k, a, b, sum;
  for (k = 0; k < lanes; ++k) {
    a = k * 16 + (((control >> (k * 3 + 2)) & 1) * 4);
    b = k * 16 + (((control >> (k * 3)) & 3) * 4);
    for (i = 0; i < 8; ++i) {
      sum = 0;
      for (j = 0; j < 4; ++j) {
        sum += x[a + i + j] >= y[b + j] ? x[a + i + j] - y[b + j]
                                         : y[b + j] - x[a + i + j];
      }
      z[k * 8 + i] = sum;
    }
  }
}

static int TestMpsadbw(void) {
  uint16_t gotlegacy[16], gotvex128[16], gotvex256[16];
  uint16_t wantlegacy[16], wantvex128[16], wantvex256[16];
  uint8_t a[32], b[32];
  const uint8_t dirty[32] = {
      0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5,
      0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5,
      0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5,
      0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5,
  };
  const uint8_t zero[16] = {0};
  unsigned i;
  for (i = 0; i < 32; ++i) {
    a[i] = i * 3 + 1;
    b[i] = 200 - i * 2;
  }
  ReferenceMpsadbw(wantlegacy, a, b, 0x05, 1);
  ReferenceMpsadbw(wantvex128, a, b, 0x02, 1);
  ReferenceMpsadbw(wantvex256, a, b, 0x35, 2);
  asm volatile("vmovdqu\t%2,%%ymm3\n\t"
               "movdqu\t%1,%%xmm3\n\t"
               "mpsadbw\t$0x05,%3,%%xmm3\n\t"
               "vmovdqu\t%%ymm3,%0"
               : "=m"(gotlegacy)
               : "m"(a), "m"(dirty), "m"(b)
               : "xmm3", "memory");
  asm volatile("vmovdqu\t%2,%%ymm3\n\t"
               "vmovdqu\t%1,%%xmm1\n\t"
               "vmpsadbw\t$0x02,%3,%%xmm1,%%xmm3\n\t"
               "vmovdqu\t%%ymm3,%0"
               : "=m"(gotvex128)
               : "m"(a), "m"(dirty), "m"(b)
               : "xmm1", "xmm3", "memory");
  asm volatile("vmovdqu\t%1,%%ymm1\n\t"
               "vmovdqu\t%2,%%ymm2\n\t"
               "vmpsadbw\t$0x35,%%ymm2,%%ymm1,%%ymm3\n\t"
               "vmovdqu\t%%ymm3,%0"
               : "=m"(gotvex256)
               : "m"(a), "m"(b)
               : "xmm1", "xmm2", "xmm3", "memory");
  return !memcmp(gotlegacy, wantlegacy, 16) &&
         !memcmp((uint8_t *)gotlegacy + 16, dirty + 16, 16) &&
         !memcmp(gotvex128, wantvex128, 16) &&
         !memcmp((uint8_t *)gotvex128 + 16, zero, 16) &&
         !memcmp(gotvex256, wantvex256, 32);
}

int main(void) {
  if (!IsBlink()) return 0;
  if (!TestDpps()) return 1;
  if (!TestDppd()) return 2;
  if (!TestMpsadbw()) return 3;
  if (!ExpectSigill(VdppdL1)) return 4;
  if (!ExpectSigill(VdppdMissing66)) return 5;
  return 0;
}
