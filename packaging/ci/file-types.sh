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

for ext in wnd windbind; do
    case "$ext" in wnd) kind=wind ;; *) kind=windbind ;; esac
    for size in 32 48 64 128 256; do
        icon=$share/icons/hicolor/${size}x${size}/mimetypes/text-x-$kind.png
        if test "$mode" = removed; then test ! -e "$icon"; else test -s "$icon"; fi
    done
    case "$mode" in
        installed)
            test -s "$share/mime/mime.cache"
            grep -Fx "text/x-$kind:*.$ext" "$share/mime/globs"
            grep -Fx "text/x-$kind text/plain" "$share/mime/subclasses"
            ;;
        staged) test ! -e "$share/mime/mime.cache" ;;
        removed)
            test ! -e "$share/mime/text/x-$kind.xml"
            if test -f "$share/mime/globs" && grep -Fxq "text/x-$kind:*.$ext" "$share/mime/globs"; then exit 1; fi
            ;;
    esac
done
