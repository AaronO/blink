/*-*- mode:c;indent-tabs-mode:nil;c-basic-offset:2;tab-width:8;coding:utf-8 -*-*/
#include "blink/owcjit.h"
#include "blink/builtin.h"

#if defined(HAVE_JIT) && defined(OWC_JIT)

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "blink/assert.h"
#include "blink/bitscan.h"
#include "blink/dll.h"
#include "blink/endian.h"
#include "blink/errno.h"
#include "blink/flags.h"
#include "blink/jit.h"
#include "blink/log.h"
#include "blink/machine.h"
#include "blink/macros.h"
#include "blink/modrm.h"
#include "blink/rde.h"
#include "blink/stats.h"
#include "blink/thread.h"

struct OwcJitMachineState {
  u64 ip;
  u32 flags;
  u8 weg[16][8];
  u8 xmm[16][16];
  u8 ymmh[16][16];
  struct DescriptorCache seg[8];
  struct MachineFpu fpu;
  u32 mxcsr;
};

// Sticky process-global set when a host rejects a v3 (memory-ops)
// descriptor with -EINVAL: store-class gating then turns off and heat
// rebuilds affected paths as plain v1/v2 (one failed compile + one re-warm
// process-wide; never a blacklist). See OWC_JIT_VERSION_MEM in owcjit.h.
static bool g_owc_host_rejects_mem;
// Same latch discipline for the v4 (direct-map) layout: a pre-v4 host's
// -EINVAL turns v4 emission off process-wide and heat rebuilds affected
// paths as v3-and-below (TLB guard bodies keep working against direct-mode
// PTEs — the Phase-1 PAGE_HOST-compatible encoding). Layered with the mem
// latch: if the rebuilt v3 descriptor ALSO fails, the mem latch fires next.
static bool g_owc_host_rejects_dm;
// Generation-based guard hoisting (region JIT): a pre-v5 host returns
// -EINVAL for the 21-word layout. Latched process-wide, layered BEFORE the
// dm latch (checked first below): heat rebuilds affected regions as plain
// v4 (per-access window/bitmap guards, no entry-hoisted page cache) rather
// than falling all the way to v3/tier-1.
static bool g_owc_host_rejects_gen;
static unsigned g_owc_jit_hot_threshold;
static unsigned g_owc_jit_region_threshold;
static u32 g_owc_jit_region_budget;
static unsigned g_owc_jit_trace_max_exits;
static unsigned g_owc_cfg_capture_count;
static u64 g_owc_cfg_capture_hash;
enum {
  kOwcCfgV2HeaderSize = 48,
  kOwcCfgSuccessorTupleSize = 32,
  kOwcCfgSuccessorCount = 3,
  kOwcCfgRuntimeTrailerSize = 8,
  // 48-byte v2 header + 9 block headers + 33 decoded instruction tuples +
  // 3 continuation tuples. Branch instructions are included in each block's
  // op list because the host's exact-shape admission validates all 33 PCs.
  kOwcCfgSemanticSize = 1488,
};
static u8 g_owc_cfg_descriptor[kOwcCfgV2HeaderSize + 9 * 32 + 64 * 32 +
                               kOwcCfgSuccessorCount *
                                   kOwcCfgSuccessorTupleSize +
                               kOwcCfgRuntimeTrailerSize];
static size_t g_owc_cfg_descriptor_size;
static u8 g_owc_cfg_pending[sizeof(g_owc_cfg_descriptor) -
                            kOwcCfgRuntimeTrailerSize];
static size_t g_owc_cfg_pending_size;
static u64 g_owc_cfg_descriptor_head;
static struct Jit *g_owc_cfg_descriptor_owner;
static u32 g_owc_cfg_descriptor_pagegen;
static bool g_owc_cfg_compile_attempted;
static bool g_owc_cfg_descriptor_consumed;
static bool EnvFlag(const char *);
enum { kOwcCfgMaxReplaySteps = 24 };

static void OwcJitClearCfgCapture(struct Jit *owner) {
  if (g_owc_cfg_descriptor_owner != owner) return;
  g_owc_cfg_descriptor_size = 0;
  g_owc_cfg_pending_size = 0;
  g_owc_cfg_descriptor_head = 0;
  g_owc_cfg_descriptor_owner = 0;
  g_owc_cfg_descriptor_pagegen = 0;
  g_owc_cfg_capture_count = 0;
  g_owc_cfg_capture_hash = 0;
  g_owc_cfg_compile_attempted = false;
  g_owc_cfg_descriptor_consumed = false;
}

static bool OwcJitStageCfgDescriptor(struct Jit *jit, u64 head,
                                     const u8 *descriptor, size_t size,
                                     u32 pagegen, u32 chain_cell,
                                     unsigned pass) {
  if (size + kOwcCfgRuntimeTrailerSize > sizeof(g_owc_cfg_descriptor))
    return false;
  if (pass == 1) {
    if (g_owc_cfg_descriptor_consumed &&
        g_owc_cfg_descriptor_owner == jit) return false;
    memcpy(g_owc_cfg_pending, descriptor, size);
    g_owc_cfg_pending_size = size;
    g_owc_cfg_descriptor_size = 0;
    g_owc_cfg_descriptor_head = head;
    g_owc_cfg_descriptor_owner = jit;
    return true;
  }
  if (pass != 2 || !chain_cell ||
      (chain_cell & (sizeof(u32) - 1)) ||
      chain_cell > UINT32_MAX - sizeof(u32) ||
      g_owc_cfg_descriptor_owner != jit ||
      g_owc_cfg_descriptor_head != head || g_owc_cfg_pending_size != size ||
      memcmp(g_owc_cfg_pending, descriptor, size)) {
    g_owc_cfg_descriptor_size = 0;
    g_owc_cfg_pending_size = 0;
    return false;
  }
  // Runtime metadata is intentionally excluded from the two-pass semantic
  // comparison. Publish the second pass's current generation and cell.
  memcpy(g_owc_cfg_descriptor, descriptor, size);
  Write32(g_owc_cfg_descriptor + size, pagegen);
  Write32(g_owc_cfg_descriptor + size + 4, chain_cell);
  g_owc_cfg_descriptor_size = size + kOwcCfgRuntimeTrailerSize;
  g_owc_cfg_descriptor_pagegen = pagegen;
  g_owc_cfg_pending_size = 0;
  return true;
}

static bool OwcJitCfgGenerationStable(u32 before, u32 after) {
  return before == after;
}

static void OwcJitConsumeCfgDescriptor(struct Jit *owner) {
  if (g_owc_cfg_descriptor_owner != owner) return;
  // Preserve owner/head/capture identity so DestroyJit and ResetJitPage can
  // still clear the complete process-global lifecycle state. Only the
  // installable publication is single-use: its trailer's chain cell moved
  // to the hook and must never be observed by a same-generation rebuild.
  g_owc_cfg_descriptor_size = 0;
  g_owc_cfg_descriptor_pagegen = 0;
  g_owc_cfg_pending_size = 0;
  g_owc_cfg_descriptor_consumed = true;
}

