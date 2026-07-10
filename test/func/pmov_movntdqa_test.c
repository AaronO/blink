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
╚══════════════════════════════════════════════════════════════════════════════╝*/
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <string.h>

static sigjmp_buf g_jmp;
static volatile sig_atomic_t g_got_sigill;
static uint8_t g_aligned[32] __attribute__((__aligned__(32)));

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

static int TestPmovState(void) {
  unsigned i;
  uint16_t w;
  uint8_t legacy[32], vex128[32], vex256[32];
  uint8_t want_legacy[32], want_vex128[32], want_vex256[32];
  const int8_t src[16] = {-128, -65, -2, -1, 0, 1, 63, 127,
                          126,  64,  9,  3, 2, 1, 0,   -127};
  const uint8_t legacy_seed[32] = {
      0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5,
      0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5,
      0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5,
      0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5,
  };
  const uint8_t vex_seed[32] = {
      0xb6, 0xb6, 0xb6, 0xb6, 0xb6, 0xb6, 0xb6, 0xb6,
      0xb6, 0xb6, 0xb6, 0xb6, 0xb6, 0xb6, 0xb6, 0xb6,
      0xb6, 0xb6, 0xb6, 0xb6, 0xb6, 0xb6, 0xb6, 0xb6,
      0xb6, 0xb6, 0xb6, 0xb6, 0xb6, 0xb6, 0xb6, 0xb6,
  };
  asm volatile("vmovdqu\t%3,%%ymm1\n\t"
               "pmovsxbw\t%5,%%xmm1\n\t"
               "vmovdqu\t%%ymm1,%0\n\t"
               "vmovdqu\t%4,%%ymm2\n\t"
               "vpmovsxbw\t%5,%%xmm2\n\t"
               "vmovdqu\t%%ymm2,%1\n\t"
               "vpmovsxbw\t%5,%%ymm3\n\t"
               "vmovdqu\t%%ymm3,%2"
               : "=m"(legacy), "=m"(vex128), "=m"(vex256)
               : "m"(legacy_seed), "m"(vex_seed), "m"(src)
               : "xmm1", "xmm2", "xmm3", "memory");
  memcpy(want_legacy, legacy_seed, sizeof(want_legacy));
  memset(want_vex128, 0, sizeof(want_vex128));
  memset(want_vex256, 0, sizeof(want_vex256));
  for (i = 0; i < 8; ++i) {
    w = (uint16_t)(int16_t)src[i];
    want_legacy[i * 2 + 0] = w;
    want_legacy[i * 2 + 1] = w >> 8;
    want_vex128[i * 2 + 0] = w;
    want_vex128[i * 2 + 1] = w >> 8;
  }
  for (i = 0; i < 16; ++i) {
    w = (uint16_t)(int16_t)src[i];
    want_vex256[i * 2 + 0] = w;
    want_vex256[i * 2 + 1] = w >> 8;
  }
  return !memcmp(legacy, want_legacy, sizeof(legacy)) &&
         !memcmp(vex128, want_vex128, sizeof(vex128)) &&
         !memcmp(vex256, want_vex256, sizeof(vex256));
}

static int TestMovntdqaMemory(void) {
  uint8_t legacy[16], vex128[16], vex256[32];
  const uint8_t src[32] __attribute__((__aligned__(32))) = {
      0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
      0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff,
      0x10, 0x21, 0x32, 0x43, 0x54, 0x65, 0x76, 0x87,
      0x98, 0xa9, 0xba, 0xcb, 0xdc, 0xed, 0xfe, 0x0f,
  };
  asm volatile("movntdqa\t%3,%%xmm1\n\t"
               "movdqu\t%%xmm1,%0\n\t"
               "vmovntdqa\t%3,%%xmm2\n\t"
               "vmovdqu\t%%xmm2,%1\n\t"
               "vmovntdqa\t%3,%%ymm3\n\t"
               "vmovdqu\t%%ymm3,%2"
               : "=m"(legacy), "=m"(vex128), "=m"(vex256)
               : "m"(src)
               : "xmm1", "xmm2", "xmm3", "memory");
  return !memcmp(legacy, src, sizeof(legacy)) &&
         !memcmp(vex128, src, sizeof(vex128)) &&
         !memcmp(vex256, src, sizeof(vex256));
}

__attribute__((__noinline__)) static void PmovMissing66(void) {
  asm volatile(".byte\t0x0f,0x38,0x20,0xc1" : : : "xmm0", "xmm1");
}

__attribute__((__noinline__)) static void VpmovNonreservedVvvv(void) {
  asm volatile(".byte\t0xc4,0xe2,0x71,0x20,0xc1" : : : "xmm0", "xmm1");
}

__attribute__((__noinline__)) static void MovntdqaMissing66(void) {
  asm volatile(".byte\t0x0f,0x38,0x2a,0x00" : : "a"(g_aligned) : "xmm0");
}

__attribute__((__noinline__)) static void VmovntdqaNonreservedVvvv(void) {
  asm volatile(".byte\t0xc4,0xe2,0x71,0x2a,0x00"
               :
               : "a"(g_aligned)
               : "xmm0");
}

__attribute__((__noinline__)) static void MovntdqaRegister(void) {
  asm volatile(".byte\t0x66,0x0f,0x38,0x2a,0xc1" : : : "xmm0", "xmm1");
}

__attribute__((__noinline__)) static void VmovntdqaRegister(void) {
  asm volatile(".byte\t0xc4,0xe2,0x7d,0x2a,0xc1" : : : "xmm0", "xmm1");
}

int main(void) {
  if (!IsBlink()) return 0;
  if (!TestPmovState()) return 1;
  if (!TestMovntdqaMemory()) return 2;
  if (!ExpectSigill(PmovMissing66)) return 3;
  if (!ExpectSigill(VpmovNonreservedVvvv)) return 4;
  if (!ExpectSigill(MovntdqaMissing66)) return 5;
  if (!ExpectSigill(VmovntdqaNonreservedVvvv)) return 6;
  if (!ExpectSigill(MovntdqaRegister)) return 7;
  if (!ExpectSigill(VmovntdqaRegister)) return 8;
  return 0;
}
