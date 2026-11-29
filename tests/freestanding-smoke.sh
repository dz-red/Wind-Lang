#!/bin/sh
set -eu

wind=$(realpath "${1:-./wind}")
examples=$(realpath "$(dirname "$0")/../examples/freestanding")
tmp=$(mktemp -d)
trap 'find "$tmp" -type f -delete; rmdir "$tmp"' EXIT
cd "$tmp"
export LC_ALL=C

"$wind" --target=x86_64-elf --diag=compact "$examples/demo.wnd"
test "$(nm -u demo.o | awk '{print $1,$2}')" = 'U platform_store'
test "$(nm -g --defined-only demo.o | awk '{print $2,$3}')" = "$(printf 'T wind_demo\nT wind_sum8')"
readelf -SW demo.o > sections
grep -E '\.data[[:space:]]+PROGBITS.+000004' sections
grep -E '\.bss[[:space:]]+NOBITS.+000008' sections
gcc -c "$examples/start.S" -o start.o
ld -T "$examples/layout.ld" --orphan-handling=error -o demo.elf start.o demo.o
test -z "$(nm -u demo.elf)"
readelf -lW demo.elf > segments
readelf -d demo.elf > dynamic
if grep -E 'INTERP|DYNAMIC|RWE' segments; then exit 1; fi
grep -F 'There is no dynamic section' dynamic
test "$(./demo.elf)" = 'Wind Freestanding: 42'
printf 'Freestanding ELF integration: OK\n'
