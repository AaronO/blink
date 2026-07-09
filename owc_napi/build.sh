#!/bin/sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
OUT="${1:-$ROOT/o}"
ZIG="${ZIG:-/opt/homebrew/bin/zig}"

mkdir -p "$OUT"

"$ZIG" cc -target x86_64-linux-musl -shared -fPIC -nostdlib -Os \
  -fno-stack-protector -fno-sanitize=undefined \
  -Wl,--build-id=none -Wl,--gc-sections -Wl,--strip-all \
  -Wl,-soname,libowc_napi.so \
  "$ROOT/libowc_napi.c" -o "$OUT/libowc_napi.so"

file "$OUT/libowc_napi.so"