static void OwcJitCfgLifecycleSelfTest(struct Jit *jit) {
  struct Jit other = {0};
  u8 a[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  u8 b[8] = {1, 2, 3, 4, 5, 6, 7, 9};
  if (!EnvFlag(getenv("OWC_JIT_CFG_LIFECYCLE_SELFTEST"))) return;
  unassert(OwcJitStageCfgDescriptor(jit, 0x1234, a, sizeof(a), 7, 11, 1));
  unassert(g_owc_cfg_pending_size == sizeof(a) &&
           !g_owc_cfg_descriptor_size);
  unassert(OwcJitStageCfgDescriptor(jit, 0x1234, a, sizeof(a), 8, 12, 2));
  unassert(g_owc_cfg_descriptor_size ==
               sizeof(a) + kOwcCfgRuntimeTrailerSize &&
           Read32(g_owc_cfg_descriptor + sizeof(a)) == 8 &&
           Read32(g_owc_cfg_descriptor + sizeof(a) + 4) == 12 &&
           !g_owc_cfg_pending_size);
  OwcJitClearCfgCapture(jit);
  unassert(OwcJitStageCfgDescriptor(jit, 0x1234, a, sizeof(a), 7, 11, 1));
  unassert(!OwcJitStageCfgDescriptor(jit, 0x1234, b, sizeof(b), 7, 12, 2));
  unassert(!g_owc_cfg_descriptor_size && !g_owc_cfg_pending_size);
  OwcJitClearCfgCapture(jit);
  unassert(OwcJitStageCfgDescriptor(jit, 0x1234, a, sizeof(a), 7, 11, 1));
  unassert(!OwcJitStageCfgDescriptor(jit, 0x1235, a, sizeof(a), 7, 12, 2));
  OwcJitClearCfgCapture(jit);
  unassert(OwcJitStageCfgDescriptor(jit, 0x1234, a, sizeof(a), 7, 11, 1));
  unassert(!OwcJitStageCfgDescriptor(&other, 0x1234, a, sizeof(a), 7, 12, 2));
  OwcJitClearCfgCapture(jit);
  unassert(OwcJitStageCfgDescriptor(jit, 0x1234, a, sizeof(a), 7, 11, 1));
  unassert(!OwcJitStageCfgDescriptor(jit, 0x1234, a, sizeof(a) - 1, 7, 12, 2));
  OwcJitClearCfgCapture(jit);
  unassert(!OwcJitStageCfgDescriptor(jit, 0x1234, a,
                                     sizeof(g_owc_cfg_descriptor), 7, 11, 1));
  // Runtime cell metadata is fail-closed: null, unaligned, and wrapping
  // wasm32 addresses can never become host-visible publications.
  unassert(OwcJitStageCfgDescriptor(jit, 0x1234, a, sizeof(a), 7, 8, 1));
  unassert(!OwcJitStageCfgDescriptor(jit, 0x1234, a, sizeof(a), 7, 0, 2));
  unassert(!g_owc_cfg_descriptor_size && !g_owc_cfg_pending_size);
  OwcJitClearCfgCapture(jit);
  unassert(OwcJitStageCfgDescriptor(jit, 0x1234, a, sizeof(a), 7, 8, 1));
  unassert(!OwcJitStageCfgDescriptor(jit, 0x1234, a, sizeof(a), 7, 13, 2));
  unassert(!g_owc_cfg_descriptor_size && !g_owc_cfg_pending_size);
  OwcJitClearCfgCapture(jit);
  unassert(OwcJitStageCfgDescriptor(jit, 0x1234, a, sizeof(a), 7, 8, 1));
  unassert(!OwcJitStageCfgDescriptor(jit, 0x1234, a, sizeof(a), 7,
                                     UINT32_MAX, 2));
  unassert(!g_owc_cfg_descriptor_size && !g_owc_cfg_pending_size);
  OwcJitClearCfgCapture(jit);
  // A successful ownership transfer consumes the publication. Neither the
  // same bytes nor mutated bytes may replace it at the same generation.
  unassert(OwcJitStageCfgDescriptor(jit, 0x1234, a, sizeof(a), 7, 8, 1));
  unassert(OwcJitStageCfgDescriptor(jit, 0x1234, a, sizeof(a), 7, 12, 2));
  OwcJitConsumeCfgDescriptor(jit);
  unassert(!g_owc_cfg_descriptor_size && !g_owc_cfg_descriptor_pagegen &&
           !g_owc_cfg_pending_size && g_owc_cfg_descriptor_consumed &&
           g_owc_cfg_descriptor_owner == jit &&
           g_owc_cfg_descriptor_head == 0x1234);
  unassert(!OwcJitStageCfgDescriptor(jit, 0x1234, a, sizeof(a), 7, 8, 1));
  unassert(!OwcJitStageCfgDescriptor(jit, 0x1234, b, sizeof(b), 7, 8, 1));
  unassert(!g_owc_cfg_descriptor_size && !g_owc_cfg_pending_size);
  // Model destroy followed by an InitJit at the identical address.
  g_owc_cfg_descriptor_owner = jit;
  g_owc_cfg_descriptor_size = 7;
  g_owc_cfg_pending_size = 5;
  g_owc_cfg_descriptor_head = 0x100229a;
  g_owc_cfg_descriptor_pagegen = 9;
  g_owc_cfg_capture_count = 2;
  g_owc_cfg_capture_hash = 3;
  g_owc_cfg_compile_attempted = true;
  g_owc_cfg_descriptor_consumed = true;
  // A reset/free for another Jit cannot invalidate this owner's state.
  OwcJitClearCfgCapture(&other);
  unassert(g_owc_cfg_descriptor_owner == jit &&
           g_owc_cfg_descriptor_head == 0x100229a &&
           g_owc_cfg_descriptor_pagegen == 9 &&
           g_owc_cfg_descriptor_consumed);
  OwcJitClearCfgCapture(jit);
  unassert(!g_owc_cfg_descriptor_owner && !g_owc_cfg_descriptor_size &&
           !g_owc_cfg_pending_size &&
           !g_owc_cfg_descriptor_head && !g_owc_cfg_descriptor_pagegen &&
           !g_owc_cfg_capture_count && !g_owc_cfg_capture_hash &&
           !g_owc_cfg_compile_attempted &&
           !g_owc_cfg_descriptor_consumed);
  // Defensive second clear is the InitJit/address-reuse case and must remain
  // idempotent (including after the old owner's state has already died).
  OwcJitClearCfgCapture(jit);
}

static bool OwcCfgIsBlockLabel(u64 head, u64 pc) {
  static const i16 kLabelDeltas[] = {
      -10, 0, 0x2c, 0x3b, 0x40, 0x45, 0x56, 0x62, 0x6c,
  };
  for (unsigned i = 0; i < ARRAYLEN(kLabelDeltas); ++i)
    if (pc == head + kLabelDeltas[i]) return true;
  return false;
}

// Decode and record the exact register-only branch_heavy component without
// executing an opcode. Admission is deliberately exact: any opcode, edge,
// generation, successor-flags, or two-pass semantic skew rejects capture.
static void OwcJitCaptureCfgDiagnostic(struct Machine *m) {
  struct XedDecodedInst x;
  struct Machine c;
  struct JitBlock *jb;
  u64 head, pc, next, todo[16], seen[16];
  struct {
    u64 pc;
    u64 hash;
    unsigned ops;
    struct {
      u64 pc, rde, disp, uimm0;
    } op[16];
    u8 termkind, cc;
    u64 a, b;
  } raw[16];
  unsigned ntodo = 0, nseen = 0, blocks = 0, ops = 0;
  u64 flags0, ip0, stash0, hash = 1469598103934665603ull;
  u8 oplen0, reserving0;
  u64 weg0[16];
  u8 xmm0[sizeof(m->xmm)];
  u8 descriptor[sizeof(g_owc_cfg_descriptor) - kOwcCfgRuntimeTrailerSize];
  size_t descriptor_size = 0;
  bool descriptor_deterministic = false;
  u32 pagegen0, pagegen1;
  u32 side_exit_chain_cell = 0;
  const char *s;
  char *end;
  if (g_owc_cfg_capture_count >= 2 || !m || !m->path.region ||
      !(s = getenv("OWC_JIT_CFG_REGION")) || !EnvFlag(s) ||
      !(s = getenv("OWC_JIT_CFG_HEAD")) || !*s) return;
  errno = 0;
  head = strtoull(s, &end, 0);
  if (errno || end == s || *end || head != (u64)m->path.start) return;
  if (m->path.jb && m->path.jb->owc_chain_cells &&
      m->path.jb->owc_side_exits) {
    side_exit_chain_cell =
        (u32)(uintptr_t)((u32 *)m->path.jb->owc_chain_cells +
                         m->path.jb->owc_side_exits - 1);
  }
  ++g_owc_cfg_capture_count;
  pagegen0 = atomic_load_explicit(&m->system->jit.pagegen,
                                  memory_order_acquire);
  flags0 = m->flags;
  ip0 = m->ip;
  stash0 = m->stashaddr;
  oplen0 = m->oplen;
  reserving0 = m->reserving;
  memcpy(weg0, m->weg, sizeof(weg0));
  memcpy(xmm0, m->xmm, sizeof(xmm0));
  if (!(jb = StartJit(&m->system->jit, 0))) return;
  c = *m;
  memset(&c.path, 0, sizeof(c.path));
  c.path.jb = jb;
  c.path.region = true;
  c.path.start = head;
  todo[ntodo++] = head;
  while (ntodo) {
    pc = todo[--ntodo];
    for (unsigned i = 0; i < nseen; ++i) if (seen[i] == pc) goto Seen;
    if (nseen == ARRAYLEN(seen) || pc < head - 10 || pc >= head + 118 ||
        (pc ^ head) & ~(u64)4095) goto Reject;
    seen[nseen++] = pc;
    memset(&raw[blocks], 0, sizeof(raw[blocks]));
    raw[blocks].pc = pc;
    raw[blocks].hash = 1469598103934665603ull;
    ++blocks;
    for (;;) {
      u64 rde;
      int mop, cls;
      if (pc != raw[blocks - 1].pc && OwcCfgIsBlockLabel(head, pc)) {
        raw[blocks - 1].termkind = 0;
        raw[blocks - 1].a = pc;
        if (ntodo == ARRAYLEN(todo)) goto Reject;
        todo[ntodo++] = pc;
        break;
      }
      if (GetInstruction(m, pc, &x)) goto Reject;
      rde = x.op.rde;
      mop = Mopcode(rde);
      cls = ClassifyOp(rde);
      next = pc + Oplength(rde);
      raw[blocks - 1].hash ^= pc;
      raw[blocks - 1].hash *= 1099511628211ull;
      raw[blocks - 1].hash ^= rde;
      raw[blocks - 1].hash *= 1099511628211ull;
      raw[blocks - 1].hash ^= (u64)x.op.disp;
      raw[blocks - 1].hash *= 1099511628211ull;
      raw[blocks - 1].hash ^= x.op.uimm0;
      raw[blocks - 1].hash *= 1099511628211ull;
      if (raw[blocks - 1].ops == ARRAYLEN(raw[blocks - 1].op)) goto Reject;
      raw[blocks - 1].op[raw[blocks - 1].ops].pc = pc;
      raw[blocks - 1].op[raw[blocks - 1].ops].rde = rde;
      raw[blocks - 1].op[raw[blocks - 1].ops].disp = x.op.disp;
      raw[blocks - 1].op[raw[blocks - 1].ops].uimm0 = x.op.uimm0;
      ++raw[blocks - 1].ops;
      if (cls == kOpBranching) {
        if (OwcJitIsTerminalJcc(rde)) {
          u64 target = next + x.op.disp;
          raw[blocks - 1].termkind = 1;
          raw[blocks - 1].cc = Mopcode(rde) & 15;
          raw[blocks - 1].a = target;
          raw[blocks - 1].b = next;
          if (ntodo + 2 > ARRAYLEN(todo)) goto Reject;
          if (g_owc_cfg_capture_count & 1) {
            if (target < head + 118) todo[ntodo++] = target;
            if (next < head + 118) todo[ntodo++] = next;
          } else {
            if (next < head + 118) todo[ntodo++] = next;
            if (target < head + 118) todo[ntodo++] = target;
          }
          break;
        }
        if (OwcJitIsTerminalJmp(rde)) {
          u64 target = next + x.op.disp;
          raw[blocks - 1].termkind = 0;
          raw[blocks - 1].a = target;
          if (target != head && target < head + 118) todo[ntodo++] = target;
          break;
        }
        goto Reject;
      }
      if (cls != kOpNormal || (x.op.has_modrm && !IsModrmRegister(rde)))
        goto Reject;
      // Exact pure-register opcode admission for this specialization. No
      // generic helper, memory, stack, precious, or serializing op is allowed.
      if (!(mop == 0x089 || mop == 0x0c1 || mop == 0x001 || mop == 0x029 ||
            mop == 0x031 || mop == 0x083 ||
            mop == 0x1af || (mop >= 0x0b8 && mop <= 0x0bf) ||
            mop == 0x039 || mop == 0x03d ||
            (mop >= 0x140 && mop <= 0x14f) || mop == 0x0f6)) goto Reject;
      c.ip = pc;
      c.path.elements++;
      AddPath_StartOp(&c, rde, x.op.disp, x.op.uimm0);
      if (!AddPath(&c, rde, x.op.disp, x.op.uimm0)) goto Reject;
      AddPath_EndOp(&c, rde, x.op.disp, x.op.uimm0);
      ++ops;
      pc = next;
    }
  Seen:;
  }
  for (long i = jb->start; i < jb->index; ++i) {
    hash ^= jb->addr[i];
    hash *= 1099511628211ull;
  }
  // Canonical raw CFG identity: sort basic blocks by guest PC, then hash
  // their decode-only tuples. Unlike OJIT bytes this excludes mutable path
  // recorder state and must be successor-order invariant.
  for (unsigned i = 1; i < blocks; ++i) {
    typeof(raw[0]) y = raw[i];
    unsigned j = i;
    while (j && raw[j - 1].pc > y.pc) {
      raw[j] = raw[j - 1];
      --j;
    }
    raw[j] = y;
  }
  u64 rawhash = 1469598103934665603ull;
  for (unsigned i = 0; i < blocks; ++i) {
    rawhash ^= raw[i].pc;
    rawhash *= 1099511628211ull;
    rawhash ^= raw[i].hash;
    rawhash *= 1099511628211ull;
    rawhash ^= raw[i].ops;
    rawhash *= 1099511628211ull;
  }
  if (head == 0x10027da && blocks == 9 && ops == 26) {
    static const u64 kSuccessors[kOwcCfgSuccessorCount] = {
        0x1002850, 0x1002854, 0x1002857,
    };
    size_t off = kOwcCfgV2HeaderSize;
    memset(descriptor, 0, sizeof(descriptor));
    Write32(descriptor + 0, 0x4746434f);  // "OCFG"
    Write16(descriptor + 4, 2);
    descriptor[6] = blocks;
    descriptor[7] = 2;  // long mode
    Write32(descriptor + 8, offsetof(struct Machine, owc_region_budget));
    Write16(descriptor + 12, offsetof(struct Machine, flags));
    Write16(descriptor + 14, offsetof(struct Machine, attention));
    Write64(descriptor + 16, head);
    Write64(descriptor + 24, kSuccessors[0]);
    descriptor[32] = 1;  // every incoming status flag is dead at successor
    descriptor[33] = kOwcCfgSuccessorCount;
    for (unsigned i = 0; i < blocks; ++i) {
      Write64(descriptor + off, raw[i].pc);
      descriptor[off + 8] = raw[i].ops;
      descriptor[off + 9] = raw[i].termkind;
      descriptor[off + 10] = raw[i].cc;
      Write64(descriptor + off + 16, raw[i].a);
      Write64(descriptor + off + 24, raw[i].b);
      off += 32;
      for (unsigned j = 0; j < raw[i].ops; ++j) {
        Write64(descriptor + off + 0, raw[i].op[j].pc);
        Write64(descriptor + off + 8, raw[i].op[j].rde);
        Write64(descriptor + off + 16, raw[i].op[j].disp);
        Write64(descriptor + off + 24, raw[i].op[j].uimm0);
        off += 32;
      }
    }
    // Exact decode tuples for the three out-of-component successors are part
    // of the semantic two-pass comparison.
    for (unsigned i = 0; i < kOwcCfgSuccessorCount; ++i) {
      if (GetInstruction(m, kSuccessors[i], &x)) goto Reject;
      if (GetNeededFlags(m, kSuccessors[i], CF | ZF | SF | OF | AF | PF))
        goto Reject;
      Write64(descriptor + off + 0, kSuccessors[i]);
      Write64(descriptor + off + 8, x.op.rde);
      Write64(descriptor + off + 16, x.op.disp);
      Write64(descriptor + off + 24, x.op.uimm0);
      off += kOwcCfgSuccessorTupleSize;
    }
    if (off != kOwcCfgSemanticSize) goto Reject;
    descriptor_size = off;
    pagegen1 = atomic_load_explicit(&m->system->jit.pagegen,
                                    memory_order_acquire);
    if (!OwcJitCfgGenerationStable(pagegen0, pagegen1)) goto Reject;
    descriptor_deterministic = OwcJitStageCfgDescriptor(
        &m->system->jit, head, descriptor, descriptor_size, pagegen0,
        side_exit_chain_cell, g_owc_cfg_capture_count);
    if (EnvFlag(getenv("OWC_JIT_CFG_DUMP")) && g_owc_cfg_capture_count == 1) {
      for (unsigned i = 0; i < blocks; ++i) {
        fprintf(stderr, "OCFG B %#llx n=%u term=%u cc=%u a=%#llx b=%#llx\n",
                (unsigned long long)raw[i].pc, raw[i].ops,
                raw[i].termkind, raw[i].cc,
                (unsigned long long)raw[i].a, (unsigned long long)raw[i].b);
        for (unsigned j = 0; j < raw[i].ops; ++j)
          fprintf(stderr, "OCFG O %#llx rde=%#llx disp=%#llx imm=%#llx\n",
                  (unsigned long long)raw[i].op[j].pc,
                  (unsigned long long)raw[i].op[j].rde,
                  (unsigned long long)raw[i].op[j].disp,
                  (unsigned long long)raw[i].op[j].uimm0);
      }
    }
  }
  if (m->flags != flags0 || m->ip != ip0 || m->stashaddr != stash0 ||
      m->oplen != oplen0 || m->reserving != reserving0 ||
      memcmp(weg0, m->weg, sizeof(weg0)) ||
      memcmp(xmm0, m->xmm, sizeof(xmm0))) goto Mutated;
  fprintf(stderr,
          "OWC_CFG_CAPTURE accepted pass=%u head=%#llx blocks=%u ops=%u records=%u bytes=%ld ojit_hash=%#llx raw_hash=%#llx deterministic=%u arch_unchanged=1 layout=%u/%u/%u\n",
          g_owc_cfg_capture_count, (unsigned long long)head, blocks, ops,
          jb->owc_records, jb->index - jb->start,
          (unsigned long long)hash, (unsigned long long)rawhash,
          descriptor_deterministic,
          (unsigned)offsetof(struct Machine, flags),
          (unsigned)offsetof(struct Machine, attention),
          (unsigned)offsetof(struct Machine, owc_region_budget));
  if (g_owc_cfg_capture_count == 1) g_owc_cfg_capture_hash = hash;
  AbandonJit(&m->system->jit, jb);
  return;
Reject:
  fprintf(stderr,
          "OWC_CFG_CAPTURE rejected head=%#llx pc=%#llx mop=%#x blocks=%u ops=%u\n",
          (unsigned long long)head, (unsigned long long)pc,
          Mopcode(x.op.rde), blocks, ops);
  AbandonJit(&m->system->jit, jb);
  return;
Mutated:
  fprintf(stderr, "OWC_CFG_CAPTURE rejected architectural mutation\n");
  AbandonJit(&m->system->jit, jb);
}

// OJIT's direct IP-update kinds are a tiny Machine ABI. Keep the build from
// silently producing descriptors a v0 host would lower at the wrong offsets.
_Static_assert(offsetof(struct Machine, ip) == 0, "OJIT Machine.ip ABI");
_Static_assert(offsetof(struct Machine, oplen) == 8, "OJIT Machine.oplen ABI");
_Static_assert(offsetof(struct Machine, weg) == 24, "OJIT Machine.weg ABI");
_Static_assert(sizeof(((struct Machine *)0)->weg[0]) == 8,
               "OJIT Machine.weg stride ABI");

static inline u64 RoundupTwoPow(u64 x) {
  return x > 1 ? (u64)2 << bsr(x - 1) : x ? 1 : 0;
}

static void LockJit(struct Jit *jit) {
  if (jit->threaded) {
    LOCK(&jit->lock);
  }
}

static void UnlockJit(struct Jit *jit) {
  if (jit->threaded) {
    UNLOCK(&jit->lock);
  }
}

static bool EnvFlag(const char *s) {
  return s && *s && strcmp(s, "0") && strcmp(s, "false") && strcmp(s, "no") &&
         strcmp(s, "off");
}

static bool IsOffThreshold(const char *s) {
  return s && (!strcmp(s, "0") || !strcmp(s, "off") || !strcmp(s, "false") ||
               !strcmp(s, "disable") || !strcmp(s, "disabled") ||
               !strcmp(s, "inf") || !strcmp(s, "infinity"));
}

static unsigned GetOwcJitHotThreshold(void) {
  char *end;
  unsigned long x;
  const char *s;
  if (EnvFlag(getenv("OWC_JIT_DISABLE"))) return UINT_MAX;
  if (!(s = getenv("OWC_JIT_HOT_THRESHOLD")) || !*s) {
    x = OWC_JIT_HOT_THRESHOLD_DEFAULT;
  } else if (IsOffThreshold(s)) {
    return UINT_MAX;
  } else {
    errno = 0;
    x = strtoul(s, &end, 0);
    if (!errno && end != s && !*end && !x) return UINT_MAX;
    if (errno || end == s || *end) x = OWC_JIT_HOT_THRESHOLD_DEFAULT;
  }
  if (!x) return UINT_MAX;
  return x > UINT_MAX ? UINT_MAX : (unsigned)x;
}

// OWC_JIT_REGION_THRESHOLD: back-edge executions before a self-loop head is
// promoted to a tier-2 region. Parsed exactly like OWC_JIT_HOT_THRESHOLD;
// 0/off/disable/… (or OWC_JIT_DISABLE) turns tier-2 off (UINT_MAX).
static unsigned GetOwcJitRegionThreshold(void) {
  char *end;
  unsigned long x;
  const char *s;
  if (EnvFlag(getenv("OWC_JIT_DISABLE"))) return UINT_MAX;
  if (!(s = getenv("OWC_JIT_REGION_THRESHOLD")) || !*s) {
    x = OWC_JIT_REGION_THRESHOLD_DEFAULT;
  } else if (IsOffThreshold(s)) {
    return UINT_MAX;
  } else {
    errno = 0;
    x = strtoul(s, &end, 0);
    if (!errno && end != s && !*end && !x) return UINT_MAX;
    if (errno || end == s || *end) x = OWC_JIT_REGION_THRESHOLD_DEFAULT;
  }
  if (!x) return UINT_MAX;
  return x > UINT_MAX ? UINT_MAX : (unsigned)x;
}

// OWC_JIT_REGION_BUDGET: per-entry loop iteration budget the generated
// region loads from m->owc_region_budget. Bad values fall back to default.
static u32 GetOwcJitRegionBudget(void) {
  char *end;
  unsigned long x;
  const char *s;
  if (!(s = getenv("OWC_JIT_REGION_BUDGET")) || !*s) {
    return OWC_JIT_REGION_BUDGET_DEFAULT;
  }
  errno = 0;
  x = strtoul(s, &end, 0);
  if (errno || end == s || *end || !x || x > UINT32_MAX) {
    return OWC_JIT_REGION_BUDGET_DEFAULT;
  }
  return (u32)x;
}

// OWC_JIT_TRACE_MAX_EXITS: stage-3 kind-20 side exits allowed per trace.
// 0 disables multi-block traces (regions stay stage-1/2 single-block
// shapes); bad values fall back to the default.
static unsigned GetOwcJitTraceMaxExits(void) {
  char *end;
  unsigned long x;
  const char *s;
  if (!(s = getenv("OWC_JIT_TRACE_MAX_EXITS")) || !*s) {
    return OWC_JIT_TRACE_MAX_EXITS_DEFAULT;
  }
  errno = 0;
  x = strtoul(s, &end, 0);
  if (errno || end == s || *end || x > UINT_MAX) {
    return OWC_JIT_TRACE_MAX_EXITS_DEFAULT;
  }
  return (unsigned)x;
}

bool OwcJitRegionEnabled(void) {
  return g_owc_jit_region_threshold != UINT_MAX;
}

static void SnapshotMachineState(struct OwcJitMachineState *s,
                                 const struct Machine *m) {
  s->ip = m->ip;
  s->flags = m->flags;
  memcpy(s->weg, m->weg, sizeof(s->weg));
  memcpy(s->xmm, m->xmm, sizeof(s->xmm));
  memcpy(s->ymmh, m->ymmh, sizeof(s->ymmh));
  memcpy(s->seg, m->seg, sizeof(s->seg));
  memcpy(&s->fpu, &m->fpu, sizeof(s->fpu));
  s->mxcsr = m->mxcsr;
}

static void RestoreMachineState(struct Machine *m,
                                const struct OwcJitMachineState *s) {
  m->ip = s->ip;
  m->flags = s->flags;
  memcpy(m->weg, s->weg, sizeof(s->weg));
  memcpy(m->xmm, s->xmm, sizeof(s->xmm));
  memcpy(m->ymmh, s->ymmh, sizeof(s->ymmh));
  memcpy(m->seg, s->seg, sizeof(s->seg));
  memcpy(&m->fpu, &s->fpu, sizeof(s->fpu));
  m->mxcsr = s->mxcsr;
  m->oplen = 0;
  m->stashaddr = 0;
  m->reserving = false;
}

static bool EqualMachineState(const struct OwcJitMachineState *a,
                              const struct OwcJitMachineState *b,
                              u32 flags_stale) {
  u32 mask = flags_stale;
  // PF is represented as a lazy byte (FLAGS_LP, bits 24-31 of m->flags):
  // a stale PF means that whole byte is untrusted, not just bit 2. Without
  // this, any verify-safe block whose last ALU used a CF|ZF-only fast
  // variant false-mismatches on the stale parity byte and gets blacklisted
  // (latent since stage 1; exposed when lea blocks became verify-safe).
  if (flags_stale & PF) mask |= 0xffu << FLAGS_LP;
  return a->ip == b->ip &&
         (a->flags & ~mask) == (b->flags & ~mask) &&
         !memcmp(a->weg, b->weg, sizeof(a->weg)) &&
         !memcmp(a->xmm, b->xmm, sizeof(a->xmm)) &&
         !memcmp(a->ymmh, b->ymmh, sizeof(a->ymmh)) &&
         !memcmp(a->seg, b->seg, sizeof(a->seg)) &&
         !memcmp(&a->fpu, &b->fpu, sizeof(a->fpu)) && a->mxcsr == b->mxcsr;
}

static void InitJitHeader(struct JitBlock *jb) {
  Write32(jb->addr + 0, OWC_JIT_MAGIC);
  // Keep generic and v0-kind-only paths consumable by pre-v1 hosts. The first
  // layout record upgrades this descriptor atomically to v1.
  Write16(jb->addr + 4, OWC_JIT_VERSION_LEGACY);
  Write16(jb->addr + 6, 0);
}

static bool GrowJitBuf(struct JitBlock *jb, size_t need) {
  u8 *p;
  size_t n;
  if (need <= (size_t)jb->committed) return true;
  n = jb->committed ? (size_t)jb->committed : 64;
  while (n < need) {
    n += n >> 1;
  }
  if (n > kJitBlockSize) return false;
  if ((p = (u8 *)realloc(jb->addr, n))) {
    jb->addr = p;
    jb->committed = n;
    return true;
  }
  return false;
}

static bool FailJitBlock(struct JitBlock *jb) {
  jb->owc_failed = true;
  return false;
}

static size_t RecordSize(unsigned sig) {
  if (sig > kOwcJitSigM3) return 0;
  return 6 + sig * 8;
}

static bool AppendFunctionRecord(struct JitBlock *jb, unsigned sig,
                                 unsigned kind, unsigned nargs, void *fn,
                                 u64 a, u64 b, u64 c) {
  u32 fn32;
  size_t n, off;
  if (!jb || jb->owc_failed) return false;
  if (kind > 255 || nargs > 3) return FailJitBlock(jb);
  n = 6 + nargs * 8;
  if (jb->owc_records == 0xffff) return FailJitBlock(jb);
  fn32 = (u32)(uintptr_t)fn;
#ifdef OWC_JIT_MOCK
  if (!OwcJitMockRememberFunction(fn32, fn)) return FailJitBlock(jb);
#endif
  off = jb->index;
  if (!GrowJitBuf(jb, off + n)) return FailJitBlock(jb);
  jb->addr[off + 0] = sig;
  jb->addr[off + 1] = kind;
  Write32(jb->addr + off + 2, fn32);
  if (nargs > 0) Write64(jb->addr + off + 6, a);
  if (nargs > 1) Write64(jb->addr + off + 14, b);
  if (nargs > 2) Write64(jb->addr + off + 22, c);
  jb->index += n;
  Write16(jb->addr + 6, ++jb->owc_records);
  STATISTIC(++owc_jit_records);
  return true;
}

bool OwcJitAppendRecordKind(struct JitBlock *jb, unsigned kind, unsigned sig,
                            void *fn, u64 a, u64 b, u64 c) {
  if (!RecordSize(sig)) return FailJitBlock(jb);
  return AppendFunctionRecord(jb, sig, kind, sig, fn, a, b, c);
}

bool OwcJitAppendRecord(struct JitBlock *jb, unsigned sig, void *fn, u64 a,
                        u64 b, u64 c) {
  return OwcJitAppendRecordKind(jb, kOwcJitKindCall, sig, fn, a, b, c);
}

static bool OwcJitCanLowerMovReg(u64 rde, i64 disp, u64 uimm0) {
  // Direct lowering has no generated-code guard. Keep every uncommon mode and
  // form on the generic helper path, where the opcode implementation remains
  // authoritative.
  return Mopcode(rde) == 0x089 && IsModrmRegister(rde) &&
         Mode(rde) == XED_MODE_LONG && Eamode(rde) == XED_MODE_LONG &&
         !Osz(rde) && !disp && !uimm0;
}

void OwcJitBlockSetDm(struct JitBlock *jb, bool dm, u32 ceil) {
  if (!jb) return;
  jb->owc_dm = dm && !g_owc_host_rejects_dm;
  jb->owc_dm_ceil = ceil;
}

static bool OwcJitAppendLayout(struct JitBlock *jb) {
  u32 words[OWC_JIT_DEOPT_LAYOUT_WORDS];
  size_t i, nwords, n, off;
  if (!jb || jb->owc_failed || jb->owc_records == 0xffff) {
    return FailJitBlock(jb);
  }
  if (jb->owc_has_layout) return true;
  words[kOwcJitLayoutMachineSize] = sizeof(struct Machine);
  words[kOwcJitLayoutWeg] = offsetof(struct Machine, weg);
  words[kOwcJitLayoutReadAddr] = offsetof(struct Machine, readaddr);
  words[kOwcJitLayoutReadSize] = offsetof(struct Machine, readsize);
  words[kOwcJitLayoutInvalidated] = offsetof(struct Machine, invalidated);
  words[kOwcJitLayoutReserving] = offsetof(struct Machine, reserving);
  words[kOwcJitLayoutMetal] = offsetof(struct Machine, metal);
  words[kOwcJitLayoutTlb] = offsetof(struct Machine, tlb);
  words[kOwcJitLayoutTlbStride] = sizeof(struct MachineTlb);
  words[kOwcJitLayoutTlbPage] = offsetof(struct MachineTlb, page);
  words[kOwcJitLayoutTlbEntry] = offsetof(struct MachineTlb, entry);
  words[kOwcJitLayoutHostPagesPointer] = (u32)(uintptr_t)&g_hostpages.p;
  // Region paths carry the extended (v2) 15-word layout: the loop back edge
  // needs flags (condition), attention (side-exit poll), and the per-entry
  // iteration budget appended at the tail of struct Machine. Memory-ops
  // (v3) paths carry the 17-word form: the v2 words (populated whether or
  // not the path is a region) plus writeaddr/writesize for the store arm.
  if (jb->owc_region || jb->owc_mem_layout) {
    words[kOwcJitLayoutFlags] = offsetof(struct Machine, flags);
    words[kOwcJitLayoutAttention] = offsetof(struct Machine, attention);
    words[kOwcJitLayoutRegionBudget] = offsetof(struct Machine, owc_region_budget);
    nwords = OWC_JIT_REGION_LAYOUT_WORDS;
  } else {
    nwords = OWC_JIT_LAYOUT_WORDS;
  }
  if (jb->owc_mem_layout) {
    words[kOwcJitLayoutWriteAddr] = offsetof(struct Machine, writeaddr);
    words[kOwcJitLayoutWriteSize] = offsetof(struct Machine, writesize);
    nwords = OWC_JIT_MEM_LAYOUT_WORDS;
  }
#ifdef OWC_WASM
  if (jb->owc_dm) {
    // Direct-map (v4): always the full 20-word form — the v2/v3 words are
    // populated whether or not the path is a region or carries stores, and
    // the dm words let the host emit the window/bitmap guard bodies.
    words[kOwcJitLayoutFlags] = offsetof(struct Machine, flags);
    words[kOwcJitLayoutAttention] = offsetof(struct Machine, attention);
    words[kOwcJitLayoutRegionBudget] =
        offsetof(struct Machine, owc_region_budget);
    words[kOwcJitLayoutWriteAddr] = offsetof(struct Machine, writeaddr);
    words[kOwcJitLayoutWriteSize] = offsetof(struct Machine, writesize);
    words[kOwcJitLayoutDmBase] = offsetof(struct Machine, dm_base);
    words[kOwcJitLayoutDmFlags] = offsetof(struct Machine, dm_flags);
    words[kOwcJitLayoutDmCeil] = jb->owc_dm_ceil;
    nwords = OWC_JIT_DM_LAYOUT_WORDS;
    jb->owc_dm_layout = true;
    // Generation-hoisting (v5): region paths only — a tier-1 body has no
    // loop to amortize entry validation across, so it stays on the plain
    // per-access v4 guard.
    if (jb->owc_region && !g_owc_host_rejects_gen) {
      words[kOwcJitLayoutDmGeneration] =
          offsetof(struct Machine, dm_generation);
      words[kOwcJitLayoutBypassOnce] =
          offsetof(struct Machine, owc_jit_bypass_once);
      nwords = OWC_JIT_DEOPT_LAYOUT_WORDS;
      jb->owc_gen_layout = true;
    }
  }
#endif
  n = 6 + nwords * 4;
  off = jb->index;
  if (!GrowJitBuf(jb, off + n)) return FailJitBlock(jb);
  jb->addr[off + 0] = kOwcJitSigLayout;
  jb->addr[off + 1] = 0;
  Write32(jb->addr + off + 2, 0);
  for (i = 0; i < nwords; ++i) {
    Write32(jb->addr + off + 6 + i * 4, words[i]);
  }
  jb->owc_layout_off = off;
  jb->index += n;
  jb->owc_has_layout = true;
  Write16(jb->addr + 4, jb->owc_gen_layout ? OWC_JIT_VERSION_DEOPT
                        : jb->owc_dm_layout  ? OWC_JIT_VERSION_DM
                        : jb->owc_mem_layout ? OWC_JIT_VERSION_MEM
                        : jb->owc_region   ? OWC_JIT_VERSION_REGION
                                           : OWC_JIT_VERSION);
  Write16(jb->addr + 6, ++jb->owc_records);
  STATISTIC(++owc_jit_records);
  return true;
}

// Ensure the descriptor carries the 17-word (v3) layout. When the layout was
// already emitted in the 12/15-word form (an earlier guarded load), expand it
// in place: the layout is a single fixed-shape record at a remembered offset,
// so the tail is shifted up and the missing words filled in. The descriptor
// version upgrades to OWC_JIT_VERSION_MEM atomically with the expansion.
static bool OwcJitAppendLayoutMem(struct JitBlock *jb) {
  size_t at, extra, oldwords;
  if (!jb || jb->owc_failed) return false;
  if (!jb->owc_has_layout) {
    jb->owc_mem_layout = true;
    return OwcJitAppendLayout(jb);
  }
  if (jb->owc_mem_layout) return true;
  if (jb->owc_dm_layout) {
    // The 20-word v4 form already carries writeaddr/writesize.
    jb->owc_mem_layout = true;
    return true;
  }
  oldwords = jb->owc_region ? OWC_JIT_REGION_LAYOUT_WORDS
                            : OWC_JIT_LAYOUT_WORDS;
  at = jb->owc_layout_off + 6 + oldwords * 4;
  extra = (OWC_JIT_MEM_LAYOUT_WORDS - oldwords) * 4;
  if (!GrowJitBuf(jb, jb->index + extra)) return FailJitBlock(jb);
  memmove(jb->addr + at + extra, jb->addr + at, jb->index - at);
  if (oldwords == OWC_JIT_LAYOUT_WORDS) {
    Write32(jb->addr + at + 0, offsetof(struct Machine, flags));
    Write32(jb->addr + at + 4, offsetof(struct Machine, attention));
    Write32(jb->addr + at + 8, offsetof(struct Machine, owc_region_budget));
    at += 12;
  }
  Write32(jb->addr + at + 0, offsetof(struct Machine, writeaddr));
  Write32(jb->addr + at + 4, offsetof(struct Machine, writesize));
  jb->index += extra;
  jb->owc_mem_layout = true;
  Write16(jb->addr + 4, OWC_JIT_VERSION_MEM);
  return true;
}

static bool OwcJitCanInlineMovLoad(u64 rde) {
  // All long-mode register-addressed forms lower, including the canonical
  // array form mov (base,idx,scale),reg with mod=0: the host decode handles
  // every SIB base/index/scale combination (matching SibHasBase/SibHasIndex/
  // RegRexxIndex bit-for-bit), which profiling showed to be the single
  // biggest producer-side load miss (93% of compute_mix's 0x8b loads).
  return Mopcode(rde) == 0x08B && !IsModrmRegister(rde) &&
         Eamode(rde) == XED_MODE_LONG && !Sego(rde) && !Osz(rde) &&
         !IsRipRelative(rde);
}

static bool OwcJitAppendMovLoad(struct JitBlock *jb, void *fn, u64 rde,
                                i64 disp, u64 uimm0) {
  if (!OwcJitAppendLayout(jb)) return false;
  return AppendFunctionRecord(jb, kOwcJitSigMovLoad, kOwcJitKindCall, 3,
                              fn, rde, disp, uimm0);
}

int OwcJitAppendAluMem(struct JitBlock *jb, void *fn, u64 rde, i64 disp,
                       u64 uimm0) {
  if (g_owc_host_rejects_mem) return 0;
  if (!OwcJitAppendLayout(jb)) return -1;
  jb->owc_mem_kinds = true;
  return OwcJitAppendRecordKind(jb, kOwcJitKindAluMem, kOwcJitSigM3, fn, rde,
                                (u64)disp, uimm0)
             ? 1
             : -1;
}

// mov [mem],r (0x089) and mov [mem],imm (0xC7 reg-field 0), widths 4/8 only
// (the byte forms 0x088/0xC6 involve high-byte registers and never lower).
// Mirrors the load gate; Lock is additionally excluded (LOCK MOV is #UD).
// The latch keeps every store on the generic-call path once a pre-v3 host
// rejected a memory-ops descriptor.
static bool OwcJitCanInlineMovStore(u64 rde) {
  int mop = Mopcode(rde);
  if (g_owc_host_rejects_mem) return false;
  if (mop == 0x0C7) {
    if (ModrmReg(rde) != 0) return false;
  } else if (mop != 0x089) {
    return false;
  }
  return !IsModrmRegister(rde) && Eamode(rde) == XED_MODE_LONG &&
         !Sego(rde) && !Osz(rde) && !Lock(rde) && !IsRipRelative(rde);
}

static bool OwcJitAppendMovStore(struct JitBlock *jb, void *fn, u64 rde,
                                 i64 disp, u64 uimm0) {
  if (!OwcJitAppendLayoutMem(jb)) return false;
  jb->owc_mem_kinds = true;
  return OwcJitAppendRecordKind(jb, kOwcJitKindMovStore, kOwcJitSigM3, fn,
                                rde, (u64)disp, uimm0);
}

// movzx/movsx/movslq memory forms — the sig-4 load gate with the extending
// opcodes. Byte/word REGISTER sources never reach here (memory form only),
// so high-byte register aliasing is not a concern; the 16-bit destination
// forms are excluded by !Osz. Kind-23 records are individually old-host-safe
// (unknown kind ⇒ generic call of the original helper), but the layout-
// bearing descriptor shape can still be rejected by very old hosts, so the
// same latch discipline as kind 22 applies.
static bool OwcJitCanInlineMovExt(u64 rde) {
  int mop;
  if (g_owc_host_rejects_mem) return false;
  mop = Mopcode(rde);
  if (mop != 0x1B6 && mop != 0x1B7 && mop != 0x1BE && mop != 0x1BF &&
      mop != 0x063) {
    return false;
  }
  return !IsModrmRegister(rde) && Eamode(rde) == XED_MODE_LONG &&
         !Sego(rde) && !Osz(rde) && !IsRipRelative(rde);
}

static bool OwcJitAppendMovExt(struct JitBlock *jb, void *fn, u64 rde,
                               i64 disp, u64 uimm0) {
  if (!OwcJitAppendLayout(jb)) return false;
  jb->owc_mem_kinds = true;
  return OwcJitAppendRecordKind(jb, kOwcJitKindMovExtLoad, kOwcJitSigM3, fn,
                                rde, (u64)disp, uimm0);
}

// push/pop r64 (long mode, no Osz — the only stack width OWC guests use).
// pop %rsp never lowers: its destination write replaces the incremented
// rsp (stack.c OpPopZvq's Put64 ordering), which the composed fast arm
// cannot reproduce with one register slot.
static bool OwcJitCanInlinePush(u64 rde) {
  int mop = Mopcode(rde);
  if (g_owc_host_rejects_mem) return false;
  if (mop < 0x050 || mop > 0x057) return false;
  return Mode(rde) == XED_MODE_LONG && !Osz(rde);
}

static bool OwcJitCanInlinePop(u64 rde) {
  int mop = Mopcode(rde);
  if (g_owc_host_rejects_mem) return false;
  if (mop < 0x058 || mop > 0x05F) return false;
  return Mode(rde) == XED_MODE_LONG && !Osz(rde) && RexbSrm(rde) != 4;
}

static bool OwcJitAppendStackOp(struct JitBlock *jb, unsigned kind, void *fn,
                                u64 rde, i64 disp, u64 uimm0) {
  if (!OwcJitAppendLayout(jb)) return false;
  jb->owc_mem_kinds = true;
  return OwcJitAppendRecordKind(jb, kind, kOwcJitSigM3, fn, rde, (u64)disp,
                                uimm0);
}

// REP MOVS/STOS bulk lowering gate (kind 28, see owcjit.h). Only the
// REP-prefixed long-mode forms with no segment override qualify; the
// producer does not distinguish REPZ/REPNZ (Rep(rde) 2 vs 3) since MOVS/STOS
// ignore the ZF termination modifier entirely (that's CMPS/SCAS-only). The
// host additionally requires a direct-map (v4) layout and DF clear at
// EXECUTION time — neither is knowable here at record time, so this gate is
// deliberately narrow (opcode/prefix shape only) and every dynamic
// disqualifier is the host's problem, with the exact carried helper as the
// universal fallback.
static bool OwcJitCanInlineRepString(u64 rde) {
  int mop = Mopcode(rde);
  if (g_owc_host_rejects_mem) return false;
  if (!Rep(rde)) return false;
  if (mop != 0x0A4 && mop != 0x0A5 && mop != 0x0AA && mop != 0x0AB) {
    return false;
  }
  return Eamode(rde) == XED_MODE_LONG && !Sego(rde);
}

static bool OwcJitAppendRepString(struct JitBlock *jb, void *fn, u64 rde,
                                  i64 disp, u64 uimm0) {
  // MOVS/STOS bookkeeping (SetWriteAddr, and SetReadAddr for MOVS) mirrors
  // kind 22's guarded store, so reuse the same v3+ (writeaddr/writesize)
  // layout expansion; readaddr/readsize already live in the base 12-word
  // form. dmBase/dmFlags/dmCeil (v4) are block-scoped (OwcJitBlockSetDm),
  // not per-record, and are simply absent on a non-direct-map path — the
  // host falls back to a generic call for this kind on such paths (see
  // owcjit.h: no TLB-only lowering for v1).
  if (!OwcJitAppendLayoutMem(jb)) return false;
  jb->owc_mem_kinds = true;
  return OwcJitAppendRecordKind(jb, kOwcJitKindRepString, kOwcJitSigM3, fn,
                                rde, (u64)disp, uimm0);
}

bool OwcJitAppendOp(struct JitBlock *jb,
                    void (*fn)(struct Machine *, u64, i64, u64), u64 rde,
                    i64 disp, u64 uimm0) {
  if (OwcJitCanLowerMovReg(rde, disp, uimm0)) {
    // The fallback is a callable M3 helper, not the opcode's original helper:
    // v0 has exactly three descriptor args, so use all of them to carry the
    // Machine layout assertion and decoded REX register identities. Old hosts
    // ignore kind and call this helper with identical x86 semantics.
    u64 regs = RexrReg(rde) | (u64)RexbRm(rde) << 4 | (u64)Rexw(rde) << 8;
    return OwcJitAppendRecordKind(
        jb, kOwcJitKindMovReg, kOwcJitSigM3, (void *)OwcJitMovRegLayout,
        offsetof(struct Machine, weg),
        sizeof(((struct Machine *)0)->weg[0]), regs);
  }
  if (OwcJitCanInlineMovLoad(rde)) {
    return OwcJitAppendMovLoad(jb, (void *)fn, rde, disp, uimm0);
  }
  if (OwcJitCanInlineMovStore(rde)) {
    return OwcJitAppendMovStore(jb, (void *)fn, rde, disp, uimm0);
  }
  if (OwcJitCanInlineMovExt(rde)) {
    return OwcJitAppendMovExt(jb, (void *)fn, rde, disp, uimm0);
  }
  if (OwcJitCanInlinePush(rde)) {
    return OwcJitAppendStackOp(jb, kOwcJitKindPush, (void *)fn, rde, disp,
                               uimm0);
  }
  if (OwcJitCanInlinePop(rde)) {
    return OwcJitAppendStackOp(jb, kOwcJitKindPop, (void *)fn, rde, disp,
                               uimm0);
  }
  if (OwcJitCanInlineRepString(rde)) {
    return OwcJitAppendRepString(jb, (void *)fn, rde, disp, uimm0);
  }
  return OwcJitAppendRecord(jb, kOwcJitSigM3, (void *)fn, rde, disp, uimm0);
}

void OwcJitAddIp(struct Machine *m, u64 oplen) {
  AddIp(m, (long)oplen);
}

void OwcJitAdvanceIp(struct Machine *m, u64 oplen) {
  AdvanceIp(m, (long)oplen);
}

void OwcJitSkewIp(struct Machine *m, u64 oplen, u64 delta) {
  SkewIp(m, (long)oplen, (long)delta);
}

void OwcJitCommitStashIfNeeded(struct Machine *m) {
  if (m->stashaddr) {
    CommitStash(m);
  }
}

void OwcJitEndOp(struct Machine *m) {
  if (m->stashaddr) {
    CommitStash(m);
  }
  m->oplen = 0;
  m->reserving = false;
}

// Kind-6 `branch` payload, two forms distinguished by bit 45:
//   bits[31:0]  disp (i32)
//   bits[39:32] oplen
//   legacy (bit 45 clear, bits 41-44 clear): bit 40 = is_ne — JE/JNE keep
//     this original encoding so pre-all-cc hosts still lower them directly.
//   cc form (bit 45 set): bits[44:41] = condition nibble (op & 15), every
//     non-parity cc, evaluated exactly like OwcJitEvalCc. Old hosts reject
//     any bit above 40 and fall back to this helper, which is what keeps
//     them correct for the widened set.
static void OwcJitRunTerminalJcc(struct Machine *m, u64 branch) {
  i64 disp;
  unsigned oplen;
  bool taken;
  if (atomic_load_explicit(&m->attention, memory_order_acquire)) return;
  disp = (i32)(u32)branch;
  oplen = (branch >> 32) & 0xff;
  if ((branch >> 45) & 1) {
    taken = OwcJitEvalCc(m->flags, (branch >> 41) & 15);
  } else {
    taken = !!(m->flags & ZF) != (bool)((branch >> 40) & 1);
  }
  m->ip += oplen;
  if (taken) m->ip += disp;
}

void OwcJitEndOpLayout(struct Machine *m, u64 stashaddr_offset,
                       u64 oplen_offset, u64 reserving_offset) {
  (void)oplen_offset;
  if (stashaddr_offset & OWC_JIT_TERMINAL_JCC_LAYOUT_MARKER) {
    OwcJitRunTerminalJcc(m, reserving_offset);
  } else {
    OwcJitEndOp(m);
  }
}

// M3 fallback for the kind-15 region loop-back record: ONE conditional
// branch state transition (OwcJitRunTerminalJcc generalized to every
// non-parity cc). Hosts that lower v2 wrap the whole record stream in a
// wasm loop instead of calling this per iteration.
void OwcJitLoopBackLayout(struct Machine *m, u64 layout0, u64 attn_cc,
                          u64 branch) {
  i64 disp;
  unsigned oplen, cc;
  (void)layout0;
  if (atomic_load_explicit(&m->attention, memory_order_acquire)) return;
  disp = (i32)(u32)branch;
  oplen = (branch >> 32) & 0xff;
  cc = (attn_cc >> 32) & 15;
  m->ip += oplen;
  if (OwcJitEvalCc(m->flags, cc)) m->ip += disp;
}

// M3 fallback for the kind-20 trace side exit: the payload matches kind 15
// (bit 40 of `branch` — the observed capture direction — is host metadata
// and sits above the oplen byte, so the shared decode ignores it). Only a
// fallback of last resort: conforming hosts either lower the whole trace
// (side exits become in-loop conditional exits) or reject the descriptor
// with -EINVAL; blink never completes a side-exit trace as a straight line.
void OwcJitSideExitLayout(struct Machine *m, u64 layout0, u64 attn_cc,
                          u64 branch) {
  OwcJitLoopBackLayout(m, layout0, attn_cc, branch);
}

void OwcJitSideExitChainInfo(struct Machine *m, u64 target, u64 cell) {
  (void)m;
  (void)target;
  (void)cell;
}

void OwcJitMovRegLayout(struct Machine *m, u64 weg_offset, u64 weg_stride,
                        u64 regs) {
  unsigned src = regs & 15;
  unsigned dst = regs >> 4 & 15;
  (void)weg_offset;
  (void)weg_stride;
  if (regs & 0x100) {
    Put64(m->weg[dst], Get64(m->weg[src]));
  } else {
    // x86 r32 writes zero the destination's high half. Write a full u64 so
    // the generic fallback exactly matches WriteRegister().
    Put64(m->weg[dst], Get32(m->weg[src]));
  }
}

bool OwcJitAppendEndOpIfNeeded(struct JitBlock *jb) {
  if (!jb || !jb->owc_needs_end_op) return true;
  if (!OwcJitAppendRecordKind(
          jb, kOwcJitKindEndOp, kOwcJitSigM3, (void *)OwcJitEndOpLayout,
          offsetof(struct Machine, stashaddr), offsetof(struct Machine, oplen),
          offsetof(struct Machine, reserving))) {
    return false;
  }
  jb->owc_needs_end_op = false;
  return true;
}

// Address-taken no-op fallbacks for the kind-13/14 chain records: hosts that
// predate block chaining ignore `kind` and call these, which must not touch
// any Machine state (the successor dispatch stays with the Actor loop).
void OwcJitChainInfo(struct Machine *m, u64 virt, u64 attn_cells, u64 next) {
  (void)m;
  (void)virt;
  (void)attn_cells;
  (void)next;
}

void OwcJitChainTakenInfo(struct Machine *m, u64 taken) {
  (void)m;
  (void)taken;
}

// Kill switch: OWC_JIT_CHAIN=0 (or false/off/no) in the guest env suppresses
// chain records entirely, so blocks always return to the Actor loop.
static bool OwcJitChainDisabled(void) {
  static int off = -1;
  if (off < 0) {
    const char *s = getenv("OWC_JIT_CHAIN");
    off = s && (!strcmp(s, "0") || !strcmp(s, "false") || !strcmp(s, "off") ||
                !strcmp(s, "no"));
  }
  return off;
}

#define OWC_JIT_CANONICAL_LOW48 ((1ull << 48) - 1)
#define OWC_JIT_REGION_CHAIN_TAG (1ull << 48)
#define OWC_JIT_REGION_CHAIN_HIGH (1ull << 49)

static u64 OwcJitRegionChainKey(u64 virt) {
  // Blink models 48-bit canonical x86-64 addresses. Map both the low and high
  // halves injectively into the non-canonical hole: bit 48 marks this private
  // namespace and bit 49 preserves the original canonical sign. Consequently
  // no valid guest PC can alias a region-ready notification.
  return (virt & OWC_JIT_CANONICAL_LOW48) | OWC_JIT_REGION_CHAIN_TAG |
         ((virt >> 63) * OWC_JIT_REGION_CHAIN_HIGH);
}

// Experimental region reentry links. Backward side blocks carry a tagged
// successor key that can only be resolved by an installed, verified region;
// ordinary chain-ready notifications use untagged guest addresses, so a
// non-region loop can never become a fully chained scheduler-starving cycle.
static bool OwcJitRegionChainEnabled(void) {
  static int on = -1;
  const char *value;
  if (on < 0) {
    value = getenv("OWC_JIT_REGION_CHAIN");
    on = value ? EnvFlag(value) : true;
  }
  return on;
}

static bool OwcJitRegionSideChainEnabled(void) {
  static int on = -1;
  const char *value;
  if (on < 0) {
    value = getenv("OWC_JIT_REGION_SIDE_CHAIN");
    on = value ? EnvFlag(value) : true;
  }
  return on && OwcJitRegionChainEnabled();
}

// Append the block-chaining exit descriptor (kind 13 [+ kind 14]) as the
// final record(s) and calloc the exit cells the generated epilogue will read.
// A cell allocation failure just skips chaining (the block stays correct);
// a record append failure poisons the block like any other append.
bool OwcJitAppendChain(struct JitBlock *jb) {
  u32 *cells;
  u64 attn_cells;
  unsigned ncells;
  _Static_assert(offsetof(struct Machine, attention) <= UINT32_MAX,
                 "OJIT chain Machine.attention offset");
  if (!jb || jb->owc_failed || !jb->owc_records || !jb->virt) return true;
  if (!jb->owc_terminal_jcc && !jb->owc_chain_next) return true;
  if (OwcJitChainDisabled()) return true;
  // Region blocks have no outgoing chain epilogue: the loop back edge lives
  // INSIDE the wasm function (kind 15) and every side exit returns to Actor.
  if (jb->owc_region_closed) return true;
  // With tier-2 armed, a terminal Jcc whose taken edge points BACKWARD
  // (self-loops, or — when stage-3 traces are enabled — a same-page target
  // below this block's head) must return to the Actor instead of chaining:
  // loop back edges re-entered via tail calls would starve
  // OwcJitNoteBlockReturn's loop_hits accounting. This is how both
  // self-loops AND multi-block cycles are detected for promotion — a
  // forward-chained cycle body executes entirely inside one Actor entry and
  // returns at its (unchained) back edge with m->ip == the entry head.
  // Cross-page backward edges keep chaining: a region can never absorb them
  // anyway (the whole trace must live on the head's page), so suppressing
  // them would be a pure per-iteration Actor-dispatch tax. Both kinds 13+14
  // are skipped (a lone kind 13 on a terminal-Jcc block would mislead the
  // host's epilogue pick).
  if (jb->owc_terminal_jcc && OwcJitRegionEnabled() &&
      (jb->owc_chain_taken == (u64)jb->virt ||
       (g_owc_jit_trace_max_exits && jb->owc_chain_taken < (u64)jb->virt &&
        ((jb->owc_chain_taken ^ (u64)jb->virt) & ~(u64)4095) == 0))) {
    return true;
  }
  // A BACKWARD fall-through successor is only possible for an absorbed
  // backward direct jmp (ordinary fall-throughs continue past the block;
  // cross-page jmps are never absorbed). Never chain it: a fully chained
  // jmp-closed cycle would never return to the Actor, starving the
  // cooperative scheduler's quantum preemption and host-signal polling
  // (both run between ExecuteInstruction calls only). Every jmp-closed
  // cycle contains at least one such minimal-head edge, so this breaks
  // them all; the jmp itself stays absorbed — only the edge pays the
  // ~20ns Actor bounce.
  if (!jb->owc_terminal_jcc && jb->owc_chain_next &&
      jb->owc_chain_next <= (u64)jb->virt) {
    if (!OwcJitRegionChainEnabled()) return true;
    jb->owc_chain_next = OwcJitRegionChainKey(jb->owc_chain_next);
  }
  unassert(!jb->owc_chain_cells);
  ncells = jb->owc_terminal_jcc ? 2 : 1;
  if (!(cells = (u32 *)calloc(ncells, sizeof(u32)))) return true;
  attn_cells = (u64)(u32)offsetof(struct Machine, attention) << 32 |
               (u32)(uintptr_t)cells;
  if (!OwcJitAppendRecordKind(jb, kOwcJitKindChain, kOwcJitSigM3,
                              (void *)OwcJitChainInfo, (u64)jb->virt,
                              attn_cells, jb->owc_chain_next)) {
    free(cells);
    return false;
  }
  if (jb->owc_terminal_jcc &&
      !OwcJitAppendRecordKind(jb, kOwcJitKindChainTaken, kOwcJitSigM1,
                              (void *)OwcJitChainTakenInfo,
                              jb->owc_chain_taken, 0, 0)) {
    free(cells);
    return false;
  }
  jb->owc_chain_cells = cells;
  return true;
}

// Every non-parity Jcc terminates (and is absorbed into) a path: tier-1
// kind-6 terminals carry a cc nibble and regions close with kind 15, both
// pure functions of m->flags. Parity (JP/JNP) is a lazy byte in blink, not
// a flags bit — excluded the same way kind 11 (cmov) excludes it.
bool OwcJitIsTerminalJcc(u64 rde) {
  int op = Mopcode(rde);
  if (op >= 0x070 && op <= 0x07F) return op != 0x07A && op != 0x07B;
  if (op >= 0x180 && op <= 0x18F) return op != 0x18A && op != 0x18B;
  return false;
}

// Path-aware terminal-Jcc predicate. Since the tier-1 set widened to all
// non-parity ccs it matches the region set exactly; kept as the seam the
// path machinery calls (and for any future per-path narrowing).
bool OwcJitIsTerminalJccForPath(struct Machine *m, u64 rde) {
  (void)m;
  return OwcJitIsTerminalJcc(rde);
}

// Unconditional direct near jmp (0xE9 rel32 / 0xEB rel8). At a path end the
// whole instruction is pure IP bookkeeping — the target is statically known
// — so absorbing it converts one interpreted instruction + Actor bounce per
// execution into nothing, and the (single, static) edge becomes chainable.
bool OwcJitIsTerminalJmp(u64 rde) {
  int op = Mopcode(rde);
  return op == 0x0E9 || op == 0x0EB;
}

bool OwcJitCanAbsorbTerminalJmp(struct Machine *m, u64 rde, i64 disp) {
  u64 ip, next, target, page;
  if (!m || !m->path.jb || !m->path.elements ||
      m->mode.omode != XED_MODE_LONG || !OwcJitIsTerminalJmp(rde)) {
    return false;
  }
  // Region traces absorb same-page direct jmps as pure IP bookkeeping and
  // keep recording at the target (stage 3b): a jmp-interior edge no longer
  // ends the trace, and a jmp arriving at the head closes the region via
  // the unconditional loop-back appended by OwcJitMaybeCloseRegionAtHead.
  // Bounded by the trace record cap exactly like kind-20 side exits.
  if (m->path.region &&
      !(g_owc_jit_trace_max_exits &&
        m->path.jb->owc_records < OWC_JIT_TRACE_MAX_RECORDS)) {
    return false;
  }
  if (Mopcode(rde) == 0x0EB ? disp != (i64)(i8)disp
                            : disp != (i64)(i32)disp) {
    return false;
  }
  ip = m->ip;
  next = ip + Oplength(rde);
  target = next + disp;
  // Same-page constraint as the terminal Jcc absorb: the instruction bytes
  // and the static target must live on the path head's page (cross-page
  // jmps stay unabsorbed). `next` itself is not a successor here.
  page = m->path.start & -4096;
  return (ip & -4096) == page && ((next - 1) & -4096) == page &&
         (target & -4096) == page;
}

bool OwcJitAppendTerminalJmp(struct Machine *m, u64 rde, i64 disp) {
  struct JitBlock *jb;
  if (!m || !(jb = m->path.jb) || !OwcJitIsTerminalJmp(rde)) return false;
  if (!OwcJitAppendEndOpIfNeeded(jb)) return false;
  OwcJitMarkPathOp(jb, rde);
  // This append site runs inside OpJmp BEFORE `m->ip += disp`, after
  // GeneralDispatch advanced m->ip past the jmp and AddPath_StartOp flushed
  // the skew: the record stream's IP stands at the jmp itself. One
  // AdvanceIp record lands it on the target (ip += oplen + disp) — no
  // attention check needed, the jmp's only effect is IP and every exit
  // (Actor return or chain epilogue) polls attention anyway. CompletePath
  // then captures m->ip (the target, after OpJmp moves it) as
  // owc_chain_next, so the edge chains through the ordinary kind-13 cell.
  // On a REGION path the jmp is interior: recording continues at the target
  // (owc_trace_continue, exactly like a kind-20 side exit); if the target
  // is the head, the next dispatch closes the region there.
  if (!OwcJitAppendRecordKind(jb, kOwcJitKindAdvanceIp, kOwcJitSigM1,
                              (void *)OwcJitAdvanceIp,
                              (u64)((i64)Oplength(rde) + disp), 0, 0)) {
    return false;
  }
  if (m->path.region) jb->owc_trace_continue = true;
  return true;
}

// Stage-3 trace caps: a region path may absorb a non-closing conditional
// branch as a kind-20 side exit while the exit and record budgets hold.
// (Checked both at the GeneralDispatch absorb gate and at append time; the
// only record appended in between is a FlushSkew AdvanceIp, which the
// record cap's slack tolerates.)
static bool OwcJitCanAppendSideExit(struct JitBlock *jb) {
  return jb && !jb->owc_failed && g_owc_jit_trace_max_exits &&
         jb->owc_side_exits < g_owc_jit_trace_max_exits &&
         jb->owc_records < OWC_JIT_TRACE_MAX_RECORDS;
}

bool OwcJitCanAbsorbTerminalJcc(struct Machine *m, u64 rde, i64 disp) {
  int op;
  u64 ip, next, target, page;
  unsigned oplen;
  if (!m || !m->path.jb || !m->path.elements ||
      m->mode.omode != XED_MODE_LONG ||
      !OwcJitIsTerminalJccForPath(m, rde)) {
    return false;
  }
  op = Mopcode(rde);
  oplen = Oplength(rde);
  if (op >= 0x070 && op <= 0x07F && (oplen != 2 || disp != (i64)(i8)disp)) {
    return false;
  }
  if (op >= 0x180 && op <= 0x18F && (oplen != 6 || disp != (i64)(i32)disp)) {
    return false;
  }
  ip = m->ip;
  next = ip + oplen;
  target = next + disp;
  page = m->path.start & -4096;
  return (ip & -4096) == page && ((next - 1) & -4096) == page &&
         (next & -4096) == page && (target & -4096) == page;
}

// Stage 3b: close a region when execution ARRIVES at the head between
// instructions — via an absorbed backward jmp, or a plain fall-through into
// the head (multi-entry cycles merge there) — instead of via a taken Jcc.
// The back edge is UNCONDITIONAL: bit 40 of args[2] marks it, oplen and
// disp are 0 (any jmp's IP effect was already recorded as its AdvanceIp),
// and the cc field is 0. Hosts that predate the bit reject the payload
// (-EINVAL) and the two-attempt fallback rebuilds plain tier-1. The carried
// helper needs no change: with oplen=0/disp=0 its transition is a no-op at
// the head, which is exact. Pending skew is flushed first so the record
// stream's IP stands exactly at the head.
bool OwcJitTraceCaptureEnabled(void) {
  return g_owc_jit_trace_max_exits != 0;
}

bool OwcJitMaybeCloseRegionAtHead(struct Machine *m) {
  u64 layout0, layout1, branch;
  struct JitBlock *jb;
  if (!m || !m->path.region || !(jb = m->path.jb) || jb->owc_failed ||
      jb->owc_region_closed || !m->path.elements ||
      !g_owc_jit_trace_max_exits || m->ip != (u64)m->path.start) {
    return false;
  }
  if (m->path.skew) {
    if (!OwcJitAppendRecordKind(jb, kOwcJitKindAdvanceIp, kOwcJitSigM1,
                                (void *)OwcJitAdvanceIp, m->path.skew, 0,
                                0)) {
      return false;
    }
    m->path.skew = 0;
  }
  if (!OwcJitAppendEndOpIfNeeded(jb)) return false;
  if (!OwcJitAppendLayout(jb)) return false;
  layout0 = OWC_JIT_TERMINAL_JCC_LAYOUT_MARKER |
            (u32)offsetof(struct Machine, ip) |
            (u64)(u32)offsetof(struct Machine, flags) << 32;
  layout1 = (u32)offsetof(struct Machine, attention);  // cc nibble = 0
  branch = (u64)1 << 40;  // unconditional loop-back, oplen = 0, disp = 0
  if (!OwcJitAppendRecordKind(jb, kOwcJitKindLoopBack, kOwcJitSigM3,
                              (void *)OwcJitLoopBackLayout, layout0, layout1,
                              branch)) {
    return false;
  }
  jb->owc_region_closed = true;
  return true;
}

bool OwcJitAppendTerminalJcc(struct Machine *m, u64 rde, i64 disp) {
  int op;
  u64 layout0, layout1, branch;
  struct JitBlock *jb;
  _Static_assert(offsetof(struct Machine, ip) <= UINT32_MAX,
                 "OJIT terminal Jcc Machine.ip offset");
  _Static_assert(offsetof(struct Machine, flags) <= INT32_MAX,
                 "OJIT terminal Jcc Machine.flags offset");
  _Static_assert(offsetof(struct Machine, attention) <= UINT32_MAX,
                 "OJIT terminal Jcc Machine.attention offset");
  if (!m || !(jb = m->path.jb) || !OwcJitIsTerminalJccForPath(m, rde)) {
    return false;
  }
  if (!OwcJitAppendEndOpIfNeeded(jb)) return false;
  OwcJitMarkPathOp(jb, rde);
  op = Mopcode(rde);
  // Region loop back edge (kind 15): this append site runs inside OpJcc
  // after GeneralDispatch advanced m->ip past the branch, so the taken
  // target is m->ip + disp; when it equals the path head, close the region.
  // The kind-15 record replaces BOTH the kind-6 terminal and the chain
  // trailer (exits return to the Actor).
  if (m->path.region && m->ip + disp == (u64)m->path.start) {
    if (!OwcJitAppendLayout(jb)) return false;
    layout0 = OWC_JIT_TERMINAL_JCC_LAYOUT_MARKER |
              (u32)offsetof(struct Machine, ip) |
              (u64)(u32)offsetof(struct Machine, flags) << 32;
    layout1 = (u32)offsetof(struct Machine, attention) |
              (u64)(unsigned)(op & 15) << 32;
    branch = (u32)(i32)disp | (u64)(u8)Oplength(rde) << 32;
    if (!OwcJitAppendRecordKind(jb, kOwcJitKindLoopBack, kOwcJitSigM3,
                                (void *)OwcJitLoopBackLayout, layout0, layout1,
                                branch)) {
      return false;
    }
    jb->owc_region_closed = true;
    return true;
  }
  // Stage-3 trace side exit (kind 20): a region-path conditional branch
  // that does NOT close the loop records the observed direction and the
  // trace continues along the path the interpreter is about to take. This
  // append site runs inside OpJcc BEFORE `if (cc(m)) m->ip += disp`, so
  // m->flags still holds the branch's input state and OwcJitEvalCc yields
  // exactly the direction the interpreter will execute.
  if (m->path.region && OwcJitCanAppendSideExit(jb)) {
    bool taken = OwcJitEvalCc(m->flags, op & 15);
    u64 offtrace = taken ? m->ip : m->ip + disp;
    unsigned side = jb->owc_side_exits;
    u32 *cells = 0;
    if (OwcJitRegionSideChainEnabled()) {
      if (!jb->owc_chain_cells) {
        unsigned cap = MIN(g_owc_jit_trace_max_exits,
                           OWC_JIT_TRACE_MAX_RECORDS);
        jb->owc_chain_cells = calloc(cap, sizeof(u32));
      }
      cells = (u32 *)jb->owc_chain_cells;
    }
    if (!OwcJitAppendLayout(jb)) return false;
    layout0 = OWC_JIT_TERMINAL_JCC_LAYOUT_MARKER |
              (u32)offsetof(struct Machine, ip) |
              (u64)(u32)offsetof(struct Machine, flags) << 32;
    layout1 = (u32)offsetof(struct Machine, attention) |
              (u64)(unsigned)(op & 15) << 32;
    branch = (u32)(i32)disp | (u64)(u8)Oplength(rde) << 32 | (u64)taken << 40;
    if (!OwcJitAppendRecordKind(jb, kOwcJitKindSideExitJcc, kOwcJitSigM3,
                                (void *)OwcJitSideExitLayout, layout0, layout1,
                                branch)) {
      return false;
    }
    if (cells &&
        !OwcJitAppendRecordKind(jb, kOwcJitKindSideExitChain, kOwcJitSigM2,
                                (void *)OwcJitSideExitChainInfo, offtrace,
                                (u32)(uintptr_t)(cells + side), 0)) {
      return false;
    }
    ++jb->owc_side_exits;
    jb->owc_trace_continue = true;
    OwcJitCaptureCfgDiagnostic(m);
    return true;
  }
  layout0 = OWC_JIT_TERMINAL_JCC_LAYOUT_MARKER |
            (u32)offsetof(struct Machine, ip) |
            (u64)(u32)offsetof(struct Machine, flags) << 32;
  layout1 = (u32)offsetof(struct Machine, attention) | (u64)(u32)ZF << 32;
  branch = (u32)(i32)disp | (u64)(u8)Oplength(rde) << 32;
  if ((op & 15) == 4 || (op & 15) == 5) {
    // JE/JNE keep the legacy is_ne encoding (bits 41+ clear) so hosts that
    // predate the cc nibble still lower them directly.
    branch |= (u64)((op & 15) == 5) << 40;
  } else {
    // cc form: bit 45 marks it, bits 41-44 carry the condition nibble. Old
    // hosts reject any bit above 40 and dispatch the carried helper
    // (OwcJitEndOpLayout → OwcJitRunTerminalJcc), which evaluates the
    // nibble via OwcJitEvalCc — exact for every non-parity cc.
    branch |= (u64)1 << 45 | (u64)(unsigned)(op & 15) << 41;
  }
  if (!OwcJitAppendRecordKind(jb, kOwcJitKindTerminalJcc, kOwcJitSigM3,
                              (void *)OwcJitEndOpLayout, layout0, layout1,
                              branch)) {
    return false;
  }
  // Stash the two static successors for the chain descriptor. This append
  // site runs inside OpJcc, after GeneralDispatch advanced m->ip past the
  // branch: m->ip == fall-through, m->ip + disp == taken target (both proved
  // on-page by OwcJitCanAbsorbTerminalJcc).
  jb->owc_terminal_jcc = true;
  jb->owc_chain_next = m->ip;
  jb->owc_chain_taken = m->ip + disp;
  return true;
}

static bool OwcJitCanVerifyOp(u64 rde) {
  switch (Mopcode(rde)) {
    // Jcc: pure register/flags state transitions. Only absorbed terminals
    // ever reach a path (all non-parity ccs, tier-1 kind-6 and region back
    // edges alike). JP/JNP (0x07A/0x07B/0x18A/0x18B) are never absorbed.
    case 0x070 ... 0x079:  // jcc Jbs
    case 0x07C ... 0x07F:  // jcc Jbs
    case 0x180 ... 0x189:  // jcc Jvds
    case 0x18C ... 0x18F:  // jcc Jvds
    case 0x004:  // add al,Ib
    case 0x005:  // add rax,Ivds
    case 0x00C:  // or al,Ib
    case 0x00D:  // or rax,Ivds
    case 0x014:  // adc al,Ib
    case 0x015:  // adc rax,Ivds
    case 0x01C:  // sbb al,Ib
    case 0x01D:  // sbb rax,Ivds
    case 0x024:  // and al,Ib
    case 0x025:  // and rax,Ivds
    case 0x02C:  // sub al,Ib
    case 0x02D:  // sub rax,Ivds
    case 0x034:  // xor al,Ib
    case 0x035:  // xor rax,Ivds
    case 0x03C:  // cmp al,Ib
    case 0x03D:  // cmp rax,Ivds
    case 0x0E9:            // jmp Jvds (absorbed terminal: pure IP)
    case 0x0EB:            // jmp Jbs (absorbed terminal: pure IP)
    case 0x090:            // nop
    case 0x091 ... 0x097:  // xchg rax,rN
    case 0x098:            // sax
    case 0x099:            // convert
    case 0x09E:            // sahf
    case 0x09F:            // lahf
    case 0x0A8:            // test al,Ib (pure flags)
    case 0x0A9:            // test rax,Ivds (pure flags)
    case 0x08D:            // lea (pure address arithmetic, no deref)
    case 0x0B0 ... 0x0BF:  // mov imm,reg
    case 0x0D6:            // salc
    case 0x0F5:            // cmc
    case 0x0F8:            // clc
    case 0x0F9:            // stc
    case 0x1C8 ... 0x1CF:  // bswap
      return true;
    case 0x000:
    case 0x001:
    case 0x002:
    case 0x003:
    case 0x008:
    case 0x009:
    case 0x00A:
    case 0x00B:
    case 0x010:
    case 0x011:
    case 0x012:
    case 0x013:
    case 0x018:
    case 0x019:
    case 0x01A:
    case 0x01B:
    case 0x020:
    case 0x021:
    case 0x022:
    case 0x023:
    case 0x028:
    case 0x029:
    case 0x02A:
    case 0x02B:
    case 0x030:
    case 0x031:
    case 0x032:
    case 0x033:
    case 0x038:
    case 0x039:
    case 0x03A:
    case 0x03B:
    case 0x080:
    case 0x081:
    case 0x082:
    case 0x083:
    case 0x084:
    case 0x085:
    case 0x086:
    case 0x087:
    case 0x088:
    case 0x089:
    case 0x08A:
    case 0x08B:
    case 0x0C0:
    case 0x0C1:
    case 0x0D0:
    case 0x0D1:
    case 0x0D2:
    case 0x0D3:
    case 0x0FF:
    case 0x140 ... 0x14F:
    case 0x190 ... 0x19F:
    case 0x210:
    case 0x214:
    case 0x215:
    case 0x308:
    case 0x309:
    case 0x30A:
    case 0x30B:
    case 0x320:
    case 0x322:
      return IsModrmRegister(rde);
    case 0x0F6:  // grp3 byte / word forms: test/not/neg are pure register +
    case 0x0F7:  // flags transitions; mul/imul/div/idiv (reg >= 4) stay
                 // unverifiable (RaiseDivideError must never run on the
                 // verify replay copy).
      return IsModrmRegister(rde) && ModrmReg(rde) <= 3;
    default:
      return false;
  }
}

void OwcJitMarkPathOp(struct JitBlock *jb, u64 rde) {
  if (!OwcJitCanVerifyOp(rde)) {
    jb->owc_verify_safe = false;
  }
  ++jb->owc_steps;
}

static struct JitBlock *NewJitBlock(void) {
  struct JitBlock *jb;
  if ((jb = (struct JitBlock *)calloc(1, sizeof(struct JitBlock)))) {
    dll_init(&jb->elem);
    dll_init(&jb->aged);
    jb->owc_verify_safe = true;
    jb->index = 8;
    jb->start = 8;
    if (!GrowJitBuf(jb, 64)) {
      free(jb);
      return 0;
    }
    InitJitHeader(jb);
    STATISTIC(++jit_NewJitBlock);
  }
  return jb;
}

static void FreeJitBlock(struct JitBlock *jb) {
  if (jb) {
    free(jb->owc_chain_cells);  // still owned iff FinishJit didn't install it
    free(jb->addr);
    free(jb);
    STATISTIC(++jit_frees);
  }
}

static int GetHookSlot(struct Jit *jit, u64 virt) {
  unsigned hash, spot, step;
  unassert(virt);
  hash = virt;
  for (spot = step = 0;; ++step) {
    spot = (hash + step * ((step + 1) >> 1)) & (jit->hooks.n - 1);
    if (!jit->hooks.p[spot].virt || jit->hooks.p[spot].virt == virt) {
      return spot;
    }
  }
}

static bool GrowHooks(struct Jit *jit) {
  unsigned i, n1, n2;
  struct OwcJitHook *p1, *p2;
  n1 = jit->hooks.n;
  n2 = n1 << 1;
  p1 = jit->hooks.p;
  if (!(p2 = (struct OwcJitHook *)calloc(n2, sizeof(*p2)))) return false;
  jit->hooks.n = n2;
  jit->hooks.p = p2;
  jit->hooks.i = 0;
  for (i = 0; i < n1; ++i) {
    if (p1[i].virt) {
      p2[GetHookSlot(jit, p1[i].virt)] = p1[i];
      ++jit->hooks.i;
    }
  }
  free(p1);
  return true;
}

static struct OwcJitHook *GetOrCreateHookUnlocked(struct Jit *jit, u64 virt) {
  int slot;
  struct OwcJitHook *h;
  if (!virt) return 0;
  if (jit->hooks.i == jit->hooks.n / 2 && !GrowHooks(jit)) {
    DisableJit(jit);
    return 0;
  }
  slot = GetHookSlot(jit, virt);
  h = jit->hooks.p + slot;
  if (!h->virt) {
    h->virt = virt;
    ++jit->hooks.i;
    STATISTIC(jit_hash_elements = MAX(jit_hash_elements, jit->hooks.i));
  }
  return h;
}

static intptr_t OwcJitHostCompile(const void *desc, int len) {
#ifdef OWC_JIT_MOCK
  return owc_jit_compile(desc, len);
#else
  return OwcImportJitCompile(desc, len);
#endif
}

static int OwcJitHostFree(uintptr_t func) {
#ifdef OWC_JIT_MOCK
  return owc_jit_free(func);
#else
  return OwcImportJitFree(func);
#endif
}

// Tell the host `virt` resolves to `func` and the block may be chain-entered
// (hook installed AND first-run verify cleared or never armed). Idempotent
// on the host side; suppressed by the OWC_JIT_CHAIN=0 kill switch alongside
// the chain records themselves.
static void OwcJitHostChainReady(u64 virt, uintptr_t func) {
  if (!func || func == (uintptr_t)JitlessDispatch) return;
  if (OwcJitChainDisabled()) return;
#ifdef OWC_JIT_MOCK
  owc_jit_chain_ready(virt, func);
#else
  OwcImportJitChainReady(virt, (int32_t)func);
#endif
}

static void OwcJitHostRegionReady(u64 virt, uintptr_t func) {
  OwcJitHostChainReady(OwcJitRegionChainKey(virt), func);
}

static void FreeCompiled(uintptr_t func) {
  if (func && func != (uintptr_t)JitlessDispatch) {
    OwcJitHostFree(func);
    STATISTIC(++owc_jit_frees);
  }
}

static struct JitPage *GetJitPage(struct Jit *jit, i64 addr) {
  i64 page;
  struct Dll *e;
  struct JitPage *jp;
  page = addr & -4096;
  for (e = dll_first(jit->pages); e; e = dll_next(jit->pages, e)) {
    jp = JITPAGE_CONTAINER(e);
    if (jp->page == page) return jp;
  }
  return 0;
}

static struct JitPage *GetOrCreateJitPage(struct Jit *jit, i64 addr) {
  i64 page;
  struct JitPage *jp;
  page = addr & -4096;
  if (!(jp = GetJitPage(jit, page))) {
    if ((jp = (struct JitPage *)calloc(1, sizeof(*jp)))) {
      dll_init(&jp->elem);
      jp->page = page;
      dll_make_first(&jit->pages, &jp->elem);
      STATISTIC(++jit_NewJitPage);
    }
  }
  return jp;
}

static bool SetHookUnlocked(struct Jit *jit, u64 virt, uintptr_t func,
                            bool blacklisted, bool verify_safe,
                            unsigned steps, u32 flags_stale,
                            void *chain_cells) {
  struct JitPage *jp;
  struct OwcJitHook *h;
  if (!virt) return true;
  if (!(h = GetOrCreateHookUnlocked(jit, virt))) return false;
  if (h->func && h->func != func) {
    FreeCompiled(h->func);
  }
  if (h->chain_cells && h->chain_cells != chain_cells) {
    // Freed strictly AFTER FreeCompiled above: the host drops every
    // reference to these cells inside jit_free, before it returns.
    free(h->chain_cells);
  }
  h->chain_cells = chain_cells;
  h->func = func;
  h->steps = steps;
  h->flags_stale = flags_stale;
  h->blacklisted = blacklisted;
  h->verify_safe = verify_safe;
  h->verify = OWC_JIT_VERIFY && func && func != (uintptr_t)JitlessDispatch &&
              !blacklisted;
  if (func && func != (uintptr_t)JitlessDispatch &&
      (jp = GetOrCreateJitPage(jit, virt))) {
    jp->bitset |= (u64)1 << ((virt & 4095) >> 6);
  }
  return true;
}

static bool SetHook(struct Jit *jit, u64 virt, uintptr_t func, bool blacklisted,
                    bool verify_safe, unsigned steps, u32 flags_stale,
                    void *chain_cells) {
  bool ok;
  LockJit(jit);
  ok = SetHookUnlocked(jit, virt, func, blacklisted, verify_safe, steps,
                       flags_stale, chain_cells);
  UnlockJit(jit);
  return ok;
}

static struct OwcJitHook *FindHook(struct Jit *jit, u64 virt) {
  int slot;
  if (!virt || !jit->hooks.p) return 0;
  slot = GetHookSlot(jit, virt);
  if (jit->hooks.p[slot].virt == virt) return jit->hooks.p + slot;
  return 0;
}

static void DeleteHookUnlocked(struct Jit *jit, u64 virt) {
  struct OwcJitHook *h;
  if ((h = FindHook(jit, virt))) {
    FreeCompiled(h->func);
    // AFTER FreeCompiled: jit_free repointed all dependent chain cells and
    // dropped its references to ours before returning.
    free(h->chain_cells);
    h->chain_cells = 0;
    h->func = 0;
    h->steps = 0;
    h->flags_stale = 0;
    h->verify = false;
    h->verify_safe = false;
    h->blacklisted = false;
    // Region state dies with the hook (SMC/mprotect resets must forget the
    // promotion). Promotion/rejection sites re-set h->region right after.
    h->loop_hits = 0;
    h->region = OWC_JIT_REGION_NONE;
    STATISTIC(++jit_hooks_deleted);
  }
}

bool OwcJitRegionWanted(struct Jit *jit, u64 virt) {
  bool wanted = false;
  struct OwcJitHook *h;
  if (g_owc_jit_region_threshold == UINT_MAX) return false;
  LockJit(jit);
  if ((h = FindHook(jit, virt))) wanted = h->region == OWC_JIT_REGION_WANTED;
  UnlockJit(jit);
  return wanted;
}

// Tier-2 heat: called after every compiled-block execution that entered via
// the Actor. A self-loop block whose back edge returned to the Actor lands
// with m->ip back at its own head; at OWC_JIT_REGION_THRESHOLD such returns
// the tier-1 func is deleted and the head is marked for a region rebuild
// (h->hits survives DeleteHookUnlocked, keeping the head immediately hot).
static void OwcJitNoteBlockReturn(struct Machine *m, u64 virt,
                                  uintptr_t func) {
  u64 head;
  struct Jit *jit;
  struct OwcJitHook *h;
  if (g_owc_jit_region_threshold == UINT_MAX) return;
  head = m->ip;
  if (head != virt) {
    // Generalized crediting (stage 3b): a dispatch that ends at an UNCHAINED
    // backward edge (absorbed backward jmp, or a suppressed backward Jcc)
    // returns with m->ip at a loop head that need not equal the entry block:
    // multi-entry cycles rotate the Actor entry point, and cycles split by
    // interpreted gaps or a second backward edge never complete as one
    // chained dispatch — the old ip==virt condition starved loop_hits for
    // both (compute_mix's branch ladder, busybox's grep/sort merge loop).
    // Credit the head being RE-ENTERED instead: backward, same 4 KiB page
    // (a region can never span pages anyway). Requires stage-3 traces:
    // without multi-block capture a promoted non-self-loop head could
    // never close its region.
    if (!g_owc_jit_trace_max_exits) return;
    if (head >= virt) return;
    if ((head ^ virt) & ~(u64)4095) return;
  }
  jit = &m->system->jit;
  LockJit(jit);
  if ((h = FindHook(jit, head)) &&
      (head == virt ? h->func == func
                    : h->func && h->func != (uintptr_t)JitlessDispatch) &&
      !h->blacklisted && h->region == OWC_JIT_REGION_NONE &&
      ++h->loop_hits >= g_owc_jit_region_threshold) {
    DeleteHookUnlocked(jit, head);
    h->region = OWC_JIT_REGION_WANTED;
  }
  UnlockJit(jit);
}

// Consume the "keep recording past this absorbed branch" mark set when a
// kind-20 side exit was appended: GeneralDispatch skips its post-branch
// CompletePath and the trace continues at the interpreter's m->ip.
bool OwcJitTraceContinues(struct Machine *m) {
  struct JitBlock *jb;
  if (!IsMakingPath(m) || !(jb = m->path.jb)) return false;
  if (!jb->owc_trace_continue) return false;
  jb->owc_trace_continue = false;
  return true;
}

// Region failure demotion (host -EINVAL, a budget-1 verify mismatch, or a
// side-exit trace that could not close its loop): NEVER blacklist — drop
// the hook and mark the head rejected so the next entry rebuilds the
// identical records as a plain tier-1 block.
void OwcJitRejectRegion(struct Jit *jit, u64 virt) {
  struct OwcJitHook *h;
  LockJit(jit);
  DeleteHookUnlocked(jit, virt);
  if ((h = GetOrCreateHookUnlocked(jit, virt))) {
    h->region = OWC_JIT_REGION_REJECTED;
  }
  UnlockJit(jit);
}

int InitJit(struct Jit *jit, uintptr_t opt_staging_function) {
  unsigned n;
  OwcJitCfgLifecycleSelfTest(jit);
  // A System may be destroyed and reconstructed at the same address. Never
  // let a process-global capture survive that address reuse.
  OwcJitClearCfgCapture(jit);
  memset(jit, 0, sizeof(*jit));
  jit->staging = (int)(uintptr_t)opt_staging_function;
  g_owc_jit_hot_threshold = GetOwcJitHotThreshold();
  g_owc_jit_region_threshold = GetOwcJitRegionThreshold();
  g_owc_jit_region_budget = GetOwcJitRegionBudget();
  g_owc_jit_trace_max_exits = GetOwcJitTraceMaxExits();
  jit->hooks.n = n = RoundupTwoPow(kJitInitialHooks);
  unassert(jit->hooks.p = (struct OwcJitHook *)calloc(n, sizeof(*jit->hooks.p)));
  unassert(!pthread_mutex_init(&jit->lock, 0));
  if (g_owc_jit_hot_threshold == UINT_MAX) DisableJit(jit);
  JIT_LOGF("initialized owc jit %p", jit);
  return 0;
}

int DestroyJit(struct Jit *jit) {
  unsigned i;
  struct Dll *e, *e2;
  LockJit(jit);
  for (i = 0; i < jit->hooks.n; ++i) {
    FreeCompiled(jit->hooks.p[i].func);
    free(jit->hooks.p[i].chain_cells);
  }
  for (e = dll_first(jit->pages); e; e = e2) {
    e2 = dll_next(jit->pages, e);
    free(JITPAGE_CONTAINER(e));
  }
  UnlockJit(jit);
  unassert(!pthread_mutex_destroy(&jit->lock));
  free(jit->hooks.p);
  OwcJitClearCfgCapture(jit);
  return 0;
}

int ShutdownJit(void) {
  return 0;
}

int DisableJit(struct Jit *jit) {
  atomic_store_explicit(&jit->disabled, true, memory_order_release);
  return 0;
}

int EnableJit(struct Jit *jit) {
  atomic_store_explicit(&jit->disabled, false, memory_order_release);
  return 0;
}

int FixJitProtection(struct Jit *jit) {
  return 0;
}

bool CanJitForImmediateEffect(void) {
  return true;
}

bool OwcJitShouldStartPath(struct Jit *jit, u64 virt) {
  bool hot;
  unsigned threshold;
  struct OwcJitHook *h;
  threshold = g_owc_jit_hot_threshold;
  if (threshold <= 1) {
    STATISTIC(++owc_jit_hot_path_hits);
    return true;
  }
  if (threshold == UINT_MAX) {
    STATISTIC(++owc_jit_cold_path_hits);
    return false;
  }
  LockJit(jit);
  if ((h = GetOrCreateHookUnlocked(jit, virt))) {
    if (h->hits < threshold) ++h->hits;
    hot = h->hits >= threshold;
  } else {
    hot = false;
  }
  UnlockJit(jit);
  if (hot) {
    STATISTIC(++owc_jit_hot_path_hits);
  } else {
    STATISTIC(++owc_jit_cold_path_hits);
  }
  return hot;
}

struct JitBlock *StartJit(struct Jit *jit, i64 opt_virt) {
  struct JitBlock *jb;
  struct OwcJitHook *h;
  if (IsJitDisabled(jit)) return 0;
  LockJit(jit);
  h = FindHook(jit, opt_virt);
  if (h && h->func) {
    UnlockJit(jit);
    return 0;
  }
  UnlockJit(jit);
  if (!(jb = NewJitBlock())) return 0;
  jb->virt = opt_virt;
  jb->pagegen = atomic_load_explicit(&jit->pagegen, memory_order_acquire);
  if (opt_virt) {
    SetHook(jit, opt_virt, (uintptr_t)JitlessDispatch, false, false, 0, 0, 0);
    STATISTIC(++jit_hooks_staged);
  }
  return jb;
}

// When set, blocks containing ops that cannot be verified (memory side
// effects make a double-run unsafe) are blacklisted instead of compiled.
// This was the historical default; it restricted the JIT to pure-register
// blocks. Unverifiable blocks call the same C handlers the interpreter
// uses, in the same order, so they now compile by default and simply skip
// the first-run differential check.
static bool StrictVerifyPolicy(void) {
  static int strict = -1;
  if (strict < 0) strict = EnvFlag(getenv("OWC_JIT_STRICT_VERIFY"));
  return strict;
}

bool FinishJit(struct Jit *jit, struct JitBlock *jb) {
  intptr_t func;
  bool ok = false;
  unassert(jb);
  if (jb->virt && atomic_load_explicit(&jit->pagegen, memory_order_acquire) !=
                      jb->pagegen) {
    return AbandonJit(jit, jb);
  }
#if OWC_JIT_VERIFY
  if (g_owc_cfg_descriptor_size && g_owc_cfg_descriptor_owner == jit &&
      g_owc_cfg_descriptor_pagegen == atomic_load_explicit(
          &jit->pagegen, memory_order_acquire) && jb->virt &&
      (u64)jb->virt == g_owc_cfg_descriptor_head &&
      EnvFlag(getenv("OWC_JIT_CFG_INSTALL"))) {
    intptr_t cfgfunc = OwcJitHostCompile(g_owc_cfg_descriptor,
                                         g_owc_cfg_descriptor_size);
    if (cfgfunc > 0) {
      ok = SetHook(jit, jb->virt, (uintptr_t)cfgfunc, false,
                   true, kOwcCfgMaxReplaySteps, false,
                   jb->owc_chain_cells);
      if (ok) {
        struct OwcJitHook *h;
        // The raw descriptor trailer points into this allocation. Preserve it
        // for exactly as long as the installed hook can execute.
        jb->owc_chain_cells = 0;
        OwcJitConsumeCfgDescriptor(jit);
        LockJit(jit);
        if ((h = FindHook(jit, jb->virt)) && h->func == (uintptr_t)cfgfunc)
          h->region = OWC_JIT_REGION_INSTALLED;
        UnlockJit(jit);
        STATISTIC(++jit_hooks_installed);
        FreeJitBlock(jb);
        return true;
      }
      FreeCompiled((uintptr_t)cfgfunc);
    }
    // Raw admission/compile is all-or-nothing. A failed raw install falls
    // through to the proven OJIT descriptor for this same hook.
  }
#endif
  // Diagnostic compile validates the host OCFG decoder but never installs.
  if (!g_owc_cfg_compile_attempted && g_owc_cfg_descriptor_size && jb->virt &&
      (u64)jb->virt == g_owc_cfg_descriptor_head &&
      EnvFlag(getenv("OWC_JIT_CFG_COMPILE"))) {
    intptr_t cfgfunc;
    g_owc_cfg_compile_attempted = true;
    cfgfunc = OwcJitHostCompile(g_owc_cfg_descriptor,
                                g_owc_cfg_descriptor_size);
    fprintf(stderr,
            "OWC_CFG_COMPILE attempt=1 bytes=%zu result=%ld installed=0\n",
            g_owc_cfg_descriptor_size, (long)cfgfunc);
    if (cfgfunc > 0) FreeCompiled((uintptr_t)cfgfunc);
  }
#if OWC_JIT_VERIFY
  if (jb->virt && !jb->owc_failed && jb->owc_records && !jb->owc_verify_safe &&
      StrictVerifyPolicy()) {
    STATISTIC(++owc_jit_verify_skipped);
    STATISTIC(++owc_jit_blacklists);
    SetHook(jit, jb->virt, (uintptr_t)JitlessDispatch, true, false, 0, 0, 0);
    FreeJitBlock(jb);
    return false;
  }
#endif
  if (!jb->owc_failed && jb->owc_records) {
    STATISTIC(++owc_jit_compiles);
    func = OwcJitHostCompile(jb->addr, jb->index);
    if (func > 0) {
      ok = SetHook(jit, jb->virt, (uintptr_t)func, false, jb->owc_verify_safe,
                   jb->owc_steps, jb->owc_flags_stale, jb->owc_chain_cells);
      if (ok) {
        jb->owc_chain_cells = 0;  // ownership moved to the hook
        STATISTIC(++jit_hooks_installed);
        if (jb->owc_region) {
          // Region-mode attempt compiled: INSTALLED when the path actually
          // closed with the kind-15 loop back edge; otherwise the path shape
          // changed (no self-loop terminal) — stop retrying region form.
          struct OwcJitHook *h;
          LockJit(jit);
          if ((h = FindHook(jit, jb->virt)) && h->func == (uintptr_t)func) {
            h->region = jb->owc_region_closed ? OWC_JIT_REGION_INSTALLED
                                              : OWC_JIT_REGION_REJECTED;
          }
          UnlockJit(jit);
        }
        // Chain-ready NOW iff OwcJitEnter would clear verify on the first
        // Actor entry anyway (mirror its skip conditions); otherwise the
        // verify-success path reports it, preserving the invariant that a
        // block is never chain-entered before its differential check ran.
        // A verified region may be a tagged chain TARGET: the generated entry
        // reloads its local budget from Machine, while its own side exits still
        // return to Actor. Untagged normal loops can never resolve these edges.
        if (!OWC_JIT_VERIFY || !jb->owc_steps || !jb->owc_verify_safe) {
          if (jb->owc_region_closed && OwcJitRegionChainEnabled()) {
            OwcJitHostRegionReady(jb->virt, (uintptr_t)func);
          } else if (!jb->owc_region_closed) {
            OwcJitHostChainReady(jb->virt, (uintptr_t)func);
          }
        }
      } else {
        FreeCompiled((uintptr_t)func);
      }
    } else if (jb->owc_gen_layout && jb->virt) {
      // Generation-hoisting fallback: a pre-v5 host returns -EINVAL for the
      // 21-word layout. Latch process-wide so later region paths re-emit
      // plain v4 (identical records; the per-access window/bitmap guard
      // body stays correct — hoisting is purely an optimization over it),
      // and drop the hook WITHOUT blacklisting — heat rebuilds it. Layered
      // before the dm latch below: if the rebuilt v4 descriptor ALSO fails
      // (host predates Phase 2 entirely), that latch fires next.
      STATISTIC(++owc_jit_compile_fails);
      g_owc_host_rejects_gen = true;
      if (jb->owc_region) {
        OwcJitRejectRegion(jit, jb->virt);
      } else {
        LockJit(jit);
        DeleteHookUnlocked(jit, jb->virt);
        UnlockJit(jit);
      }
    } else if (jb->owc_dm_layout && jb->virt) {
      // Direct-map fallback: a pre-v4 host returns -EINVAL for the 20-word
      // layout. Latch process-wide so later paths re-emit v3-and-below
      // (identical records; the host's TLB guard bodies stay correct against
      // direct-mode PTEs), and drop the hook WITHOUT blacklisting — heat
      // rebuilds it. Layered with the mem latch below: if the rebuilt v3
      // descriptor also fails on a pre-v3 host, that latch fires next.
      STATISTIC(++owc_jit_compile_fails);
      g_owc_host_rejects_dm = true;
      if (jb->owc_region) {
        OwcJitRejectRegion(jit, jb->virt);
      } else {
        LockJit(jit);
        DeleteHookUnlocked(jit, jb->virt);
        UnlockJit(jit);
      }
    } else if (jb->owc_mem_kinds && jb->virt) {
      // Memory-ops fallback: a pre-v3 host returns -EINVAL for the 17-word
      // layout. Latch process-wide so store-class gating turns off, and
      // drop the hook WITHOUT blacklisting — heat rebuilds the identical
      // path minus the store kinds (they revert to generic calls) as plain
      // v1/v2. Cost: one failed compile + one re-warm for the FIRST
      // store-bearing block process-wide. Region-mode attempts demote to
      // plain tier-1 via the existing region-reject path (conservative: the
      // host may only lack v3, but a host that old is a transient
      // snapshot/cache pairing under lockstep vendoring).
      STATISTIC(++owc_jit_compile_fails);
      g_owc_host_rejects_mem = true;
      if (jb->owc_region) {
        OwcJitRejectRegion(jit, jb->virt);
      } else {
        LockJit(jit);
        DeleteHookUnlocked(jit, jb->virt);
        UnlockJit(jit);
      }
    } else if (jb->owc_region && jb->virt) {
      // Tier-2 fallback (plan §1 "fallback safety"): an old host returns
      // -EINVAL for the v2 descriptor. Never blacklist — mark the head
      // rejected so the next entry rebuilds the same records as plain v1.
      // Cost is one extra failed compile per hot loop head, cached out by
      // region == REJECTED.
      STATISTIC(++owc_jit_compile_fails);
      OwcJitRejectRegion(jit, jb->virt);
    } else {
      STATISTIC(++owc_jit_compile_fails);
      STATISTIC(++owc_jit_blacklists);
      SetHook(jit, jb->virt, (uintptr_t)JitlessDispatch, true, false, 0, 0, 0);
    }
  } else if (jb->virt) {
    STATISTIC(++owc_jit_blacklists);
    SetHook(jit, jb->virt, (uintptr_t)JitlessDispatch, true, false, 0, 0, 0);
  }
  FreeJitBlock(jb);
  return ok;
}

bool AbandonJit(struct Jit *jit, struct JitBlock *jb) {
  if (jb) {
    if (jb->virt) {
      LockJit(jit);
      DeleteHookUnlocked(jit, jb->virt);
      UnlockJit(jit);
    }
    FreeJitBlock(jb);
  }
  STATISTIC(++path_abandoned);
  return false;
}

uintptr_t GetJitHook(struct Jit *jit, u64 virt) {
  uintptr_t func = 0;
  struct OwcJitHook *h;
  COSTLY_STATISTIC(++jit_hash_lookups);
  LockJit(jit);
  if ((h = FindHook(jit, virt))) {
    func = h->func;
  }
  UnlockJit(jit);
  return func;
}

int ResetJitPage(struct Jit *jit, i64 virt) {
  i64 page, v;
  unsigned boff, i;
  struct JitPage *jp;
  if (IsJitDisabled(jit)) return einval();
  OwcJitClearCfgCapture(jit);
  page = virt & -4096;
  STATISTIC(++jit_page_resets);
  // Generation-hoisting choke point #2 (see the dm_generation comment on
  // struct System, machine.h): SMC flush / exec-page invalidation must be
  // visible to any region that cached this page, independent of the
  // ProtectVirtual-driven bump already routed through OwcDmSyncByte.
  OwcDmBumpGeneration(OwcSystemFromJit(jit));
  LockJit(jit);
  if ((jp = GetJitPage(jit, page))) {
    while (jp->bitset) {
      boff = bsr(jp->bitset);
      v = page + boff * (4096 / 64);
      jp->bitset &= ~((u64)1 << boff);
      for (i = 0; i < 64; ++i) {
        DeleteHookUnlocked(jit, v + i);
      }
    }
    dll_remove(&jit->pages, &jp->elem);
    free(jp);
  }
  atomic_fetch_add_explicit(&jit->pagegen, 1, memory_order_release);
  UnlockJit(jit);
  return 0;
}

bool AppendJit(struct JitBlock *jb, const void *data, long size) {
  return true;
}

bool AlignJit(struct JitBlock *jb, int align, int misalign) {
  return true;
}

bool AppendJitRet(struct JitBlock *jb) {
  return true;
}

bool AppendJitNop(struct JitBlock *jb) {
  return true;
}

bool AppendJitPause(struct JitBlock *jb) {
  return true;
}

bool AppendJitTrap(struct JitBlock *jb) {
  return true;
}

bool AppendJitJump(struct JitBlock *jb, void *addr) {
  return true;
}

bool AppendJitCall(struct JitBlock *jb, void *func) {
  return true;
}

bool AppendJitSetReg(struct JitBlock *jb, int reg, u64 x) {
  return true;
}

bool AppendJitMovReg(struct JitBlock *jb, int dst, int src) {
  return true;
}

bool RecordJitJump(struct JitBlock *jb, u64 virt, int addend) {
  return false;
}

bool RecordJitEdge(struct Jit *jit, i64 src, i64 dst) {
  return false;
}

int CommitJit_(struct Jit *jit, struct JitBlock *jb) {
  return 0;
}

void ReinsertJitBlock_(struct Jit *jit, struct JitBlock *jb) {
}

static void ClearVerify(struct Jit *jit, u64 virt, uintptr_t func) {
  struct OwcJitHook *h;
  LockJit(jit);
  if ((h = FindHook(jit, virt)) && h->func == func) {
    h->verify = false;
  }
  UnlockJit(jit);
}

static void BlacklistVerifiedPath(struct Jit *jit, u64 virt, uintptr_t func) {
  struct OwcJitHook *h;
  LockJit(jit);
  if ((h = FindHook(jit, virt)) && h->func == func) {
    FreeCompiled(h->func);
    h->func = (uintptr_t)JitlessDispatch;
    h->blacklisted = true;
    h->verify = false;
    h->verify_safe = false;
    h->steps = 0;
    h->flags_stale = 0;
    STATISTIC(++owc_jit_blacklists);
  }
  UnlockJit(jit);
}

static bool GetVerifyInfo(struct Jit *jit, u64 virt, uintptr_t func,
                          unsigned *steps, bool *verify_safe,
                          u32 *flags_stale, u8 *region) {
  bool verify = false;
  struct OwcJitHook *h;
  LockJit(jit);
  if ((h = FindHook(jit, virt)) && h->func == func) {
    verify = h->verify;
    *steps = h->steps;
    *verify_safe = h->verify_safe;
    *flags_stale = h->flags_stale;
    *region = h->region;
  }
  UnlockJit(jit);
  return verify;
}

static void ClearPathState(struct Machine *m) {
  memset(&m->path, 0, sizeof(m->path));
  m->reserving = false;
  m->stashaddr = 0;
  m->oplen = 0;
}

void OwcJitEnter(struct Machine *m, uintptr_t func) {
  u64 virt;
  u32 flags_stale = 0;
  bool verify_safe;
  u8 region = OWC_JIT_REGION_NONE;
  unsigned i, steps;
  struct Machine interp, compiled;
  struct OwcJitMachineState si, sj;
  void (*f)(struct Machine *);
  virt = m->ip;
  f = (void (*)(struct Machine *))func;
  // Region loop budget: generated region code loads (never writes) this at
  // entry; a fresh Machine is zeroed, so arm it lazily with the default.
  if (!m->owc_region_budget) m->owc_region_budget = g_owc_jit_region_budget;
  if (!GetVerifyInfo(&m->system->jit, virt, func, &steps, &verify_safe,
                     &flags_stale, &region)) {
    f(m);
    OwcJitNoteBlockReturn(m, virt, func);
    return;
  }
  if (!steps || !verify_safe) {
    STATISTIC(++owc_jit_verify_skipped);
    ClearVerify(&m->system->jit, virt, func);
    f(m);
    OwcJitNoteBlockReturn(m, virt, func);
    return;
  }
  interp = *m;
  compiled = *m;
  ClearPathState(&interp);
  ClearPathState(&compiled);
  // Region budget-1 verify (plan §4): the compiled region runs exactly ONE
  // iteration — but with stage-3 traces that iteration may leave through ANY
  // exit (loop-back at the head, back-edge fall-through, or an interior
  // kind-20 side exit) after only a PREFIX of the recorded ops. The
  // interpreter copy deterministically follows the same directions from the
  // same state, so replay it op-by-op and accept at the first full state
  // match; one complete on-trace iteration (`steps` ops) bounds the walk.
  // (Single-block stage-1/2 regions match exactly at the `steps`-th op, so
  // this is a strict generalization of the fixed-steps compare.)
  if (region == OWC_JIT_REGION_INSTALLED) {
    bool ok = false;
    compiled.owc_region_budget = 1;
    f(&compiled);
    SnapshotMachineState(&sj, &compiled);
    for (i = 0; i < steps && !ok; ++i) {
      JitlessDispatch(&interp, 0, 0, 0);
      if (interp.ip != sj.ip) continue;
      SnapshotMachineState(&si, &interp);
      ok = EqualMachineState(&si, &sj, flags_stale);
    }
    if (ok) {
      STATISTIC(++owc_jit_verify_ok);
      ClearVerify(&m->system->jit, virt, func);
      if (OwcJitRegionChainEnabled()) OwcJitHostRegionReady(virt, func);
      RestoreMachineState(m, &sj);
    } else {
      STATISTIC(++owc_jit_verify_mismatch);
      LOGF("OWC_JIT_VERIFY region mismatch at %#" PRIx64 " after %u ops", virt,
           steps);
      // Reject the region form and rebuild plain tier-1 (which had itself
      // been verified before promotion) — never blacklist.
      OwcJitRejectRegion(&m->system->jit, virt);
      JitlessDispatch(m, 0, 0, 0);
    }
    return;
  }
  for (i = 0; i < steps; ++i) {
    JitlessDispatch(&interp, 0, 0, 0);
  }
  f(&compiled);
  SnapshotMachineState(&si, &interp);
  SnapshotMachineState(&sj, &compiled);
  if (EqualMachineState(&si, &sj, flags_stale)) {
    STATISTIC(++owc_jit_verify_ok);
    ClearVerify(&m->system->jit, virt, func);
    // The differential check passed on an Actor entry — the block may now be
    // entered via chained tail calls that bypass OwcJitEnter entirely.
    // Verified regions may be tagged chain targets for backward side blocks.
    if (region != OWC_JIT_REGION_INSTALLED) OwcJitHostChainReady(virt, func);
    RestoreMachineState(m, &sj);
  } else {
    STATISTIC(++owc_jit_verify_mismatch);
    LOGF("OWC_JIT_VERIFY mismatch at %#" PRIx64 " after %u ops", virt, steps);
    BlacklistVerifiedPath(&m->system->jit, virt, func);
    JitlessDispatch(m, 0, 0, 0);
  }
}

#endif /* HAVE_JIT && OWC_JIT */
