// host-raised signal test (owc.pending_signals), blocked variant: the
// process parks forever in poll() (cooperative-scheduler park with no
// deadline). a SIGINT raised on the HOST side must wake the park, deliver
// the signal, and terminate with the default action -> exit code 130.
//
// Run under scripts/blink-node-harness.mjs with
//   BLINK_NODE_HARNESS_RAISE_SIG_AFTER_MS=300
//
// Build: zig cc -target x86_64-linux-musl -static -Os host_sigint_block.c
#include <poll.h>
#include <unistd.h>

int main(void) {
  if (write(1, "blocking\n", 9) != 9) return 2;
  for (;;) poll(0, 0, -1);
}
