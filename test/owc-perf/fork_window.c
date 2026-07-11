/* Real-fork direct-window stress fixture (direct-map Phase 3): the parent
 * fills a multi-MB heap buffer and an anonymous mmap region with a
 * deterministic pattern, then real-forks N children SEQUENTIALLY and M
 * children CONCURRENTLY. Every child (a) verifies it sees the parent's
 * bytes (fork snapshot), (b) rewrites its whole copy (isolation + window
 * commit churn), (c) maps and touches fresh pages of its own (exercising
 * the child's partition claim + lazy commit), and (d) exits with a
 * checksum-derived status the parent validates via waitpid. The parent
 * re-verifies its own pattern after every wave (child writes must never
 * bleed through arena-to-arena clones) and prints one stable summary
 * line, so the output is byte-comparable between OWC_DIRECT_MAP modes.
 *
 * Build (same toolchain as the other owc-perf fixtures):
 *
 *   zig cc -target x86_64-linux-musl -static -O2 -march=x86-64 \
 *     -mno-sse4.1 -mno-avx test/owc-perf/fork_window.c -o o/perf/fork_window
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define HEAP_BYTES (6u << 20)
#define MAP_BYTES (4u << 20)
#define FRESH_BYTES (2u << 20)
#define SEQ_KIDS 12
#define CONC_KIDS 4

static uint64_t fnv(const unsigned char *p, size_t n, uint64_t h) {
  size_t i;
  for (i = 0; i < n; i += 512) h = (h ^ p[i]) * 1099511628211ull;
  return h;
}

static void fill(unsigned char *p, size_t n, unsigned seed) {
  size_t i;
  for (i = 0; i < n; i += 64) p[i] = (unsigned char)(seed + i / 64);
}

static int check(const unsigned char *p, size_t n, unsigned seed) {
  size_t i;
  for (i = 0; i < n; i += 64)
    if (p[i] != (unsigned char)(seed + i / 64)) return 0;
  return 1;
}

static int child_main(unsigned idx, unsigned char *heap, unsigned char *map) {
  unsigned char *fresh;
  uint64_t sum;
  /* (a) parent's bytes visible */
  if (!check(heap, HEAP_BYTES, 7)) return 90;
  if (!check(map, MAP_BYTES, 11)) return 91;
  /* (b) rewrite our copy */
  fill(heap, HEAP_BYTES, 100 + idx);
  fill(map, MAP_BYTES, 130 + idx);
  if (!check(heap, HEAP_BYTES, 100 + idx)) return 92;
  if (!check(map, MAP_BYTES, 130 + idx)) return 93;
  /* (c) fresh pages of our own */
  fresh = (unsigned char *)mmap(0, FRESH_BYTES, PROT_READ | PROT_WRITE,
                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (fresh == MAP_FAILED) return 94;
  fill(fresh, FRESH_BYTES, 160 + idx);
  if (!check(fresh, FRESH_BYTES, 160 + idx)) return 95;
  /* (d) checksum-derived status */
  sum = fnv(heap, HEAP_BYTES, 14695981039346656037ull);
  sum = fnv(map, MAP_BYTES, sum);
  sum = fnv(fresh, FRESH_BYTES, sum);
  return (int)(sum % 64);
}

int main(void) {
  unsigned char *heap, *map;
  unsigned i, seq_ok = 0, conc_ok = 0, parent_ok = 0;
  pid_t kids[CONC_KIDS];
  heap = (unsigned char *)malloc(HEAP_BYTES);
  if (!heap) return 1;
  map = (unsigned char *)mmap(0, MAP_BYTES, PROT_READ | PROT_WRITE,
                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (map == MAP_FAILED) return 1;
  fill(heap, HEAP_BYTES, 7);
  fill(map, MAP_BYTES, 11);

  /* wave 1: sequential forks (partition recycling under churn) */
  for (i = 0; i < SEQ_KIDS; i++) {
    pid_t pid = fork();
    int status;
    if (pid < 0) {
      printf("fork_window: seq fork %u failed\n", i);
      return 1;
    }
    if (!pid) _exit(child_main(i, heap, map));
    if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status)) {
      printf("fork_window: seq wait %u failed\n", i);
      return 1;
    }
    if (WEXITSTATUS(status) < 64) seq_ok++;
    else printf("fork_window: seq child %u status %d\n", i,
                WEXITSTATUS(status));
  }
  if (check(heap, HEAP_BYTES, 7) && check(map, MAP_BYTES, 11)) parent_ok++;

  /* wave 2: concurrent forks (multiple live partitions) */
  for (i = 0; i < CONC_KIDS; i++) {
    kids[i] = fork();
    if (kids[i] < 0) {
      printf("fork_window: conc fork %u failed\n", i);
      return 1;
    }
    if (!kids[i]) _exit(child_main(40 + i, heap, map));
  }
  for (i = 0; i < CONC_KIDS; i++) {
    int status;
    if (waitpid(kids[i], &status, 0) != kids[i] || !WIFEXITED(status)) {
      printf("fork_window: conc wait %u failed\n", i);
      return 1;
    }
    if (WEXITSTATUS(status) < 64) conc_ok++;
    else printf("fork_window: conc child %u status %d\n", i,
                WEXITSTATUS(status));
  }
  if (check(heap, HEAP_BYTES, 7) && check(map, MAP_BYTES, 11)) parent_ok++;

  printf("fork_window seq=%u/%u conc=%u/%u parent=%u/2 sum=%llu\n", seq_ok,
         SEQ_KIDS, conc_ok, CONC_KIDS, parent_ok,
         (unsigned long long)(fnv(heap, HEAP_BYTES, 1) ^
                              fnv(map, MAP_BYTES, 2)));
  return !(seq_ok == SEQ_KIDS && conc_ok == CONC_KIDS && parent_ok == 2);
}
