/* Direct-map window-straddle fixture (Phase 1 of the direct-mapped-memory
 * plan): a single mmap/munmap/mprotect request crossing DM_CEIL must split
 * into a direct-window head and a paged tail with identical semantics.
 *
 * argv[1] = the window ceiling in bytes (e.g. 67108864 when run with
 * OWC_DIRECT_MAP_WINDOW_MB=64). The fixture is mode-agnostic: run it with
 * OWC_DIRECT_MAP=0 and =1 and require byte-identical output.
 *
 * In direct mode the guest stack occupies the top of the window
 * ([DM_CEIL - 8M, DM_CEIL)), so a range crossing DM_CEIL necessarily
 * clobbers the original stack — organic (automap) straddles cannot occur;
 * only an explicit MAP_FIXED can. The fixture therefore switches RSP to a
 * scratch stack mmap'd in low memory and _exits from there (the original
 * stack is gone afterwards by design). A signal-handler variant would
 * self-deadlock: signal delivery holds a page lock on the interrupted
 * stack page, which the straddling MAP_FIXED then waits on.
 *
 * Coverage:
 *   1. MAP_FIXED anonymous mapping straddling the boundary: write a
 *      pattern across it (lazy commits on both halves), verify readback.
 *   2. mprotect of the straddling range PROT_READ and back (PTE crawl +
 *      derived-bitmap maintenance on both sides), write + verify again.
 *   3. File-backed MAP_PRIVATE straddle: file bytes continuous across the
 *      split (offset handoff to the paged tail).
 *   4. munmap of the straddling range, remap, fresh pages read zero.
 *
 * Build (same toolchain as the other owc-perf fixtures):
 *   zig cc -target x86_64-linux-musl -static -O2 -mcpu=x86_64 \
 *     test/owc-perf/dm_straddle.c -o o/perf/dm_straddle
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define SPAN (4u << 20) /* 2 MiB on each side of the boundary */

static size_t g_base;
static int g_fd;

static uint8_t pat(size_t i) {
  return (uint8_t)(i * 2654435761u >> 24);
}

static void say(const char *name, size_t bad) {
  char buf[64];
  int n = snprintf(buf, sizeof(buf), "%s bad=%zu\n", name, bad);
  (void)!write(1, buf, n);
}

static void dotests(void) {
  size_t i, bad;
  uint8_t *p;

  /* 1. anonymous MAP_FIXED straddle (clobbers the original stack) */
  p = (uint8_t *)mmap((void *)g_base, SPAN, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
  if (p == MAP_FAILED || (size_t)p != g_base) _exit(2);
  for (i = 0; i < SPAN; i += 217) p[i] = pat(i);
  for (bad = 0, i = 0; i < SPAN; i += 217) bad += p[i] != pat(i);
  say("anon_straddle", bad);

  /* 2. mprotect across the boundary, then back, then write */
  if (mprotect(p, SPAN, PROT_READ)) _exit(3);
  for (bad = 0, i = 0; i < SPAN; i += 217) bad += p[i] != pat(i);
  if (mprotect(p, SPAN, PROT_READ | PROT_WRITE)) _exit(4);
  for (i = 0; i < SPAN; i += 331) p[i] = pat(i ^ 5);
  for (i = 0; i < SPAN; i += 331) bad += p[i] != pat(i ^ 5);
  say("mprotect_straddle", bad);
  if (munmap(p, SPAN)) _exit(5);

  /* 3. file-backed straddle: bytes continuous across the split */
  p = (uint8_t *)mmap((void *)g_base, SPAN, PROT_READ, MAP_PRIVATE | MAP_FIXED,
                      g_fd, 0);
  if (p == MAP_FAILED) _exit(6);
  for (bad = 0, i = 0; i < SPAN; i += 509) bad += p[i] != pat(i);
  say("file_straddle", bad);
  if (munmap(p, SPAN)) _exit(7);

  /* 4. remap after the straddling munmap: fresh anon pages read zero */
  p = (uint8_t *)mmap((void *)g_base, SPAN, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
  if (p == MAP_FAILED) _exit(8);
  for (bad = 0, i = 0; i < SPAN; i += 401) bad += p[i] != 0;
  say("remap_zero", bad);
  _exit(0); /* the original stack no longer exists */
}

static void run_on(void *stacktop, void (*fn)(void)) {
  asm volatile("mov %0, %%rsp\n\tcall *%1"
               :
               : "r"(stacktop), "r"(fn)
               : "memory");
  __builtin_unreachable();
}

int main(int argc, char **argv) {
  static uint8_t buf[1 << 16];
  size_t ceil = argc > 1 ? strtoull(argv[1], 0, 0) : (384ull << 20);
  size_t i, n;
  uint8_t *scratch;
  g_base = ceil - SPAN / 2;

  /* test file written before we leave the normal stack */
  g_fd = open("/tmp/dm_straddle.dat", O_RDWR | O_CREAT | O_TRUNC, 0644);
  if (g_fd == -1) return perror("open"), 1;
  for (n = 0; n < SPAN; n += sizeof(buf)) {
    for (i = 0; i < sizeof(buf); i++) buf[i] = pat(n + i);
    if (write(g_fd, buf, sizeof(buf)) != (ssize_t)sizeof(buf))
      return perror("write"), 1;
  }
  unlink("/tmp/dm_straddle.dat");

  scratch = (uint8_t *)mmap(0, 1 << 20, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (scratch == MAP_FAILED) return perror("mmap scratch"), 1;
  run_on(scratch + (1 << 20) - 64, dotests);
  return 9; /* unreachable: dotests exits */
}
