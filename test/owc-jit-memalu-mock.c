#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "blink/endian.h"
#include "blink/machine.h"
#include "blink/owcjit.h"

static unsigned g_calls;
static u64 g_args[3];

static void Fallback(struct Machine *m, u64 a, u64 b, u64 c) {
  (void)m;
  ++g_calls;
  g_args[0] = a;
  g_args[1] = b;
  g_args[2] = c;
}

static size_t MakeDescriptor(u8 *p, bool layout, unsigned sig) {
  size_t off = 8;
  Write32(p + 0, OWC_JIT_MAGIC);
  Write16(p + 4, OWC_JIT_VERSION);
  Write16(p + 6, layout ? 2 : 1);
  if (layout) {
    p[off + 0] = kOwcJitSigLayout;
    p[off + 1] = 0;
    Write32(p + off + 2, 0);
    memset(p + off + 6, 0, OWC_JIT_LAYOUT_WORDS * 4);
    off += 6 + OWC_JIT_LAYOUT_WORDS * 4;
  }
  p[off + 0] = sig;
  p[off + 1] = kOwcJitKindAluMem;
  Write32(p + off + 2, (u32)(uintptr_t)Fallback);
  Write64(p + off + 6, 0x1111222233334444);
  if (sig >= kOwcJitSigM2) Write64(p + off + 14, 0x5555666677778888);
  if (sig >= kOwcJitSigM3) Write64(p + off + 22, 0x9999aaaabbbbcccc);
  return off + 6 + sig * 8;
}

int main(void) {
  u8 desc[128];
  size_t len;
  intptr_t fn;
  struct Machine m;
  memset(&m, 0, sizeof(m));
  if (!OwcJitMockRememberFunction((u32)(uintptr_t)Fallback,
                                  (void *)Fallback)) {
    return 1;
  }
  len = MakeDescriptor(desc, true, kOwcJitSigM3);
  if ((fn = owc_jit_compile(desc, len)) <= 0) return 2;
  ((void (*)(struct Machine *))fn)(&m);
  if (g_calls != 1 || g_args[0] != 0x1111222233334444 ||
      g_args[1] != 0x5555666677778888 ||
      g_args[2] != 0x9999aaaabbbbcccc) {
    return 3;
  }
  if (owc_jit_free(fn)) return 4;
  len = MakeDescriptor(desc, false, kOwcJitSigM3);
  if (owc_jit_compile(desc, len) != -EINVAL) return 5;
  len = MakeDescriptor(desc, true, kOwcJitSigM2);
  if (owc_jit_compile(desc, len) != -EINVAL) return 6;
  puts("owc-jit-memalu-mock: ok");
  return 0;
}
