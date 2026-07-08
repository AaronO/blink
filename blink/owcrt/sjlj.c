#include "blink/owc.h"

#ifdef OWC_WASM
#include <stdint.h>

/*
 * LLVM's Wasm SjLj lowering follows Emscripten compiler-rt's small runtime
 * ABI: setjmp stores a function-invocation token and destination label in the
 * user's jmp_buf, and longjmp throws a pointer to the value payload.
 */
struct OwcWasmLongjmpArgs {
  void *env;
  int val;
};

struct OwcJmpBufImpl {
  void *func_invocation_id;
  uint32_t label;
  struct OwcWasmLongjmpArgs arg;
};

void __wasm_setjmp(void *env, uint32_t label, void *func_invocation_id) {
  struct OwcJmpBufImpl *jb = env;
  if (!label || !func_invocation_id) __builtin_trap();
  jb->func_invocation_id = func_invocation_id;
  jb->label = label;
}

uint32_t __wasm_setjmp_test(void *env, void *func_invocation_id) {
  struct OwcJmpBufImpl *jb = env;
  if (!jb->label || !func_invocation_id) __builtin_trap();
  if (jb->func_invocation_id == func_invocation_id) return jb->label;
  return 0;
}

void __wasm_longjmp(void *env, int val) {
  struct OwcJmpBufImpl *jb = env;
  if (!val) val = 1;
  jb->arg.env = env;
  jb->arg.val = val;
  __builtin_wasm_throw(1, &jb->arg);
  __builtin_unreachable();
}

uintptr_t __stack_chk_guard = 0x51f15e5d;

void __stack_chk_fail(void) {
  __builtin_trap();
}

#endif /* OWC_WASM */
