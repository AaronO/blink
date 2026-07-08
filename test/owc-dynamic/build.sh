#!/bin/sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
OUT="${1:-$ROOT/o/owc-dynamic}"
ZIG="${ZIG:-/opt/homebrew/bin/zig}"
LD_LLD="${LD_LLD:-/opt/homebrew/bin/ld.lld}"
ALPINE_BRANCH="${ALPINE_BRANCH:-v3.24}"
MUSL_VERSION="${MUSL_VERSION:-1.2.6-r2}"
SYSROOT="${MUSL_SYSROOT:-$OUT/sysroot-musl}"
APK_BASE="https://dl-cdn.alpinelinux.org/alpine/$ALPINE_BRANCH/main/x86_64"

mkdir -p "$OUT" "$SYSROOT"

fetch_apk() {
  pkg="$1"
  dst="$OUT/$pkg.apk"
  if [ ! -f "$dst" ]; then
    curl -fsSL "$APK_BASE/$pkg.apk" -o "$dst"
  fi
  tar -xzf "$dst" -C "$SYSROOT" --exclude '.SIGN*' --exclude .PKGINFO
}

if [ ! -f "$SYSROOT/lib/ld-musl-x86_64.so.1" ] ||
   [ ! -f "$SYSROOT/usr/lib/Scrt1.o" ]; then
  fetch_apk "musl-$MUSL_VERSION"
  fetch_apk "musl-dev-$MUSL_VERSION"
fi

cc_common="-target x86_64-linux-musl --sysroot $SYSROOT -isystem $SYSROOT/usr/include"
crt="$SYSROOT/usr/lib/Scrt1.o $SYSROOT/usr/lib/crti.o"
crtn="$SYSROOT/usr/lib/crtn.o"
interp="/lib/ld-musl-x86_64.so.1"

"$ZIG" cc $cc_common -fPIC -c "$ROOT/test/owc-dynamic/hello-dyn.c" \
  -o "$OUT/hello-dyn.o"
"$LD_LLD" -m elf_x86_64 -pie --dynamic-linker "$interp" \
  -o "$OUT/hello-dyn" $crt "$OUT/hello-dyn.o" -L "$SYSROOT/usr/lib" -lc $crtn

"$ZIG" cc $cc_common -fPIC -c "$ROOT/test/owc-dynamic/dlopen-lib.c" \
  -o "$OUT/dlopen-lib.o"
"$LD_LLD" -m elf_x86_64 -shared -soname libblink_dlopen_fixture.so \
  -o "$OUT/libblink_dlopen_fixture.so" "$OUT/dlopen-lib.o" \
  -L "$SYSROOT/usr/lib" -lc

"$ZIG" cc $cc_common -fPIC -c "$ROOT/test/owc-dynamic/dlopen-main.c" \
  -o "$OUT/dlopen-main.o"
"$LD_LLD" -m elf_x86_64 -pie --dynamic-linker "$interp" \
  -o "$OUT/dlopen-main" $crt "$OUT/dlopen-main.o" \
  -L "$SYSROOT/usr/lib" -lc $crtn

file "$OUT/hello-dyn" "$OUT/dlopen-main" "$OUT/libblink_dlopen_fixture.so"
