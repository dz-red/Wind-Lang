#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
test "$(id -u)" != 0
gcc -dumpmachine | grep -E "^$(uname -m)-.*linux-$1$"
readelf -l /bin/sh | grep 'interpreter:'
make -j4 wndpkg
scratch=$(mktemp -d)
trap 'rm -rf -- "$scratch"' EXIT
prefix="$scratch/Wind stage"
make install PREFIX="$prefix" UPDATE_DESKTOP_CACHES=no
make install PREFIX="$prefix" UPDATE_DESKTOP_CACHES=no
wind="$prefix/bin/wind"
pkg="$prefix/bin/wndpkg"
"$pkg" doctor | grep 'bubblewrap probe passed'
python3 src/packager/tests/hardening.py "$wind" "$pkg"
for test in resolver toml_alloc directory snapshot_sources; do
  cc -Wall -I src/packager/include -I src/packager/src -I src/packager/vendor/tomlc99 \
    "src/packager/tests/$test.c" src/packager/build/libwndpkg-core.a -o "$scratch/$test"
done
"$scratch/resolver" "$scratch/resolver.lock"
"$scratch/toml_alloc"
mkdir "$scratch/dir-fixture"
"$scratch/directory" "$scratch/dir-fixture"
mkdir "$scratch/source-fixture"
"$scratch/snapshot_sources" "$scratch/source-fixture"
python3 src/packager/tests/variants.py "$wind" "$pkg" native.lock
python3 src/packager/tests/artifacts.py "$pkg"
cc -shared -fPIC src/packager/tests/activation_fault.c -o "$scratch/activation-fault.so" -ldl
cc -shared -fPIC src/packager/tests/fsync_fault.c -o "$scratch/fsync-fault.so" -ldl
python3 src/packager/tests/recovery.py "$pkg" "$scratch/activation-fault.so" "$scratch/fsync-fault.so"
python3 src/packager/tests/sdk.py "$wind" "$pkg"
if test "$1" = gnu; then
  for test in stage1 stage2; do
    python3 "src/packager/tests/$test.py" "$wind" "$pkg" --fsync-fault "$scratch/fsync-fault.so"
  done
  python3 src/packager/tests/stage3.py "$wind" "$pkg"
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
