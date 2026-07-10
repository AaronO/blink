/*-*- mode:c;indent-tabs-mode:nil;c-basic-offset:2;tab-width:8;coding:utf-8 -*-│
│ vi: set et ft=c ts=2 sts=2 sw=2 fenc=utf-8                               :vi │
╞══════════════════════════════════════════════════════════════════════════════╡
│ Copyright 2026 Justine Alexandra Roberts Tunney                              │
│                                                                              │
│ Permission to use, copy, modify, and/or distribute this software for any     │
│ purpose with or without fee is hereby granted, provided that the above       │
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

__attribute__((__noinline__)) static void VpinsrbL1(void) {
  asm volatile(".byte\t0xc4,0xe3,0x7d,0x20,0xc0,0x00"
               :
               :
               : "xmm0");
}

__attribute__((__noinline__)) static void VpextrwNonzeroVvvv(void) {
  asm volatile(".byte\t0xc4,0xe1,0x71,0xc5,0xc0,0x00"
               :
               :
               : "xmm0");
}

__attribute__((__noinline__)) static void Vextracti128L0(void) {
  asm volatile(".byte\t0xc4,0xe3,0x79,0x39,0xc8,0x00"
               :
               :
               : "xmm0", "xmm1");
}

__attribute__((__noinline__)) static void Vinserti128W1(void) {
  asm volatile(".byte\t0xc4,0xe3,0xf5,0x38,0xda,0x01"
               :
               :
               : "xmm1", "xmm2", "xmm3");
}

static int IsZero(const uint8_t *p, unsigned n) {
  unsigned i;
  for (i = 0; i < n; ++i) {
    if (p[i]) return 0;
  }
  return 1;
}

static int TestPinsr(void) {
  uint8_t got[32];
  uint8_t want[32];
  const uint8_t src[16] = {
      0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
      0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f,
  };
  const uint8_t fill[32] = {
      0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5,
      0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5,
      0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5,
      0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5,
  };
  const uint16_t word = 0xbeef;
  const uint64_t quad = 0x0123456789abcdef;
  const uint32_t byte = 0xdeadbe7a;
  const uint32_t dword = 0x76543210;

  asm volatile("vmovdqu\t(%2),%%ymm4\n\t"
               "movdqu\t(%1),%%xmm1\n\t"
               "movl\t%3,%%eax\n\t"
               "vpinsrb\t$5,%%eax,%%xmm1,%%xmm4\n\t"
               "vmovdqu\t%%ymm4,(%0)"
               :
               : "r"(got), "r"(src), "r"(fill), "r"(byte)
               : "rax", "xmm1", "xmm4", "memory");
  memcpy(want, src, 16);
  want[5] = byte & 0xff;
  if (memcmp(got, want, 16) || !IsZero(got + 16, 16)) return 0;

  asm volatile("vmovdqu\t(%2),%%ymm5\n\t"
               "movdqu\t(%1),%%xmm2\n\t"
               "vpinsrw\t$6,(%3),%%xmm2,%%xmm5\n\t"
               "vmovdqu\t%%ymm5,(%0)"
               :
               : "r"(got), "r"(src), "r"(fill), "r"(&word)
               : "xmm2", "xmm5", "memory");
  memcpy(want, src, 16);
  memcpy(want + 12, &word, sizeof(word));
  if (memcmp(got, want, 16) || !IsZero(got + 16, 16)) return 0;

  asm volatile("vmovdqu\t(%2),%%ymm6\n\t"
               "movdqu\t(%1),%%xmm3\n\t"
               "movl\t%3,%%eax\n\t"
               "vpinsrd\t$2,%%eax,%%xmm3,%%xmm6\n\t"
               "vmovdqu\t%%ymm6,(%0)"
               :
               : "r"(got), "r"(src), "r"(fill), "r"(dword)
               : "rax", "xmm3", "xmm6", "memory");
  memcpy(want, src, 16);
  memcpy(want + 8, &dword, sizeof(dword));
  if (memcmp(got, want, 16) || !IsZero(got + 16, 16)) return 0;

  asm volatile("vmovdqu\t(%2),%%ymm7\n\t"
               "movdqu\t(%1),%%xmm3\n\t"
               "vpinsrq\t$1,(%3),%%xmm3,%%xmm7\n\t"
               "vmovdqu\t%%ymm7,(%0)"
               :
               : "r"(got), "r"(src), "r"(fill), "r"(&quad)
               : "xmm3", "xmm7", "memory");
  memcpy(want, src, 16);
  memcpy(want + 8, &quad, sizeof(quad));
  return !memcmp(got, want, 16) && IsZero(got + 16, 16);
}

static int TestBlend(void) {
  unsigned i;
  uint16_t gotw[16], wantw[16];
  uint32_t gotd[8], wantd[8];
  uint64_t gotq[4], wantq[4];
  uint16_t a[16], b[16];
  uint32_t c[8], d[8];
  uint64_t e[4], f[4];
  const uint8_t fill[32] = {
      0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5,
      0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5,
      0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5,
      0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5,
  };
  for (i = 0; i < 16; ++i) {
    a[i] = 0x100 + i;
    b[i] = 0x200 + i;
  }
  asm volatile("vmovdqu\t(%1),%%ymm1\n\t"
               "vmovdqu\t(%2),%%ymm2\n\t"
               "vmovdqu\t(%3),%%ymm3\n\t"
               "vpblendw\t$0x81,%%ymm2,%%ymm1,%%ymm3\n\t"
               "vmovdqu\t%%ymm3,(%0)"
               :
               : "r"(gotw), "r"(a), "r"(b), "r"(fill)
               : "xmm1", "xmm2", "xmm3", "memory");
  for (i = 0; i < 16; ++i) wantw[i] = (i & 7) == 0 || (i & 7) == 7 ? b[i] : a[i];
  if (memcmp(gotw, wantw, sizeof(gotw))) return 0;

  asm volatile("movdqu\t(%1),%%xmm1\n\t"
               "movdqu\t(%2),%%xmm2\n\t"
               "vmovdqu\t(%3),%%ymm4\n\t"
               "vpblendw\t$0x55,%%xmm2,%%xmm1,%%xmm4\n\t"
               "vmovdqu\t%%ymm4,(%0)"
               :
               : "r"(gotw), "r"(a), "r"(b), "r"(fill)
               : "xmm1", "xmm2", "xmm4", "memory");
  for (i = 0; i < 8; ++i) wantw[i] = !(i & 1) ? b[i] : a[i];
  if (memcmp(gotw, wantw, 16) || !IsZero((uint8_t *)gotw + 16, 16)) return 0;

  asm volatile("vmovdqu\t(%1),%%ymm5\n\t"
               "movdqu\t(%2),%%xmm2\n\t"
               "pblendw\t$0x0f,%%xmm2,%%xmm5\n\t"
               "vmovdqu\t%%ymm5,(%0)"
               :
               : "r"(gotw), "r"(a), "r"(b)
               : "xmm2", "xmm5", "memory");
  for (i = 0; i < 16; ++i) wantw[i] = i < 4 ? b[i] : a[i];
  if (memcmp(gotw, wantw, sizeof(gotw))) return 0;

  for (i = 0; i < 8; ++i) {
    c[i] = 0x10000 + i;
    d[i] = 0x20000 + i;
  }
  asm volatile("vmovdqu\t(%1),%%ymm1\n\t"
               "vmovdqu\t(%2),%%ymm2\n\t"
               "vblendps\t$0x81,%%ymm2,%%ymm1,%%ymm3\n\t"
               "vmovdqu\t%%ymm3,(%0)"
               :
               : "r"(gotd), "r"(c), "r"(d)
               : "xmm1", "xmm2", "xmm3", "memory");
  for (i = 0; i < 8; ++i) wantd[i] = i == 0 || i == 7 ? d[i] : c[i];
  if (memcmp(gotd, wantd, sizeof(gotd))) return 0;

  for (i = 0; i < 4; ++i) {
    e[i] = 0x100000000ull + i;
    f[i] = 0x200000000ull + i;
  }
  asm volatile("vmovdqu\t(%1),%%ymm1\n\t"
               "vmovdqu\t(%2),%%ymm2\n\t"
               "vblendpd\t$0x09,%%ymm2,%%ymm1,%%ymm3\n\t"
               "vmovdqu\t%%ymm3,(%0)"
               :
               : "r"(gotq), "r"(e), "r"(f)
               : "xmm1", "xmm2", "xmm3", "memory");
  for (i = 0; i < 4; ++i) wantq[i] = i == 0 || i == 3 ? f[i] : e[i];
  return !memcmp(gotq, wantq, sizeof(gotq));
}

static int TestInsertExtract128(void) {
  uint64_t inserted[4];
  uint64_t extracted[4];
  const uint64_t a[4] = {0x10, 0x11, 0x12, 0x13};
  const uint64_t b[2] = {0x20, 0x21};
  const uint8_t fill[32] = {
      0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5,
      0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5,
      0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5,
      0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5,
  };
  asm volatile("vmovdqu\t(%2),%%ymm1\n\t"
               "movdqu\t(%3),%%xmm2\n\t"
               "vinserti128\t$1,%%xmm2,%%ymm1,%%ymm3\n\t"
               "vmovdqu\t%%ymm3,(%0)\n\t"
               "vmovdqu\t(%4),%%ymm4\n\t"
               "vextracti128\t$1,%%ymm3,%%xmm4\n\t"
               "vmovdqu\t%%ymm4,(%1)"
               :
               : "r"(inserted), "r"(extracted), "r"(a), "r"(b), "r"(fill)
               : "xmm1", "xmm2", "xmm3", "xmm4", "memory");
  return inserted[0] == a[0] && inserted[1] == a[1] &&
         inserted[2] == b[0] && inserted[3] == b[1] &&
         extracted[0] == b[0] && extracted[1] == b[1] &&
         extracted[2] == 0 && extracted[3] == 0;
}

static int TestBroadcastsdRegister(void) {
  unsigned i;
  uint64_t got[4];
  const uint64_t src[2] = {0x0123456789abcdef, 0xfedcba9876543210};
  asm volatile("movdqu\t(%1),%%xmm1\n\t"
               "vbroadcastsd\t%%xmm1,%%ymm2\n\t"
               "vmovdqu\t%%ymm2,(%0)"
               :
               : "r"(got), "r"(src)
               : "xmm1", "xmm2", "memory");
  for (i = 0; i < 4; ++i) {
    if (got[i] != src[0]) return 0;
  }
  return 1;
}

int main(void) {
  if (!IsBlink()) return 0;
  if (!TestPinsr()) return 1;
  if (!TestBlend()) return 2;
  if (!TestInsertExtract128()) return 3;
  if (!TestBroadcastsdRegister()) return 4;
  if (!ExpectSigill(VpinsrbL1)) return 5;
  if (!ExpectSigill(VpextrwNonzeroVvvv)) return 6;
  if (!ExpectSigill(Vextracti128L0)) return 7;
  if (!ExpectSigill(Vinserti128W1)) return 8;
  return 0;
}
