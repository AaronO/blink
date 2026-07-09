#!/bin/sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
OUT="${1:-$ROOT/o/owc-wasm/owc-syscov}"
ZIG="${ZIG:-/opt/homebrew/bin/zig}"

mkdir -p "$OUT"

"$ZIG" cc -target x86_64-linux-musl -static -Os \
  "$ROOT/test/owc-syscov/syscov_v2.c" \
  -o "$OUT/syscov_v2"
