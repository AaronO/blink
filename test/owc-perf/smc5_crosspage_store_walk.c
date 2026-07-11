/* smc5_crosspage_store_walk — cross-page / straddle / store-into-code oracle
 * for the guarded-TLB store lowering (OJIT kind 22).
 *
 * Layout: two adjacent mmapped pages. Page A is RW data (XD set — its hot
 * stores are eligible for the INLINE fast path); page B is RWX and holds a
 * small function g (`mov $imm32,%eax ; ret`) at B+128. Every round, a hot
 * loop:
 *   1. walks 8-byte stores across A (inline fast path, page-crossing walk),
 *   2. performs an 8-byte store at A+4092 that STRADDLES the A→B boundary
 *      (same-page guard must refuse it; the helper takes the stash +
 *      CommitStash-at-EndOp path),
 *   3. stores a new imm32 into g's immediate on the code page B (XD clear:
 *      must take the helper and run the SMC enqueue/flush protocol),
 *   4. calls g() — which must observe THIS round's immediate — and folds
 *      everything into a running checksum.
 *
 * Run at OWC_JIT_HOT_THRESHOLD=1 and again with OWC_JIT_REGION_THRESHOLD=1;
 * output must be byte-identical to BLINK_NODE_HARNESS_JIT=0.
 *
 * Build (same as tight_loop.c / compute_mix.c):
 *   zig cc -target x86_64-linux-musl -O2 -static \
 *     -o o/perf/smc5_crosspage_store_walk test/owc-perf/smc5_crosspage_store_walk.c
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

typedef uint32_t fn_u32_void(void);

static uint64_t mix(uint64_t h, uint64_t v) {
  h ^= v;
  h *= 0x9e3779b97f4a7c15ull;
  h ^= h >> 29;
  return h;
}

int main(void) {
  unsigned char *a = (unsigned char *)mmap(
      0, 8192, PROT_READ | PROT_WRITE | PROT_EXEC,
      MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
  if (a == MAP_FAILED) return 1;
  unsigned char *b = a + 4096;
  /* Page A becomes plain RW data (XD set): its stores may inline. */
  if (mprotect(a, 4096, PROT_READ | PROT_WRITE)) return 2;

  /* g at B+128: mov $0,%eax ; ret (imm32 at B+129). */
  unsigned char *g = b + 128;
  volatile uint32_t *gimm = (volatile uint32_t *)(b + 129);
  g[0] = 0xb8;
  memcpy(g + 1, "\0\0\0\0", 4);
  g[5] = 0xc3;

  uint64_t acc = 0;
  for (uint32_t r = 0; r < 400; r++) {
    /* 1. data walk on page A: hot inline stores. */
    for (uint32_t i = 0; i < 64; i++) {
      *(volatile uint64_t *)(a + 512 + i * 8) =
          (uint64_t)r * 0x100000001ull + i;
    }
    /* 2. straddling 8-byte store across the A→B page boundary. */
    *(volatile uint64_t *)(a + 4092) = ((uint64_t)r << 32) | 0xdeadbeefu;
    /* 3. rewrite g's immediate on the executable page. */
    *gimm = r + 7;
    /* 4. execute the rewritten function; must see THIS round's imm. */
    uint32_t v = ((fn_u32_void *)g)();
    uint64_t sum = v;
    for (uint32_t i = 0; i < 64; i += 9) {
      sum += *(volatile uint64_t *)(a + 512 + i * 8);
    }
    sum += *(volatile uint64_t *)(a + 4092);
    sum += *(volatile uint32_t *)(b + 0); /* B's data prefix (straddle tail) */
    acc = mix(acc, sum);
    if (v != r + 7) {
      printf("smc5 STALE round=%u got=%u\n", r, v);
      return 3;
    }
  }
  printf("smc5 acc=%llx\n", (unsigned long long)acc);
  if (munmap(a, 8192)) return 4;
  return 0;
}
