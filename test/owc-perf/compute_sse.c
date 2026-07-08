#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <emmintrin.h>

static volatile uint64_t g_u64;
static volatile double g_f64;

static uint64_t rotl64(uint64_t x, int n) {
  return (x << n) | (x >> (64 - n));
}

int main(int argc, char **argv) {
  uint64_t x = 0x123456789abcdef0ull;
  uint64_t y = 0xfedcba9876543210ull;
  int rounds = argc > 1 ? atoi(argv[1]) : 4000000;
  __m128d a = _mm_set_pd(1.25, 2.5);
  __m128d b = _mm_set_pd(3.75, 4.5);
  __m128d c = _mm_set1_pd(0.000001);
  for (int i = 0; i < rounds; ++i) {
    x += 0x9e3779b97f4a7c15ull + (uint64_t)i;
    y ^= rotl64(x, 17);
    x ^= y >> 11;
    a = _mm_add_pd(a, b);
    b = _mm_mul_pd(_mm_add_pd(b, c), _mm_set1_pd(1.0000001));
    if ((i & 31) == 0) a = _mm_shuffle_pd(a, b, 1);
  }
  double out[2];
  _mm_storeu_pd(out, _mm_add_pd(a, b));
  g_u64 = x ^ y;
  g_f64 = out[0] + out[1];
  printf("compute_sse u=%llu f=%.3f\n", (unsigned long long)g_u64, g_f64);
  return g_u64 == 0 || g_f64 == 0.0;
}
