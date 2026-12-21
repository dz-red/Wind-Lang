#!/bin/sh
# Build WindFetch with its small, statically linked Linux adapter.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
repo=$(CDPATH= cd -- "$here/../.." && pwd)
mode=build
if [ "${1:-}" = check ]; then
    mode=check
    shift
fi
build=$(mktemp -d "${TMPDIR:-/tmp}/windfetch-native.XXXXXXXX")
trap 'rm -rf -- "$build"' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
export WNDPKG_STORE="$build/store"
cp "$here/windfetch.wnd" "$build/"
(
    cd "$build"
    for package in fetchio fetchcmd fetchsys native; do
        "${WNDPKG:-$repo/wndpkg}" install --offline --local "$here/$package"
    done
)
"${WIND:-$repo/wind}" "$mode" "$@" "$build/windfetch.wnd"
