#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu
mode=$1
share=$2
xml=$share/mime/packages/wind-lang.xml

case "$mode" in
    installed|staged) test -s "$xml" ;;
    removed) test ! -e "$xml" ;;
    *) exit 2 ;;
esac

if grep -qs 'windbind' "$xml" "$share/mime/globs"; then exit 1; fi
for size in 32 48 64 128 256; do
    dir=$share/icons/hicolor/${size}x${size}/mimetypes
    test ! -e "$dir/text-x-windbind.png"
    icon=$dir/text-x-wind.png
    if test "$mode" = removed; then test ! -e "$icon"; else test -s "$icon"; fi
done
case "$mode" in
    installed)
        test -s "$share/mime/mime.cache"
        grep -Fx 'text/x-wind:*.wnd' "$share/mime/globs"
        grep -Fx 'text/x-wind text/plain' "$share/mime/subclasses"
        ;;
    staged) test ! -e "$share/mime/mime.cache" ;;
    removed)
        test ! -e "$share/mime/text/x-wind.xml"
        if grep -Fsqx 'text/x-wind:*.wnd' "$share/mime/globs"; then exit 1; fi
        ;;
esac
