# OWC wasm JIT vendor notes

## Tier-1 hotness gate

The OWC wasm tier-1 JIT now gates path creation before OJIT serialization.
`CreatePath()` calls `OwcJitShouldStartPath()` before `StartJit()`, so cold guest
RIPs stay on the interpreter and never allocate an OJIT buffer or call
`owc.jit_compile`.

Hotness is counted in Blink's OWC hook table, keyed by guest RIP. A block becomes
eligible when its count reaches `OWC_JIT_HOT_THRESHOLD_DEFAULT`, currently `500`.
`OWC_JIT_HOT_THRESHOLD=1` restores eager behavior. `OWC_JIT_HOT_THRESHOLD=0`,
`off`, `false`, `disabled`, `inf`, or `infinity` disables OWC JIT at Blink's gate;
`OWC_JIT_DISABLE=1` does the same. The threshold may also be set at build time with
`-DOWC_JIT_HOT_THRESHOLD_DEFAULT=<n>`.

The gate only decides when a path compiles. Interpreter fallback and
`OWC_JIT_VERIFY` still apply to every block that is compiled.

## Measurement

Artifact measured:

- `/Users/aaron/git/blink/o/owc-wasm/post/blink.wasm`
- The final vendorable SHA should be taken after the final commit and rebuild,
  because Blink embeds the git revision in the wasm version metadata.

Harness:

- `node /Users/aaron/git/owc/scripts/blink-node-harness.mjs`
- `BLINK_NODE_HARNESS_JIT_STATS=1` for compile counts
- `BLINK_NODE_HARNESS_JIT=0` for JIT-off timing

One-shot programs, 21 runs each, process-level wall time:

| Program | Mode | p50 wall ms | JIT blocks |
| --- | ---: | ---: | ---: |
| `hello` | eager, threshold 1 | 75.4 | 23 |
| `hello` | default, threshold 50 | 105.6 | 0 |
| `hello` | JIT off | 121.7 | 0 |
| `exit42` | eager, threshold 1 | 89.6 | 22 |
| `exit42` | default, threshold 50 | 77.2 | 0 |
| `exit42` | JIT off | 86.7 | 0 |

Loop-heavy program, 3 runs each, process-level wall time:

| Program | Mode | p50 wall ms | JIT blocks |
| --- | ---: | ---: | ---: |
| `test/owc-jit-hotloop.c` | eager, threshold 1 | 2563.4 | 72 |
| `test/owc-jit-hotloop.c` | default, threshold 50 | 2484.1 | 1 |
| `test/owc-jit-hotloop.c` | JIT off | 2763.9 | 0 |

The recommended default is `50`: short-lived binaries compile zero blocks and match
JIT-off timing, while a hot loop still tiers up and runs at least as fast as eager.

## Verification

The current wasm imports only the `owc` namespace, exports
`__indirect_function_table`, and the table is growable. The artifact at
`o/owc-wasm/post/blink.wasm` had 37 imports, all in the `owc` namespace, and
`__indirect_function_table.grow(1)` succeeded from 835 to 836.

The final artifact passed the OWC node harness for:

- all seven ELF fixtures in `/Users/aaron/git/owc/src/tests/fixtures/elf/`
- BusyBox static: `busybox true`
- static Go hello: `go-hello-ok`
- `@esbuild/linux-x64` binary: `--version` -> `0.28.1`

## Guest epoll and eventfd

OWC wasm now implements the epoll family and eventfd as guest-internal synthetic
file descriptors in Blink. The implementation is under `OWC_WASM` and
`OWC_COOP_TEST` and does not add any OWC host imports.

Synthetic eventfd state is a refcounted counter with `EFD_CLOEXEC`,
`EFD_NONBLOCK`, and `EFD_SEMAPHORE` support. Reads return an 8-byte counter
value and clear or decrement it, writes add an 8-byte value, and poll readiness
reports readable when the counter is nonzero and writable while the counter is
below the Linux eventfd maximum.

Synthetic epoll state is a refcounted set of registered guest fds with interest
events and user data. `epoll_create`, `epoll_create1`, `epoll_ctl`,
`epoll_wait`, `epoll_pwait`, and `epoll_pwait2` are routed independently of host
epoll. Readiness is computed through each registered fd's existing Blink poll
callback, so regular files, pipes, stdin, and synthetic eventfds follow the same
readiness model as Blink poll. Unsupported host poll cases such as unwired
sockets are treated as not-ready instead of aborting.

