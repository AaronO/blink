#!/bin/sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
OUT="${1:-$ROOT/o/coop/owc-shm}"
ZIG="${ZIG:-/opt/homebrew/bin/zig}"

mkdir -p "$OUT"

for name in memfd_shm; do
  "$ZIG" cc -target x86_64-linux-musl -static -Os \
    "$ROOT/test/owc-shm/$name.c" \
    -o "$OUT/$name"
done
