/*-*- mode:c;indent-tabs-mode:nil;c-basic-offset:2;tab-width:8;coding:utf-8 -*-*/
#include "blink/owcjit.h"

#if defined(OWC_JIT) && defined(OWC_JIT_MOCK)

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "blink/assert.h"
#include "blink/endian.h"
#include "blink/log.h"
#include "blink/machine.h"
#include "blink/stats.h"

#define OWC_JIT_MOCK_SLOTS 1024
#define OWC_JIT_MOCK_FUNCS 4096

struct OwcJitMockRecord {
  u8 sig;
  u8 kind;
  void *fn;
  u64 args[3];
};

struct OwcJitMockBlock {
  unsigned slot;
  unsigned nrecords;
  struct OwcJitMockRecord records[];
};

struct OwcJitMockFunction {
  bool used;
  u32 key;
  void *fn;
};

static struct OwcJitMockBlock *g_owc_jit_mock_blocks[OWC_JIT_MOCK_SLOTS];
static struct OwcJitMockFunction g_owc_jit_mock_funcs[OWC_JIT_MOCK_FUNCS];

static void OwcJitMockRunSlot(unsigned, struct Machine *);

#define OWC_SLOT_LIST(_) \
  _(0)                   \
  _(1)                   \
  _(2)                   \
  _(3)                   \
  _(4)                   \
  _(5)                   \
  _(6)                   \
  _(7)                   \
  _(8)                   \
  _(9)                   \
  _(10)                  \
  _(11)                  \
  _(12)                  \
  _(13)                  \
  _(14)                  \
  _(15)                  \
  _(16)                  \
  _(17)                  \
  _(18)                  \
  _(19)                  \
  _(20)                  \
  _(21)                  \
  _(22)                  \
  _(23)                  \
  _(24)                  \
  _(25)                  \
  _(26)                  \
  _(27)                  \
  _(28)                  \
  _(29)                  \
  _(30)                  \
  _(31)                  \
  _(32)                  \
  _(33)                  \
  _(34)                  \
  _(35)                  \
  _(36)                  \
  _(37)                  \
  _(38)                  \
  _(39)                  \
  _(40)                  \
  _(41)                  \
  _(42)                  \
  _(43)                  \
  _(44)                  \
  _(45)                  \
  _(46)                  \
  _(47)                  \
  _(48)                  \
  _(49)                  \
  _(50)                  \
  _(51)                  \
  _(52)                  \
  _(53)                  \
  _(54)                  \
  _(55)                  \
  _(56)                  \
  _(57)                  \
  _(58)                  \
  _(59)                  \
  _(60)                  \
  _(61)                  \
  _(62)                  \
  _(63)                  \
  _(64)                  \
  _(65)                  \
  _(66)                  \
  _(67)                  \
  _(68)                  \
  _(69)                  \
  _(70)                  \
  _(71)                  \
  _(72)                  \
  _(73)                  \
  _(74)                  \
  _(75)                  \
  _(76)                  \
  _(77)                  \
  _(78)                  \
  _(79)                  \
  _(80)                  \
  _(81)                  \
  _(82)                  \
  _(83)                  \
  _(84)                  \
  _(85)                  \
  _(86)                  \
  _(87)                  \
  _(88)                  \
  _(89)                  \
  _(90)                  \
  _(91)                  \
  _(92)                  \
  _(93)                  \
  _(94)                  \
  _(95)                  \
  _(96)                  \
  _(97)                  \
  _(98)                  \
  _(99)                  \
  _(100)                 \
  _(101)                 \
  _(102)                 \
  _(103)                 \
  _(104)                 \
  _(105)                 \
  _(106)                 \
  _(107)                 \
  _(108)                 \
  _(109)                 \
  _(110)                 \
  _(111)                 \
  _(112)                 \
  _(113)                 \
  _(114)                 \
  _(115)                 \
  _(116)                 \
  _(117)                 \
  _(118)                 \
  _(119)                 \
  _(120)                 \
  _(121)                 \
  _(122)                 \
  _(123)                 \
  _(124)                 \
  _(125)                 \
  _(126)                 \
  _(127)

#undef OWC_SLOT_LIST

