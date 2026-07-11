#!/bin/sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
OUT="${1:-$ROOT/o/coop/owc-threaded}"
ZIG="${ZIG:-/opt/homebrew/bin/zig}"

mkdir -p "$OUT"

"$ZIG" cc -target x86_64-linux-musl -static -Os -pthread \
  "$ROOT/test/owc-threaded/pthread_sum.c" \
  -o "$OUT/pthread_sum"
"$ZIG" cc -target x86_64-linux-musl -static -Os -pthread \
  "$ROOT/test/owc-threaded/mutex_contention.c" \
  -o "$OUT/mutex_contention"
"$ZIG" cc -target x86_64-linux-musl -static -Os -pthread \
  "$ROOT/test/owc-threaded/condvar_producer_consumer.c" \
  -o "$OUT/condvar_producer_consumer"
"$ZIG" cc -target x86_64-linux-musl -static -Os -pthread \
  "$ROOT/test/owc-threaded/epoll_eventfd.c" \
  -o "$OUT/epoll_eventfd"
"$ZIG" cc -target x86_64-linux-musl -static -Os -pthread \
  "$ROOT/test/owc-threaded/sse_context.c" \
  -o "$OUT/sse_context"
"$ZIG" cc -target x86_64-linux-musl -static -Os \
  "$ROOT/test/owc-threaded/pipe2_probe.c" \
  -o "$OUT/pipe2_probe"
"$ZIG" cc -target x86_64-linux-musl -static -Os -pthread \
  "$ROOT/test/owc-threaded/futex_timeout.c" \
  -o "$OUT/futex_timeout"

if command -v go >/dev/null 2>&1; then
  CGO_ENABLED=0 GOOS=linux GOARCH=amd64 go build -trimpath \
    -ldflags "-s -w" \
    -o "$OUT/go_hello" \
    "$ROOT/test/owc-threaded/go_hello.go"
fi
