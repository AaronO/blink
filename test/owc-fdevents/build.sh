#!/bin/sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
OUT="${1:-$ROOT/o/coop/owc-fdevents}"
ZIG="${ZIG:-/opt/homebrew/bin/zig}"

mkdir -p "$OUT"

for name in timerfd signalfd inotify epoll_timerfd boottime tgkill; do
  "$ZIG" cc -target x86_64-linux-musl -static -Os \
    "$ROOT/test/owc-fdevents/$name.c" \
    -o "$OUT/$name"
done
