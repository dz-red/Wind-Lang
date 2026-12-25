#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu
receipt=io.github.dz-red.wind
test "$(id -u)" = 0
files=$(pkgutil --files "$receipt")
pkgutil --pkg-info "$receipt" | grep -Eq '^location: /?usr/local$'
test ! -L /usr/local
while IFS= read -r name; do
    case "$name" in ''|/*|../*|*/../*|*/..) continue ;; esac
    case "$name" in
        bin/wind|bin/wndpkg|share/wind/*|share/doc/wind/*|share/licenses/wind/*)
            path=/usr/local/$name
            parent=$(dirname "$path")
            while test "$parent" != /usr/local; do
                test ! -L "$parent"
                parent=$(dirname "$parent")
            done
            if test -f "$path" || test -L "$path"; then rm -f -- "$path"; fi ;;
    esac
done <<EOF
$files
EOF
for dir in share/wind/examples/ffi/cmath share/wind/examples/ffi/zlib share/wind/examples/ffi/zlib-manual share/wind/examples/ffi share/wind/examples share/wind/runtime share/wind share/doc/wind share/licenses/wind; do
    rmdir "/usr/local/$dir" 2>/dev/null || :
done
pkgutil --forget "$receipt"
