/* smc4_selfstore_loop — SMC oracle for the guarded-TLB store lowering
 * (OJIT kind 22): a hot loop whose body stores a new immediate into a later
 * instruction ON ITS OWN (RWX, XD-clear) PAGE, then executes it.
 *
 * The store instruction itself is hand-assembled x86 (`mov %r9d,(%rcx)`,
 * opcode 0x89, memory form) so the producer records it as a kind-22 store.
 * Because the target page is executable (XD clear), the inline fast path
 * MUST refuse it and take the carried helper, which performs the
 * AddPageToSmcQueue → attention → back-edge/Actor exit → FlushSmcQueue →
 * ResetJitPage protocol. A lowering that skips the enqueue returns a STALE
 * immediate from g() and the checksums below fail.
 *
 * Part A (tier-1 shape): patch + call g() every iteration; the call ends
 *   the recorded path, so the store lives in a plain tier-1 block. Proves
 *   per-iteration flush: sum(g()) == n(n+1)/2.
 * Part B (region shape): a store+sub+jnz self-loop (promotable to a tier-2
 *   region at OWC_JIT_REGION_THRESHOLD=1) patches g every iteration; g() is
 *   called once after the loop and must observe the LAST store (imm == 1).
 *
 * Run at OWC_JIT_HOT_THRESHOLD=1 and again with OWC_JIT_REGION_THRESHOLD=1;
 * output must be byte-identical to BLINK_NODE_HARNESS_JIT=0.
 *
 * Build (same as tight_loop.c / compute_mix.c):
 *   zig cc -target x86_64-linux-musl -O2 -static \
 *     -o o/perf/smc4_selfstore_loop test/owc-perf/smc4_selfstore_loop.c
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

static unsigned char *out;

static void emit(const void *p, size_t n) {
  memcpy(out, p, n);
  out += n;
}

static void emit8(unsigned char b) {
  emit(&b, 1);
}

static void emit32(uint32_t v) {
  emit(&v, 4);
}

static void emit64(uint64_t v) {
  emit(&v, 8);
}

typedef uint64_t fn_u64_u64(uint64_t);
typedef uint32_t fn_u32_void(void);

int main(void) {
  unsigned char *p = (unsigned char *)mmap(
      0, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
      MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
  if (p == MAP_FAILED) return 1;

  /* g at p+256:  mov $0,%eax ; ret   (imm32 at p+257 gets patched) */
  unsigned char *g = p + 256;
  unsigned char *gimm = p + 257;
  out = g;
  emit8(0xb8);           /* mov $imm32,%eax */
  emit32(0);
  emit8(0xc3);           /* ret */

  /* Part A: f_a(n) at p+0 — patch + call every iteration (tier-1 store).
   *   mov $gimm,%rcx ; mov $g,%rdx ; xor %r8d,%r8d ; mov %rdi,%r9
   * La: mov %r9d,(%rcx) ; call *%rdx ; add %rax,%r8 ; sub $1,%r9 ; jnz La
   *   mov %r8,%rax ; ret */
  unsigned char *fa = p + 0;
  out = fa;
  emit8(0x48); emit8(0xb9); emit64((uint64_t)(uintptr_t)gimm);
  emit8(0x48); emit8(0xba); emit64((uint64_t)(uintptr_t)g);
  emit8(0x45); emit8(0x31); emit8(0xc0);              /* xor %r8d,%r8d */
  emit8(0x49); emit8(0x89); emit8(0xf9);              /* mov %rdi,%r9 */
  unsigned char *la = out;
  emit8(0x44); emit8(0x89); emit8(0x09);              /* mov %r9d,(%rcx) */
  emit8(0xff); emit8(0xd2);                           /* call *%rdx */
  emit8(0x49); emit8(0x01); emit8(0xc0);              /* add %rax,%r8 */
  emit8(0x49); emit8(0x83); emit8(0xe9); emit8(0x01); /* sub $1,%r9 */
  emit8(0x75); emit8((unsigned char)(la - (out + 1))); /* jnz La */
  emit8(0x4c); emit8(0x89); emit8(0xc0);              /* mov %r8,%rax */
  emit8(0xc3);                                        /* ret */

  /* Part B: f_b(n) at p+512 — store-only self-loop (region shape).
   *   mov $gimm,%rcx ; mov %rdi,%r9
   * Lb: mov %r9d,(%rcx) ; sub $1,%r9 ; jnz Lb
   *   ret */
  unsigned char *fb = p + 512;
  out = fb;
  emit8(0x48); emit8(0xb9); emit64((uint64_t)(uintptr_t)gimm);
  emit8(0x49); emit8(0x89); emit8(0xf9);              /* mov %rdi,%r9 */
  unsigned char *lb = out;
  emit8(0x44); emit8(0x89); emit8(0x09);              /* mov %r9d,(%rcx) */
  emit8(0x49); emit8(0x83); emit8(0xe9); emit8(0x01); /* sub $1,%r9 */
  emit8(0x75); emit8((unsigned char)(lb - (out + 1))); /* jnz Lb */
  emit8(0xc3);                                        /* ret */

  uint64_t n = 200;
  uint64_t suma = ((fn_u64_u64 *)fa)(n);
  uint64_t wanta = n * (n + 1) / 2;

  ((fn_u64_u64 *)fb)(n);
  uint32_t lastb = ((fn_u32_void *)g)();

  printf("smc4 a=%llu want=%llu b=%u\n", (unsigned long long)suma,
         (unsigned long long)wanta, lastb);
  if (suma != wanta) return 2;
  if (lastb != 1) return 3;
  if (munmap(p, 4096)) return 4;
  return 0;
}
