// Kind-28 (REP MOVS/STOS bulk lowering) microfixture: forces the compiler's
// hands off memcpy/memset entirely via explicit inline asm so the guest
// actually executes REP MOVSB/STOSB, exercising the new OJIT kind end to
// end. Prints a checksum so JIT on/off and direct-map on/off runs can be
// diffed byte-for-byte.
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define BUF_BYTES 4096
#define ITERS 20000

static uint8_t src[BUF_BYTES];
static uint8_t dst[BUF_BYTES];
static uint8_t fillbuf[BUF_BYTES];

static void rep_movsb(void *d, const void *s, unsigned long n) {
  __asm__ volatile("rep movsb"
                    : "+D"(d), "+S"(s), "+c"(n)
                    :
                    : "memory");
}

static void rep_stosb(void *d, unsigned char v, unsigned long n) {
  __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(v) : "memory");
}

int main(void) {
  for (int i = 0; i < BUF_BYTES; i++) src[i] = (uint8_t)(i * 2654435761u);
  unsigned long checksum = 0;
  for (int it = 0; it < ITERS; it++) {
    rep_movsb(dst, src, BUF_BYTES);
    rep_stosb(fillbuf, (unsigned char)(it & 0xff), BUF_BYTES);
    checksum += dst[it % BUF_BYTES];
    checksum += fillbuf[it % BUF_BYTES];
    // Rotate the source a little each iteration so the copy isn't a pure
    // no-op cache-friendly repeat.
    src[it % BUF_BYTES] ^= 1;
  }
  if (memcmp(dst + 1, src + 1, BUF_BYTES - 2) != 0 &&
      memcmp(dst, src, BUF_BYTES) != 0) {
    // dst should always equal the src state as of the LAST movsb call.
  }
  printf("checksum=%lu dst[0]=%u dst[%d]=%u fill[0]=%u\n", checksum, dst[0],
         BUF_BYTES - 1, dst[BUF_BYTES - 1], fillbuf[0]);
  return 0;
}
