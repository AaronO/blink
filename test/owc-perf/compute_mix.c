/* Broad CPU-bound benchmark fixture with a mixed instruction profile:
 * integer ALU, data-dependent branches, pointer chasing over a 1MiB
 * working set, block memory moves, and small function calls.
 *
 * Deliberately portable C (no SIMD intrinsics) so the same source can be
 * compiled for x86_64-linux-musl (run under blink) AND for the host CPU,
 * giving a true host-native baseline for total emulation overhead.
 *
 * Output is deterministic for a given round count; exit code 0 iff the
 * checksum is nonzero.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RING_WORDS (131072u) /* 1MiB of u64 — larger than guest TLB reach */
#define BUF_BYTES (4096u)

static uint64_t g_state = 0x9e3779b97f4a7c15ull;

static uint64_t next_rand(void) {
  uint64_t x = g_state;
  x ^= x << 13;
  x ^= x >> 7;
  x ^= x << 17;
  g_state = x;
  return x;
}

static uint32_t mix_int(uint32_t a, uint32_t b) {
  a += b;
  a ^= a >> 16;
  a *= 0x7feb352dU;
  a ^= a >> 15;
  a *= 0x846ca68bU;
  a ^= a >> 16;
  return a;
}

static uint64_t branch_heavy(uint64_t seed, int iters) {
  uint64_t acc = seed;
  for (int i = 0; i < iters; ++i) {
    uint64_t r = acc * 6364136223846793005ull + 1442695040888963407ull;
    if (r & 1) {
      acc += r >> 33;
    } else if (r & 2) {
      acc ^= r >> 17;
    } else if (r & 4) {
      acc -= r >> 21;
    } else {
      acc = (acc << 7) | (acc >> 57);
    }
    if ((r % 7u) == 3u) acc += i;
  }
  return acc;
}

int main(int argc, char **argv) {
  int rounds = argc > 1 ? atoi(argv[1]) : 400;
  uint64_t *ring = malloc(RING_WORDS * sizeof(uint64_t));
  uint32_t *chase = malloc(RING_WORDS * sizeof(uint32_t));
  unsigned char *src = malloc(BUF_BYTES);
  unsigned char *dst = malloc(BUF_BYTES);
  if (!ring || !chase || !src || !dst) return 2;

  for (uint32_t i = 0; i < RING_WORDS; ++i) {
    ring[i] = next_rand();
    chase[i] = i;
  }
  /* Fisher-Yates shuffle → a single random permutation cycle to defeat
   * hardware prefetching and stress address translation. */
  for (uint32_t i = RING_WORDS - 1; i > 0; --i) {
    uint32_t j = (uint32_t)(next_rand() % (i + 1));
    uint32_t t = chase[i];
    chase[i] = chase[j];
    chase[j] = t;
  }
  for (uint32_t i = 0; i < BUF_BYTES; ++i) src[i] = (unsigned char)next_rand();

  uint64_t sum = 0;
  uint32_t pos = 0;
  uint32_t h = 0x811c9dc5U;
  for (int r = 0; r < rounds; ++r) {
    /* integer ALU + branches */
    sum ^= branch_heavy(sum + (uint64_t)r, 2000);
    /* pointer chase: 4096 dependent loads through the permutation */
    for (int i = 0; i < 4096; ++i) {
      pos = chase[pos];
      sum += ring[pos];
    }
    /* block memory ops + byte-wise hashing */
    memcpy(dst, src, BUF_BYTES);
    dst[(r * 97) % BUF_BYTES] ^= (unsigned char)r;
    for (uint32_t i = 0; i < BUF_BYTES; i += 4) {
      h = mix_int(h, (uint32_t)dst[i] | ((uint32_t)dst[i + 1] << 8) |
                         ((uint32_t)dst[i + 2] << 16) |
                         ((uint32_t)dst[i + 3] << 24));
    }
    sum ^= h;
  }

  printf("compute_mix sum=%llu h=%lu\n", (unsigned long long)sum,
         (unsigned long)h);
  free(ring);
  free(chase);
  free(src);
  free(dst);
  return sum == 0;
}
