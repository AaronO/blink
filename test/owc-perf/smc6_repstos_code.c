/* smc6_repstos_code — SMC oracle for the REP MOVS/STOS bulk lowering
 * (OJIT kind 28): bulk string stores whose DESTINATION is an executable
 * (RWX, XD-clear) code page, followed immediately by execution of the
 * patched bytes.
 *
 * The kind-28 fast path lowers `rep movsb`/`rep stosb` to wasm bulk-memory
 * ops (memory.copy / memory.fill) against the direct-map window. Just like
 * the scalar kind-22 store (smc4), a bulk store that lands on an executable
 * page MUST NOT take the inline fast path silently: it has to either refuse
 * (carried helper performs the AddPageToSmcQueue → attention → flush →
 * ResetJitPage protocol) or perform the same enqueue itself. A lowering
 * that fills/copies the bytes but skips the SMC protocol leaves a stale
 * translation for g() and the self-checks below fail with old immediates.
 *
 * Part A (rep stosb): fill g's imm32 with a repeated byte, call g(); the
 *   return value must be the byte replicated 4x. Every iteration changes
 *   the byte, so any staleness is caught on the next call.
 * Part B (rep movsb): copy a freshly built template `mov $imm32,%eax; ret`
 *   (imm = iteration counter) over g, call g(); must observe the new imm.
 * Part C (bulk carpet): rep stosb 0xc3 (RET) over a 128-byte span that was
 *   previously INT3 (0xcc), then call into the middle of the span; reaching
 *   the RET at all proves the flush (a stale INT3 translation traps).
 *
 * Run at OWC_JIT_HOT_THRESHOLD=1 (and OWC_JIT_REGION_THRESHOLD=1) in both
 * OWC_DIRECT_MAP modes; output must be byte-identical to
 * BLINK_NODE_HARNESS_JIT=0.
 *
 * Build (same as smc4):
 *   zig cc -target x86_64-linux-musl -O2 -static \
 *     -o o/perf/smc6_repstos_code test/owc-perf/smc6_repstos_code.c
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

static void rep_stosb(void *d, unsigned char v, unsigned long n) {
  __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(v) : "memory");
}

static void rep_movsb(void *d, const void *s, unsigned long n) {
  __asm__ volatile("rep movsb"
                   : "+D"(d), "+S"(s), "+c"(n)
                   :
                   : "memory");
}

typedef uint32_t fn_u32_void(void);

int main(void) {
  unsigned char *p = (unsigned char *)mmap(
      0, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
      MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
  if (p == MAP_FAILED) return 1;

  /* g at p+256: mov $imm32,%eax ; ret (imm32 at p+257). */
  unsigned char *g = p + 256;
  unsigned char *gimm = p + 257;
  g[0] = 0xb8; /* mov $imm32,%eax */
  memset(gimm, 0, 4);
  g[5] = 0xc3; /* ret */

  uint64_t checksum = 0;
  int iters = 300;

  /* Part A: rep stosb patches the immediate, g() must see it. */
  for (int it = 1; it <= iters; it++) {
    unsigned char b = (unsigned char)(it & 0xff);
    rep_stosb(gimm, b, 4);
    uint32_t got = ((fn_u32_void *)g)();
    uint32_t want = 0x01010101u * b;
    if (got != want) {
      printf("smc6 A stale it=%d got=%08x want=%08x\n", it, got, want);
      return 2;
    }
    checksum += got;
  }

  /* Part B: rep movsb copies a whole fresh function body over g. */
  unsigned char tmpl[6];
  for (int it = 1; it <= iters; it++) {
    uint32_t imm = 0x5a000000u + (uint32_t)it;
    tmpl[0] = 0xb8;
    memcpy(tmpl + 1, &imm, 4);
    tmpl[5] = 0xc3;
    rep_movsb(g, tmpl, 6);
    uint32_t got = ((fn_u32_void *)g)();
    if (got != imm) {
      printf("smc6 B stale it=%d got=%08x want=%08x\n", it, got, imm);
      return 3;
    }
    checksum += got;
  }

  /* Part C: carpet a 128-byte span with INT3, execute-after-refill.
   * First fill with RET and call once (warms a translation for the page),
   * then refill with INT3-then-RET-carpet each iteration. */
  unsigned char *span = p + 1024;
  rep_stosb(span, 0xc3, 128);
  ((fn_u32_void *)(span + 64))(); /* warm: immediate RET */
  for (int it = 0; it < 50; it++) {
    rep_stosb(span, 0xcc, 128); /* would trap if executed stale-free */
    rep_stosb(span, 0xc3, 128); /* carpet back to RET */
    ((fn_u32_void *)(span + 64))(); /* must hit a fresh RET translation */
    checksum += 0xc3;
  }

  printf("smc6 checksum=%llu\n", (unsigned long long)checksum);
  if (munmap(p, 4096)) return 4;
  return 0;
}
