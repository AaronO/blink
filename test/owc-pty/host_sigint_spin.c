// host-raised signal test (owc.pending_signals): the process spins in pure
// computation (no syscalls); a SIGINT raised on the HOST side must still be
// delivered (polled at the scheduler quantum boundary) and terminate the
// process with the default action -> whole-instance exit code 130.
//
// Run under scripts/blink-node-harness.mjs with
//   BLINK_NODE_HARNESS_RAISE_SIG_AFTER_MS=300
//
// Build: zig cc -target x86_64-linux-musl -static -Os host_sigint_spin.c
#include <unistd.h>

int main(void) {
  volatile unsigned spin = 0;
  if (write(1, "spinning\n", 9) != 9) return 2;
  for (;;) ++spin;
}