#define OWC_SLOT10(prefix, base, _) \
  _(prefix##0, (base)*10 + 0)       \
  _(prefix##1, (base)*10 + 1)       \
  _(prefix##2, (base)*10 + 2)       \
  _(prefix##3, (base)*10 + 3)       \
  _(prefix##4, (base)*10 + 4)       \
  _(prefix##5, (base)*10 + 5)       \
  _(prefix##6, (base)*10 + 6)       \
  _(prefix##7, (base)*10 + 7)       \
  _(prefix##8, (base)*10 + 8)       \
  _(prefix##9, (base)*10 + 9)

#define OWC_SLOT4(prefix, base, _) \
  _(prefix##0, (base)*10 + 0)      \
  _(prefix##1, (base)*10 + 1)      \
  _(prefix##2, (base)*10 + 2)      \
  _(prefix##3, (base)*10 + 3)

#define OWC_SLOT_LIST(_)   \
  OWC_SLOT10(0, 0, _)      \
  OWC_SLOT10(1, 1, _)      \
  OWC_SLOT10(2, 2, _)      \
  OWC_SLOT10(3, 3, _)      \
  OWC_SLOT10(4, 4, _)      \
  OWC_SLOT10(5, 5, _)      \
  OWC_SLOT10(6, 6, _)      \
  OWC_SLOT10(7, 7, _)      \
  OWC_SLOT10(8, 8, _)      \
  OWC_SLOT10(9, 9, _)      \
  OWC_SLOT10(10, 10, _)    \
  OWC_SLOT10(11, 11, _)    \
  OWC_SLOT10(12, 12, _)    \
  OWC_SLOT10(13, 13, _)    \
  OWC_SLOT10(14, 14, _)    \
  OWC_SLOT10(15, 15, _)    \
  OWC_SLOT10(16, 16, _)    \
  OWC_SLOT10(17, 17, _)    \
  OWC_SLOT10(18, 18, _)    \
  OWC_SLOT10(19, 19, _)    \
  OWC_SLOT10(20, 20, _)    \
  OWC_SLOT10(21, 21, _)    \
  OWC_SLOT10(22, 22, _)    \
  OWC_SLOT10(23, 23, _)    \
  OWC_SLOT10(24, 24, _)    \
  OWC_SLOT10(25, 25, _)    \
  OWC_SLOT10(26, 26, _)    \
  OWC_SLOT10(27, 27, _)    \
  OWC_SLOT10(28, 28, _)    \
  OWC_SLOT10(29, 29, _)    \
  OWC_SLOT10(30, 30, _)    \
  OWC_SLOT10(31, 31, _)    \
  OWC_SLOT10(32, 32, _)    \
  OWC_SLOT10(33, 33, _)    \
  OWC_SLOT10(34, 34, _)    \
  OWC_SLOT10(35, 35, _)    \
  OWC_SLOT10(36, 36, _)    \
  OWC_SLOT10(37, 37, _)    \
  OWC_SLOT10(38, 38, _)    \
  OWC_SLOT10(39, 39, _)    \
  OWC_SLOT10(40, 40, _)    \
  OWC_SLOT10(41, 41, _)    \
  OWC_SLOT10(42, 42, _)    \
  OWC_SLOT10(43, 43, _)    \
  OWC_SLOT10(44, 44, _)    \
  OWC_SLOT10(45, 45, _)    \
  OWC_SLOT10(46, 46, _)    \
  OWC_SLOT10(47, 47, _)    \
  OWC_SLOT10(48, 48, _)    \
  OWC_SLOT10(49, 49, _)    \
  OWC_SLOT10(50, 50, _)    \
  OWC_SLOT10(51, 51, _)    \
  OWC_SLOT10(52, 52, _)    \
  OWC_SLOT10(53, 53, _)    \
  OWC_SLOT10(54, 54, _)    \
  OWC_SLOT10(55, 55, _)    \
  OWC_SLOT10(56, 56, _)    \
  OWC_SLOT10(57, 57, _)    \
  OWC_SLOT10(58, 58, _)    \
  OWC_SLOT10(59, 59, _)    \
  OWC_SLOT10(60, 60, _)    \
  OWC_SLOT10(61, 61, _)    \
  OWC_SLOT10(62, 62, _)    \
  OWC_SLOT10(63, 63, _)    \
  OWC_SLOT10(64, 64, _)    \
  OWC_SLOT10(65, 65, _)    \
  OWC_SLOT10(66, 66, _)    \
  OWC_SLOT10(67, 67, _)    \
  OWC_SLOT10(68, 68, _)    \
  OWC_SLOT10(69, 69, _)    \
  OWC_SLOT10(70, 70, _)    \
  OWC_SLOT10(71, 71, _)    \
  OWC_SLOT10(72, 72, _)    \
  OWC_SLOT10(73, 73, _)    \
  OWC_SLOT10(74, 74, _)    \
  OWC_SLOT10(75, 75, _)    \
  OWC_SLOT10(76, 76, _)    \
  OWC_SLOT10(77, 77, _)    \
  OWC_SLOT10(78, 78, _)    \
  OWC_SLOT10(79, 79, _)    \
  OWC_SLOT10(80, 80, _)    \
  OWC_SLOT10(81, 81, _)    \
  OWC_SLOT10(82, 82, _)    \
  OWC_SLOT10(83, 83, _)    \
  OWC_SLOT10(84, 84, _)    \
  OWC_SLOT10(85, 85, _)    \
  OWC_SLOT10(86, 86, _)    \
  OWC_SLOT10(87, 87, _)    \
  OWC_SLOT10(88, 88, _)    \
  OWC_SLOT10(89, 89, _)    \
  OWC_SLOT10(90, 90, _)    \
  OWC_SLOT10(91, 91, _)    \
  OWC_SLOT10(92, 92, _)    \
  OWC_SLOT10(93, 93, _)    \
  OWC_SLOT10(94, 94, _)    \
  OWC_SLOT10(95, 95, _)    \
  OWC_SLOT10(96, 96, _)    \
  OWC_SLOT10(97, 97, _)    \
  OWC_SLOT10(98, 98, _)    \
  OWC_SLOT10(99, 99, _)    \
  OWC_SLOT10(100, 100, _)  \
  OWC_SLOT10(101, 101, _)  \
  OWC_SLOT4(102, 102, _)

#define DEFINE_SLOT(name, slot)                         \
  static void OwcJitMockSlot##name(struct Machine *m) { \
    OwcJitMockRunSlot(slot, m);                         \
  }
OWC_SLOT_LIST(DEFINE_SLOT)
#undef DEFINE_SLOT

#define SLOT_PTR(name, slot) OwcJitMockSlot##name,
static void (*const kOwcJitMockSlots[])(struct Machine *) = {
    OWC_SLOT_LIST(SLOT_PTR)};
#undef SLOT_PTR

bool OwcJitMockRememberFunction(u32 key, void *fn) {
  unsigned i;
  for (i = 0; i < OWC_JIT_MOCK_FUNCS; ++i) {
    if (!g_owc_jit_mock_funcs[i].used) {
      g_owc_jit_mock_funcs[i].used = true;
      g_owc_jit_mock_funcs[i].key = key;
      g_owc_jit_mock_funcs[i].fn = fn;
      return true;
    }
    if (g_owc_jit_mock_funcs[i].key == key) {
      if (g_owc_jit_mock_funcs[i].fn == fn) return true;
      LOGF("OWC_JIT_MOCK function key collision %#x", key);
      return false;
    }
  }
  return false;
}

static void *OwcJitMockLookupFunction(u32 key) {
  unsigned i;
  for (i = 0; i < OWC_JIT_MOCK_FUNCS; ++i) {
    if (g_owc_jit_mock_funcs[i].used && g_owc_jit_mock_funcs[i].key == key) {
      return g_owc_jit_mock_funcs[i].fn;
    }
  }
  return 0;
}

static size_t OwcJitMockRecordSize(unsigned sig) {
  if (sig <= kOwcJitSigM3) return 6 + sig * 8;
  if (sig == kOwcJitSigMovLoad) return 6 + 3 * 8;
  if (sig == kOwcJitSigLayout) return 6 + OWC_JIT_LAYOUT_WORDS * 4;
  return 0;
}

static int OwcJitMockDecode(struct OwcJitMockBlock **out, const u8 *p,
                            size_t len, unsigned slot) {
  u8 kind, sig;
  u32 key;
  void *fn;
  unsigned i, j, nargs, nrecords, version;
  bool has_layout = false;
  size_t off, need, size;
  struct OwcJitMockBlock *block;
  if (len < 8) return -EINVAL;
  if (Read32(p + 0) != OWC_JIT_MAGIC) return -EINVAL;
  version = Read16(p + 4);
  if (version != OWC_JIT_VERSION_LEGACY && version != OWC_JIT_VERSION) {
    return -EINVAL;
  }
  nrecords = Read16(p + 6);
  size = sizeof(*block) + nrecords * sizeof(block->records[0]);
  if (!(block = (struct OwcJitMockBlock *)calloc(1, size))) return -ENOMEM;
  block->slot = slot;
  block->nrecords = nrecords;
  off = 8;
  for (i = 0; i < nrecords; ++i) {
    if (off + 6 > len) goto Malformed;
    sig = p[off + 0];
    kind = p[off + 1];
    // The kind byte is a lowering hint. This mock deliberately behaves like
    // an old host for v0 records, while v1 structural records retain zero.
    if (sig > kOwcJitSigM3 && p[off + 1]) goto Malformed;
    if (!(need = OwcJitMockRecordSize(sig))) goto Malformed;
    if (sig > kOwcJitSigM3 && version != OWC_JIT_VERSION) goto Malformed;
    if (off + need > len) goto Malformed;
    key = Read32(p + off + 2);
    if (sig == kOwcJitSigLayout) {
      if (key) goto Malformed;
      block->records[i].sig = sig;
      has_layout = true;
      off += need;
      continue;
    }
    // Focused producer-contract check for kind 29. The mock still executes
    // its carried helper like an old host; it only verifies that the new
    // producer supplied the M3 fallback shape and preceding read layout.
    if (kind == kOwcJitKindAluMem &&
        (sig != kOwcJitSigM3 || !has_layout)) {
      goto Malformed;
    }
    if (!(fn = OwcJitMockLookupFunction(key))) goto Malformed;
    nargs = sig == kOwcJitSigMovLoad ? 3 : sig;
    block->records[i].sig =
        sig == kOwcJitSigMovLoad ? kOwcJitSigM3 : sig;
    block->records[i].kind = kind;
    block->records[i].fn = fn;
    for (j = 0; j < nargs; ++j) {
      block->records[i].args[j] = Read64(p + off + 6 + j * 8);
    }
    off += need;
  }
  if (off != len) goto Malformed;
  *out = block;
  return 0;
Malformed:
  free(block);
  return -EINVAL;
}

intptr_t owc_jit_compile(const void *desc, int len) {
  int rc;
  unsigned slot;
  struct OwcJitMockBlock *block;
  if (len < 0) return -EINVAL;
  for (slot = 0; slot < OWC_JIT_MOCK_SLOTS; ++slot) {
    if (!g_owc_jit_mock_blocks[slot]) break;
  }
  if (slot == OWC_JIT_MOCK_SLOTS) return -ENOMEM;
  block = 0;
  if ((rc = OwcJitMockDecode(&block, (const u8 *)desc, len, slot)) < 0) {
    return rc;
  }
  g_owc_jit_mock_blocks[slot] = block;
  STATISTIC(++owc_jit_mock_compiles);
  return (intptr_t)kOwcJitMockSlots[slot];
}

int owc_jit_free(uintptr_t fnptr) {
  unsigned slot;
  for (slot = 0; slot < OWC_JIT_MOCK_SLOTS; ++slot) {
    if ((uintptr_t)kOwcJitMockSlots[slot] == fnptr) {
      if (!g_owc_jit_mock_blocks[slot]) return -EINVAL;
      free(g_owc_jit_mock_blocks[slot]);
      g_owc_jit_mock_blocks[slot] = 0;
      STATISTIC(++owc_jit_mock_frees);
      return 0;
    }
  }
  return -EINVAL;
}

// The mock host runs every record's carried helper (a chain record's helper
// is a no-op), and never chains — chain-ready is advisory, so ignore it.
void owc_jit_chain_ready(u64 virt, uintptr_t fnptr) {
  (void)virt;
  (void)fnptr;
}

static void OwcJitMockRunSlot(unsigned slot, struct Machine *m) {
  unsigned i;
  struct OwcJitMockRecord *r;
  struct OwcJitMockBlock *block;
  unassert(slot < OWC_JIT_MOCK_SLOTS);
  unassert(block = g_owc_jit_mock_blocks[slot]);
  for (i = 0; i < block->nrecords; ++i) {
    r = block->records + i;
    switch (r->sig) {
      case kOwcJitSigM:
        ((void (*)(struct Machine *))r->fn)(m);
        break;
      case kOwcJitSigM1:
        ((void (*)(struct Machine *, u64))r->fn)(m, r->args[0]);
        break;
      case kOwcJitSigM2:
        ((void (*)(struct Machine *, u64, u64))r->fn)(m, r->args[0],
                                                      r->args[1]);
        break;
      case kOwcJitSigM3:
        ((void (*)(struct Machine *, u64, u64, u64))r->fn)(
            m, r->args[0], r->args[1], r->args[2]);
        break;
      case kOwcJitSigLayout:
        break;
      default:
        unassert(!"bad OWC_JIT_MOCK sig");
    }
  }
}

#endif /* OWC_JIT && OWC_JIT_MOCK */
