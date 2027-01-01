#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail

wind=$(realpath "${1:-./wind}")
cc=${2:-gcc}
tmp=$(mktemp -d)
trap 'rm -f -- "$tmp/cfg.exe" "$tmp/wgc.exe" "$tmp/boehm.exe"; rmdir "$tmp"' EXIT

"$cc" -O2 -Wall -Wextra -Werror -Isrc packaging/ci/cfg-test.c \
    src/sema/cfg.c src/sema/operands.c -o "$tmp/cfg.exe"
"$tmp/cfg.exe"
python3 packaging/ci/cfg-lifetime.py "$wind" "$cc"

for suite in names scopes functions expr-types; do
    sh "tests/hosted-$suite.sh" "$wind" "$cc"
done

platform=(-pthread)
case "$(uname -s)" in
    MSYS*|MINGW*) platform=(-lws2_32) ;;
esac
# -I скрыл бы системный <gc.h> Boehm одноимённым заголовком WGC.
threads=(-O2 -Wall -DWIND_THREADS -iquote runtime packaging/ci/hosted_threads.c
         runtime/{hosted_thread,hosted,hosted_clock,hosted_control,hosted_http,hosted_json,hosted_stdlib,collections_gc}.c)
"$cc" "${threads[@]}" runtime/gc.c runtime/strings_gc.c "${platform[@]}" -lm -o "$tmp/wgc.exe"
"$tmp/wgc.exe"
"$cc" "${threads[@]}" -DWIND_USE_BOEHM "${platform[@]}" -lgc -lm -o "$tmp/boehm.exe"
"$tmp/boehm.exe"
python3 packaging/ci/hosted_threads.py "$wind" "$cc"
