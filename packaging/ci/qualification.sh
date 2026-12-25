#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
test "$(id -u)" != 0
gcc -dumpmachine | grep -E "^$(uname -m)-.*linux-$1$"
readelf -l /bin/sh | grep 'interpreter:'
make -j4 wndpkg
prefix=$(mktemp -d)/'Wind stage'
make install PREFIX="$prefix" UPDATE_DESKTOP_CACHES=no
make install PREFIX="$prefix" UPDATE_DESKTOP_CACHES=no
wind="$prefix/bin/wind"
pkg="$prefix/bin/wndpkg"
"$pkg" doctor | grep 'bubblewrap probe passed'
python3 src/packager/tests/variants.py "$wind" "$pkg" native.lock
python3 src/packager/tests/artifacts.py "$pkg"
cc -shared -fPIC src/packager/tests/activation_fault.c -o /tmp/fault.so -ldl
python3 src/packager/tests/recovery.py "$pkg" /tmp/fault.so
python3 src/packager/tests/sdk.py "$wind" "$pkg"
if test "$1" = gnu; then
  for test in stage1 stage2 stage3; do
    python3 "src/packager/tests/$test.py" "$wind" "$pkg"
  done
  if test "$(uname -m)" = x86_64; then
    sh packaging/ci/smoke-freestanding.sh "$wind"
  fi
fi
for cc in gcc clang; do
  for gc in wgc boehm; do
    flags=()
    if test "$gc" = boehm; then flags+=(--boehm); fi
    python3 packaging/ci/stdlib.py "$wind" "$cc" "$gc"
    python3 src/packager/tests/stage4.py "$wind" "$pkg" --cc "$cc" "${flags[@]}" --build make --build cmake --build meson
    python3 src/packager/tests/shared.py "$wind" "$pkg" "$cc" "$gc"
    python3 src/packager/tests/shared_graph.py "$wind" "$pkg" "$cc" "$gc"
    python3 packaging/ci/ffi/manual.py "$wind" "$pkg" --clang-api --cc "$cc" "${flags[@]}"
  done
done
make uninstall PREFIX="$prefix" UPDATE_DESKTOP_CACHES=no
test ! -e "$wind" && test ! -e "$pkg"
