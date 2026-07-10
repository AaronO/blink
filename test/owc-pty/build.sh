#!/bin/sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
OUT="${1:-$ROOT/o/coop/owc-pty}"
ZIG="${ZIG:-/opt/homebrew/bin/zig}"

mkdir -p "$OUT"

for name in pty_basic pty_isig pty_poll pty_forkpty host_sigint_spin host_sigint_block; do
  "$ZIG" cc -target x86_64-linux-musl -static -Os \
    "$ROOT/test/owc-pty/$name.c" \
    -o "$OUT/$name"
done
