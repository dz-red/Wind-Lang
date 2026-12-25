#!/bin/sh
# SPDX-License-Identifier: MIT
set -eux

test /usr/bin/wind -ef "$(command -v wind)"
test "$(wind --version)" = "Wind ${WIND_VERSION:?}"
test -r /usr/share/wind/runtime/gc.c
test -r /usr/share/wind/runtime/hosted.c
test "$(wndpkg --version)" = "wndpkg (Wind $WIND_VERSION)"
test -x /usr/bin/wndpkg-clang
test -r /usr/share/wind/examples/ffi/zlib/wind.toml
test -r /usr/share/wind/examples/ffi/zlib-manual/wind.toml
test ! -e /usr/share/wind/examples/ffi/bindings/math.windbind
test ! -e /usr/share/wind/examples/ffi/bindings/zlib.windbind
test -r /usr/share/licenses/wind/GPL-3.0-only.txt
test -r /usr/share/licenses/wind/MIT.txt
test -r /usr/share/licenses/wind/Wind-Output-and-Runtime-Exception.txt
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
export WNDPKG_STORE="$work/store"
mkdir answer
printf 'func.number() -> int { return 42 }\n' > answer/answer.wnd
wndpkg install --offline --local answer
printf 'use answer as a\nconsole.print(a.number())\n' > package.wnd
test "$(wind run --wgc package.wnd)" = 42
printf '%s\n' 'console.print("Wind from installed package")' > hello.wnd
wind check hello.wnd
wind build --wgc hello.wnd
test "$(./app)" = 'Wind from installed package'
for cc in gcc clang; do
    for mode in --wgc --boehm; do
        test "$(wind run --cc="$cc" "$mode" hello.wnd)" = 'Wind from installed package'
    done
done
