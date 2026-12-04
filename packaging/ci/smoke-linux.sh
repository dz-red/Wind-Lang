#!/bin/sh
# SPDX-License-Identifier: MIT
set -eux

test /usr/bin/wind -ef "$(command -v wind)"
test "$(wind --version)" = "Wind ${WIND_VERSION:-2.0.0}"
test -r /usr/share/wind/runtime/gc.c
test -r /usr/share/wind/runtime/hosted.c
test -r /usr/share/wind/examples/ffi/bindings/zlib.windbind
test -r /usr/share/licenses/wind/GPL-3.0-only.txt
test -r /usr/share/licenses/wind/MIT.txt
test -r /usr/share/licenses/wind/Wind-Output-and-Runtime-Exception.txt
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
mkdir bindings
printf '%s\n' 'terminal.paste -> "Wind from installed package"' > hello.wnd
printf '%s\n' 'header <math.h>' 'link "m"' 'func pow(frac.x, frac.y) -> frac = pow' > bindings/math.windbind
printf '%s\n' 'c.import <math>' 'terminal.paste -> math.pow(2.0, 3.0)' > ffi.wnd
wind check hello.wnd
wind build --wgc hello.wnd
test "$(./app)" = 'Wind from installed package'
for cc in gcc clang; do
    for mode in --wgc --boehm; do
        test "$(wind run --cc="$cc" "$mode" hello.wnd)" = 'Wind from installed package'
        test "$(wind run --cc="$cc" "$mode" ffi.wnd)" = 8
    done
done
if test "${1:-explicit}" = auto; then
    printf '%s\n' 'header <math.h>' 'link "m"' > bindings/math.windbind
    test "$(wind run ffi.wnd)" = 8
fi
