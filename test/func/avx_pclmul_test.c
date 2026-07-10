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

struct Product {
  uint64_t lo;
  uint64_t hi;
};

typedef void (*PclmulFn)(uint8_t[32], const uint64_t[2],
                         const uint64_t[2], const uint8_t[32]);

static sigjmp_buf g_jmp;
static volatile sig_atomic_t g_got_sigill;

static int IsBlink(void) {
  uint32_t ax, bx, cx, dx;
  ax = 0x40000000;
  cx = 0;
  asm volatile("cpuid" : "+a"(ax), "=b"(bx), "+c"(cx), "=d"(dx));
  return bx == 0x756e6547 && cx == 0x42656e69 && dx == 0x6b6e696c;
}

static struct Product CarrylessMultiply(uint64_t a, uint64_t b) {
  unsigned i;
  struct Product z = {0, 0};
  for (i = 0; i < 64; ++i) {
    if ((b >> i) & 1) {
      z.lo ^= a << i;
      if (i) z.hi ^= a >> (64 - i);
    }
  }
  return z;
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

__attribute__((__noinline__)) static void VexMissing66(void) {
  asm volatile(".byte\t0xc4,0xe3,0x70,0x44,0xda,0x00"
               :
               :
               : "xmm1", "xmm2", "xmm3");
}

__attribute__((__noinline__)) static void VexL1(void) {
  asm volatile(".byte\t0xc4,0xe3,0x75,0x44,0xda,0x00"
               :
               :
               : "xmm1", "xmm2", "xmm3");
}

#define STR1(x) #x
#define STR(x) STR1(x)

#define DEFINE_REGISTER_CASE(NAME, IMM)                                      \
  static void NAME(uint8_t out[32], const uint64_t a[2],                    \
                   const uint64_t b[2], const uint8_t ones[32]) {            \
    asm volatile("movdqu\t(%1),%%xmm1\n\t"                                  \
                 "movdqu\t(%2),%%xmm2\n\t"                                  \
                 "vmovdqu\t(%3),%%ymm3\n\t"                                 \
                 "vpclmulqdq\t$" STR(IMM) ",%%xmm2,%%xmm1,%%xmm3\n\t"       \
                 "vmovdqu\t%%ymm3,(%0)"                                     \
                 :                                                            \
                 : "r"(out), "r"(a), "r"(b), "r"(ones)                     \
                 : "xmm1", "xmm2", "xmm3", "memory");                     \
  }

#define DEFINE_MEMORY_CASE(NAME, IMM)                                        \
  static void NAME(uint8_t out[32], const uint64_t a[2],                    \
                   const uint64_t b[2], const uint8_t ones[32]) {            \
    asm volatile("movdqu\t(%1),%%xmm4\n\t"                                  \
                 "vmovdqu\t(%3),%%ymm5\n\t"                                 \
                 "vpclmulqdq\t$" STR(IMM) ",(%2),%%xmm4,%%xmm5\n\t"          \
                 "vmovdqu\t%%ymm5,(%0)"                                     \
                 :                                                            \
                 : "r"(out), "r"(a), "r"(b), "r"(ones)                     \
                 : "xmm4", "xmm5", "memory");                              \
  }

#define DEFINE_LEGACY_CASE(NAME, IMM)                                        \
  static void NAME(uint8_t out[32], const uint64_t a[2],                    \
                   const uint64_t b[2], const uint8_t ones[32]) {            \
    asm volatile("vmovdqu\t(%3),%%ymm6\n\t"                                 \
                 "movdqu\t(%1),%%xmm6\n\t"                                  \
                 "pclmulqdq\t$" STR(IMM) ",(%2),%%xmm6\n\t"                \
                 "vmovdqu\t%%ymm6,(%0)"                                     \
                 :                                                            \
                 : "r"(out), "r"(a), "r"(b), "r"(ones)                     \
                 : "xmm6", "memory");                                       \
  }

DEFINE_REGISTER_CASE(Register00, 0x00)
DEFINE_REGISTER_CASE(Register01, 0x01)
DEFINE_REGISTER_CASE(Register10, 0x10)
DEFINE_REGISTER_CASE(Register11, 0x11)
DEFINE_MEMORY_CASE(Memory00, 0x00)
DEFINE_MEMORY_CASE(Memory01, 0x01)
DEFINE_MEMORY_CASE(Memory10, 0x10)
DEFINE_MEMORY_CASE(Memory11, 0x11)
DEFINE_LEGACY_CASE(Legacy00, 0x00)
DEFINE_LEGACY_CASE(Legacy01, 0x01)
DEFINE_LEGACY_CASE(Legacy10, 0x10)
DEFINE_LEGACY_CASE(Legacy11, 0x11)

static int TestCase(PclmulFn fn, unsigned imm, int vex) {
  uint8_t got[32];
  struct Product want;
  const uint64_t a[2] = {0x0123456789abcdef, 0xfedcba9876543210};
  const uint64_t b[2] = {0x1111222233334444, 0xaaaabbbbccccdddd};
  const uint8_t ones[32] = {
      0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
      0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
      0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
      0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
  };
  const uint8_t zero[16] = {0};
  fn(got, a, b, ones);
  want = CarrylessMultiply(a[imm & 1], b[(imm >> 4) & 1]);
  return !memcmp(got, &want, sizeof(want)) &&
         !memcmp(got + 16, vex ? zero : ones, sizeof(zero));
}

int main(void) {
  static const PclmulFn kRegisterCases[4] = {
      Register00, Register01, Register10, Register11};
  static const PclmulFn kMemoryCases[4] = {
      Memory00, Memory01, Memory10, Memory11};
  static const PclmulFn kLegacyCases[4] = {
      Legacy00, Legacy01, Legacy10, Legacy11};
  static const unsigned kImmediates[4] = {0x00, 0x01, 0x10, 0x11};
  unsigned i;
  if (!IsBlink()) return 0;
  for (i = 0; i < 4; ++i) {
    if (!TestCase(kRegisterCases[i], kImmediates[i], 1)) return 1 + i;
    if (!TestCase(kMemoryCases[i], kImmediates[i], 1)) return 5 + i;
    if (!TestCase(kLegacyCases[i], kImmediates[i], 0)) return 9 + i;
  }
  if (!ExpectSigill(VexMissing66)) return 13;
  if (!ExpectSigill(VexL1)) return 14;
  return 0;
}
