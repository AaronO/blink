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
#include <stdint.h>
#include <string.h>

#define FLAGS_CF 0x001
#define FLAGS_PF 0x004
#define FLAGS_AF 0x010
#define FLAGS_ZF 0x040
#define FLAGS_SF 0x080
#define FLAGS_OF 0x800
#define ARITH_FLAGS \
  (FLAGS_CF | FLAGS_PF | FLAGS_AF | FLAGS_ZF | FLAGS_SF | FLAGS_OF)

struct IndexResult {
  uint64_t index;
  uint64_t flags;
};

struct MaskResult {
  uint8_t mask[16];
  uint64_t flags;
};

struct WideMaskResult {
  uint8_t mask[32];
  uint64_t flags;
};

static int IsBlink(void) {
  uint32_t ax, bx, cx, dx;
  ax = 0x40000000;
  cx = 0;
  asm volatile("cpuid" : "+a"(ax), "=b"(bx), "+c"(cx), "=d"(dx));
  return bx == 0x756e6547 && cx == 0x42656e69 && dx == 0x6b6e696c;
}

static struct IndexResult ExplicitRangesIndex(const void *ranges,
                                              const void *text) {
  struct IndexResult result;
  result.index = UINT64_MAX;
  asm volatile("movdqu\t(%2),%%xmm1\n\t"
               "movdqu\t(%3),%%xmm2\n\t"
               "pcmpestri\t$0x04,%%xmm2,%%xmm1\n\t"
               "pushfq\n\t"
               "popq\t%1"
               : "+c"(result.index), "=r"(result.flags)
               : "r"(ranges), "r"(text), "a"(6), "d"(16)
               : "xmm1", "xmm2", "cc", "memory");
  return result;
}

static struct MaskResult ExplicitRangesMask(const void *ranges,
                                            const void *text) {
  struct MaskResult result;
  asm volatile("movdqu\t(%2),%%xmm1\n\t"
               "movdqu\t(%3),%%xmm2\n\t"
               "pcmpestrm\t$0x44,%%xmm2,%%xmm1\n\t"
               "movdqu\t%%xmm0,%0\n\t"
               "pushfq\n\t"
               "popq\t%1"
               : "=m"(result.mask), "=r"(result.flags)
               : "r"(ranges), "r"(text), "a"(6), "d"(16)
               : "xmm0", "xmm1", "xmm2", "cc", "memory");
  return result;
}

static struct IndexResult ImplicitEqualEachIndex(const void *a,
                                                 const void *b) {
  struct IndexResult result;
  result.index = UINT64_MAX;
  asm volatile("movdqu\t(%2),%%xmm1\n\t"
               "movdqu\t(%3),%%xmm2\n\t"
               "pcmpistri\t$0x18,%%xmm2,%%xmm1\n\t"
               "pushfq\n\t"
               "popq\t%1"
               : "+c"(result.index), "=r"(result.flags)
               : "r"(a), "r"(b)
               : "xmm1", "xmm2", "cc", "memory");
  return result;
}

static struct MaskResult ImplicitEqualEachMask(const void *a, const void *b) {
  struct MaskResult result;
  asm volatile("movdqu\t(%2),%%xmm1\n\t"
               "movdqu\t(%3),%%xmm2\n\t"
               "pcmpistrm\t$0x18,%%xmm2,%%xmm1\n\t"
               "movdqu\t%%xmm0,%0\n\t"
               "pushfq\n\t"
               "popq\t%1"
               : "=m"(result.mask), "=r"(result.flags)
               : "r"(a), "r"(b)
               : "xmm0", "xmm1", "xmm2", "cc", "memory");
  return result;
}

static struct IndexResult ImplicitWordIndex(const void *a, const void *b) {
  struct IndexResult result;
  result.index = UINT64_MAX;
  asm volatile("movdqu\t(%2),%%xmm1\n\t"
               "movdqu\t(%3),%%xmm2\n\t"
               "pcmpistri\t$0x01,%%xmm2,%%xmm1\n\t"
               "pushfq\n\t"
               "popq\t%1"
               : "+c"(result.index), "=r"(result.flags)
               : "r"(a), "r"(b)
               : "xmm1", "xmm2", "cc", "memory");
  return result;
}

static struct IndexResult ImplicitIndex(const void *a, const void *b,
                                        int control) {
  struct IndexResult result;
  result.index = UINT64_MAX;
  switch (control) {
    case 0x0c:
      asm volatile("movdqu\t(%2),%%xmm1\n\t"
                   "movdqu\t(%3),%%xmm2\n\t"
                   "pcmpistri\t$0x0c,%%xmm2,%%xmm1\n\t"
                   "pushfq\n\t"
                   "popq\t%1"
                   : "+c"(result.index), "=r"(result.flags)
                   : "r"(a), "r"(b)
                   : "xmm1", "xmm2", "cc", "memory");
      break;
    case 0x70:
      asm volatile("movdqu\t(%2),%%xmm1\n\t"
                   "movdqu\t(%3),%%xmm2\n\t"
                   "pcmpistri\t$0x70,%%xmm2,%%xmm1\n\t"
                   "pushfq\n\t"
                   "popq\t%1"
                   : "+c"(result.index), "=r"(result.flags)
                   : "r"(a), "r"(b)
                   : "xmm1", "xmm2", "cc", "memory");
      break;
  }
  return result;
}