Blocking `epoll_wait` parks the current OWC cooperative task in `owcsched`
rather than spinning or importing host epoll. The scheduler rechecks registered
fd readiness on each scheduling pass and wakes the same task when an event is
ready or the timeout deadline expires. Blocking eventfd reads use the same
scheduler mechanism and wake when a writer increments the counter.

Native cooperative verification used a static x86_64-linux-musl test,
`test/owc-threaded/epoll_eventfd.c`, run under `o/coop/blink/blink -m`. The test
asserts eventfd readiness through epoll, `EEXIST`/`ENOENT` ctl validation,
nonblocking `EAGAIN`, data replacement through `EPOLL_CTL_MOD`, and an epoll
timeout while another cooperative guest thread runs.

The same `epoll_eventfd` guest also passes under
`node /Users/aaron/git/owc/scripts/blink-node-harness.mjs
o/owc-wasm/post/blink.wasm o/coop/owc-threaded/epoll_eventfd`.

The Go 1.26.5 linux/amd64 toolchain now gets past `runtime.netpollinit`:

- `go version` prints `go version go1.26.5 linux/amd64`.
- With the downloaded toolchain's local `go.env` adjusted to use sandbox-local
  temp/cache paths, `go env` exits 0 and reports `GOROOT` inside
  `/Users/aaron/git/blink/o/go-toolchain/go`.
- A trivial `go build` advances into `cmd/go/internal/work` and no longer fails
  with epoll `ENOSYS`. With `-p=1`, the deterministic next blocker is
  `/dev/null` in the node harness:
  `go: error obtaining buildID for go tool compile: open /dev/null: no such file
  or directory`. Without `-p=1`, the build/list path can also panic inside Go's
  parser/modindex while scanning standard library packages, so there is likely
  deeper emulator or harness behavior after the `/dev/null` gap.

## Guest TCP and DNS networking

OWC wasm now enables Blink's guest socket syscall table and routes guest
`AF_INET`/`AF_INET6` `SOCK_STREAM` sockets through the existing single-namespace
`owc.socket_*` host ABI. The C side normalizes WASI socket constants to the
documented Linux ABI constants before calling the host. The supported client
surface covers `socket`, `connect`, `send`/`sendto`/`write`,
`recv`/`recvfrom`/`read`, `setsockopt`, `getsockopt`, `getsockname`,
`getpeername`, `shutdown`, `close`, and existing Blink `poll`/`select`/`epoll`
readiness through the host `poll` import. `SO_REUSEADDR`, `TCP_NODELAY`,
`SO_RCVTIMEO`, `SO_SNDTIMEO`, and `SO_ERROR` are accepted for common libc/tool
compatibility. `bind`, `listen`, and `accept` are also wired for basic guest
server sockets.

DNS is implemented without guest libc patches. OWC wasm creates internal UDP
DNS sockets for `SOCK_DGRAM`; datagrams sent to port 53 are parsed as DNS
queries, resolved through one new import, and queued back as minimal DNS
responses. The harness seeds `/etc/resolv.conf` with `nameserver 127.0.0.11`.
Only one new import was added:

`owc.dns_resolve(name_ptr, name_len, out_ptr, out_cap) -> naddrs | -errno`

The output buffer is an array of 17-byte records: byte 0 is the Linux address
family (`AF_INET=2`, `AF_INET6=10`), and bytes 1..16 contain the address bytes
(`AF_INET` uses the first 4 bytes). Blink synthesizes A/AAAA DNS answers matching
the guest's query type. DNS UDP replies are queued per socket, so resolvers that
pipeline A and AAAA queries receive both datagrams in order.

Harness verification, using
`node /Users/aaron/git/owc/scripts/blink-node-harness.mjs o/owc-wasm/post/blink.wasm`:

- Static musl DNS/TCP HTTP: `o/owc-network/tcp_dns_http` ->
  `tcp_dns_http ok bytes=828`
- Nonblocking TCP: `o/owc-network/tcp_nonblock` -> `tcp_nonblock ok`
- BusyBox fetch: `o/coop/owc-threaded/busybox wget -q -O - http://example.com`
  printed the Example Domain page.
- Server sockets: `o/owc-network/tcp_listen_once` accepted a host localhost
  client and replied `pong`, then printed `tcp_listen_once ok`.

Browser egress is a follow-up in OWC: the production `SocketBackend` must route
`owc.socket_*` to the kernel `VirtualTCPStack` for in-VM destinations and to the
TCP relay for external destinations, and `owc.dns_resolve` should use the
browser/kernel DoH resolver.
