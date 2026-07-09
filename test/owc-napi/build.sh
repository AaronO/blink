#!/bin/sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
BLINK_ROOT=$(CDPATH= cd -- "$ROOT/../.." && pwd)
ZIG="${ZIG:-/opt/homebrew/bin/zig}"
LD_LLD="${LD_LLD:-/opt/homebrew/bin/ld.lld}"
OUT="$ROOT/o"
DYNO="$BLINK_ROOT/o/owc-dynamic"
SYSROOT="${MUSL_SYSROOT:-$DYNO/sysroot-musl}"
INTERP="/lib/ld-musl-x86_64.so.1"

mkdir -p "$OUT"

"$BLINK_ROOT/test/owc-dynamic/build.sh" "$DYNO" >/dev/null
"$BLINK_ROOT/owc_napi/build.sh" >/dev/null
cp "$BLINK_ROOT/owc_napi/o/libowc_napi.so" "$OUT/libowc_napi.so"

"$ZIG" cc -target x86_64-linux-musl -shared -fPIC -nostdlib -Os \
  -fno-stack-protector -fno-sanitize=undefined \
  -Wl,--build-id=none -Wl,--gc-sections -Wl,--strip-all \
  -Wl,-soname,hello.node \
  "$ROOT/hello.c" -o "$OUT/hello.node"

cc_common="-target x86_64-linux-musl --sysroot $SYSROOT -isystem $SYSROOT/usr/include"
crt="$SYSROOT/usr/lib/Scrt1.o $SYSROOT/usr/lib/crti.o"
crtn="$SYSROOT/usr/lib/crtn.o"

"$ZIG" cc $cc_common -I "$BLINK_ROOT/owc_napi" -O2 -fPIC -fno-stack-protector \
  -fno-sanitize=undefined -c "$ROOT/napi_dlopen_smoke.c" \
  -o "$OUT/napi-dlopen-smoke.o"
"$LD_LLD" -m elf_x86_64 -pie --export-dynamic --dynamic-linker "$INTERP" \
  -o "$OUT/napi-dlopen-smoke" $crt "$OUT/napi-dlopen-smoke.o" \
  -L "$SYSROOT/usr/lib" -lc $crtn

file "$OUT/libowc_napi.so" "$OUT/hello.node" "$OUT/napi-dlopen-smoke"