static struct WideMaskResult VexImplicitMaskedNegative(const void *a,
                                                       const void *b) {
  struct WideMaskResult result;
  const uint8_t ones[32] = {
      0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
      0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
      0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
      0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
  };
  asm volatile("vmovdqu\t%2,%%ymm0\n\t"
               "movdqu\t(%3),%%xmm1\n\t"
               "movdqu\t(%4),%%xmm2\n\t"
               "vpcmpistrm\t$0x70,%%xmm2,%%xmm1\n\t"
               "vmovdqu\t%%ymm0,%0\n\t"
               "pushfq\n\t"
               "popq\t%1"
               : "=m"(result.mask), "=r"(result.flags)
               : "m"(ones), "r"(a), "r"(b)
               : "xmm0", "xmm1", "xmm2", "cc", "memory");
  return result;
}

static int TestExplicitRanges(void) {
  unsigned i;
  struct IndexResult index;
  struct MaskResult mask;
  const uint8_t ranges[16] = {'0', '9', 'A', 'Z', 'a', 'z'};
  const uint8_t text[16] = {'-', '-', '-', 'Q', '7', '_', 'a', 'z',
                            '!', '!', '!', '!', '!', '!', '!', '!'};
  index = ExplicitRangesIndex(ranges, text);
  mask = ExplicitRangesMask(ranges, text);
  if (index.index != 3 || (index.flags & ARITH_FLAGS) !=
                              (FLAGS_CF | FLAGS_SF)) {
    return 0;
  }
  if ((mask.flags & ARITH_FLAGS) != (FLAGS_CF | FLAGS_SF)) return 0;
  for (i = 0; i < 16; ++i) {
    uint8_t want = i == 3 || i == 4 || i == 6 || i == 7 ? 0xff : 0;
    if (mask.mask[i] != want) return 0;
  }
  return 1;
}

static int TestImplicitEqualEach(void) {
  struct IndexResult index;
  struct MaskResult mask;
  const uint8_t a[16] = {'a', 'b', 'c', 'd', 'e', 'f'};
  const uint8_t b[16] = {'a', 'b', 'c', 'x', 'e', 'f'};
  index = ImplicitEqualEachIndex(a, b);
  mask = ImplicitEqualEachMask(a, b);
  return index.index == 3 &&
         (index.flags & ARITH_FLAGS) == (FLAGS_CF | FLAGS_ZF | FLAGS_SF) &&
         (mask.flags & ARITH_FLAGS) == (FLAGS_CF | FLAGS_ZF | FLAGS_SF) &&
         mask.mask[0] == 8 && mask.mask[1] == 0 &&
         !memcmp(mask.mask + 2, (uint8_t[14]){0}, 14);
}

static int TestImplicitWords(void) {
  struct IndexResult index;
  const uint16_t a[8] = {1000, 2000};
  const uint16_t b[8] = {5, 2000};
  index = ImplicitWordIndex(a, b);
  return index.index == 1 &&
         (index.flags & ARITH_FLAGS) == (FLAGS_CF | FLAGS_ZF | FLAGS_SF);
}

static int TestOrderedAndMaskedNegative(void) {
  unsigned i;
  struct IndexResult ordered, negative;
  struct WideMaskResult mask;
  const uint8_t pattern[16] = {'a', 'b', 'a'};
  const uint8_t haystack[16] = {'x', 'x', 'a', 'b', 'a', 'y'};
  const uint8_t set[16] = {'a', 'e'};
  const uint8_t text[16] = {'a', 'b', 'e', 'c'};
  ordered = ImplicitIndex(pattern, haystack, 0x0c);
  negative = ImplicitIndex(set, text, 0x70);
  mask = VexImplicitMaskedNegative(set, text);
  if (ordered.index != 2 ||
      (ordered.flags & ARITH_FLAGS) != (FLAGS_CF | FLAGS_ZF | FLAGS_SF)) {
    return 0;
  }
  if (negative.index != 3 ||
      (negative.flags & ARITH_FLAGS) != (FLAGS_CF | FLAGS_ZF | FLAGS_SF) ||
      (mask.flags & ARITH_FLAGS) != (FLAGS_CF | FLAGS_ZF | FLAGS_SF)) {
    return 0;
  }
  for (i = 0; i < 32; ++i) {
    uint8_t want = i == 1 || i == 3 ? 0xff : 0;
    if (mask.mask[i] != want) return 0;
  }
  return 1;
}

int main(int argc, char *argv[]) {
  if (!IsBlink()) return 0;
  if (!TestExplicitRanges()) return 1;
  if (!TestImplicitEqualEach()) return 2;
  if (!TestImplicitWords()) return 3;
  if (!TestOrderedAndMaskedNegative()) return 4;
  return 0;
}
