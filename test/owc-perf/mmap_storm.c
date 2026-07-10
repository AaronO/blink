/* Arena range-list stress fixture: mmaps N (default 50,000) SHARED
 * anonymous 4KB pages ONE CALL AT A TIME, touching each, then punches
 * munmap holes every HOLE_STRIDE pages and re-mmaps enough pages to refill
 * them. MAP_SHARED forces the PAGE_MUG path in ReserveVirtual: one host
 * AllocateBig(4096) — one OwcMmapArenaMap range node — per page (private
 * anonymous pages would come lazily from the 64-page AllocateAnonymousPage
 * pool and only grow the arena list 1/64th as fast; file-backed maps hit
 * the same per-mapping path as this fixture post span-fix). Without
 * adjacent-range coalescing the host arena's sorted range list grows by
 * one node per call and each insert/choose walks it: O(n^2) overall. With
 * coalescing the list stays at ~#disjoint-regions and this runs in bounded
 * time. Exit 0 on success.
 *
 * Build (same toolchain as the other owc-perf fixtures, see
 * tool/owc-perf-bench.mjs ensureFixtures):
 *
 *   zig cc -target x86_64-linux-musl -static -O2 -march=x86_64 \
 *     -mno-sse4.1 -mno-avx test/owc-perf/mmap_storm.c -o o/perf/mmap_storm
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>

#define PAGE 4096
#define HOLE_STRIDE 64

int main(int argc, char **argv) {
  size_t n = argc > 1 ? strtoull(argv[1], 0, 0) : 50000;
  unsigned char **pages = (unsigned char **)malloc(n * sizeof(*pages));
  size_t i, holes = 0, refills = 0;
  uint64_t sum = 0;
  if (!pages) return 1;
  /* Phase 1: one 4KB shared anonymous mapping per call, touch each page. */
  for (i = 0; i < n; i++) {
    unsigned char *p = (unsigned char *)mmap(
        0, PAGE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) {
      fprintf(stderr, "mmap %zu failed\n", i);
      return 1;
    }
    p[0] = (unsigned char)i;
    p[PAGE - 1] = (unsigned char)(i >> 8);
    pages[i] = p;
  }
  /* Phase 2: punch holes to fragment the allocated set. */
  for (i = 0; i < n; i += HOLE_STRIDE) {
    if (munmap(pages[i], PAGE)) {
      fprintf(stderr, "munmap %zu failed\n", i);
      return 1;
    }
    pages[i] = 0;
    holes++;
  }
  /* Phase 3: refill the holes one 4KB mmap at a time. */
  for (i = 0; i < holes; i++) {
    unsigned char *p = (unsigned char *)mmap(
        0, PAGE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) {
      fprintf(stderr, "refill mmap %zu failed\n", i);
      return 1;
    }
    p[0] = (unsigned char)i;
    refills++;
  }
  /* Checksum surviving pages so the touches can't be elided. */
  for (i = 0; i < n; i++) {
    if (pages[i]) sum += pages[i][0] + pages[i][PAGE - 1];
  }
  printf("mmap_storm n=%zu holes=%zu refills=%zu sum=%llu\n", n, holes,
         refills, (unsigned long long)sum);
  return 0;
}
