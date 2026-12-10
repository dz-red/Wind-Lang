#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu
wind=$(realpath "$1")
demo=$(realpath "$(dirname "$0")/../../examples/freestanding")
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
"$wind" check "$demo/oop.wnd"
"$wind" build --target=x86_64-elf --cc=gcc -o oop.o "$demo/oop.wnd"
test "$(nm -u oop.o | awk '{print $NF}' | LC_ALL=C sort)" = 'wind_fs_alloc
wind_fs_free'
gcc -c -o start.o "$demo/oop-start.S"
gcc -O2 -ffreestanding -fno-stack-protector -fno-pic -fno-pie \
    -fno-unwind-tables -fno-asynchronous-unwind-tables -mno-red-zone \
    -fno-reorder-functions -fno-reorder-blocks-and-partition \
    -c -o allocator.o "$demo/oop-allocator.c"
ld -T "$demo/layout.ld" --orphan-handling=error -o oop.elf start.o oop.o allocator.o
test -z "$(nm -u oop.elf)"
if LC_ALL=C readelf -ld oop.elf | grep -Eq 'INTERP|NEEDED'; then exit 1; fi
./oop.elf
