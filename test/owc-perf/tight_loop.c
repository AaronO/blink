/* Tight self-loop microfixture for the tier-2 region JIT: a small
 * register-only loop body ending in one conditional branch back to the
 * head — the shape stage-1 single-block regions target (cached GPR locals
 * + IP sinking; the loop-closing cmp stays a generic helper call until
 * stage-2 lazy flags land).
 *
 * Deterministic output for a given iteration count; exit 0 iff nonzero.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
  uint64_t n = argc > 1 ? strtoull(argv[1], 0, 0) : 50000000ull;
  uint64_t a = 1, b = 2;
  for (uint64_t i = 0; i < n; i++) {
    a = a * 3 + b;
    b ^= a >> 7;
  }
  printf("tight_loop a=%llu b=%llu\n", (unsigned long long)a,
         (unsigned long long)b);
  return a == 0;
}
