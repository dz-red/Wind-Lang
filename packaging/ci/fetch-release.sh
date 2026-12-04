#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu

case "$1" in v2.0.0) ;; *) printf 'No recipes reviewed for %s\n' "$1" >&2; exit 1 ;; esac
cd "$2"
url="https://github.com/dz-red/Wind-Lang/releases/download/$1"
for file in SHA256SUMS wind-2.0.0-source.tar.gz wind-2.0.0-linux-x86_64.tar.gz; do
    curl --proto '=https' -fLsS --retry 3 "$url/$file" -o "$file"
done
printf '%s\n' \
    '1106171b8a0d376f3dd2ba3dc09c8b2308e5142ae8e99e217da754e64ad5918c  SHA256SUMS' \
    'f48291ada6169bbac5e27b901e79da1c6a00c9649edb20d29cd68b0555bb109f  wind-2.0.0-source.tar.gz' \
    '65f65942028fd80553e0b4aacf0ae674bef6aaa56a4d8670a9267ee99cc333db  wind-2.0.0-linux-x86_64.tar.gz' | sha256sum -c -
sha256sum --strict --ignore-missing -c SHA256SUMS
test "$(gzip -dc wind-2.0.0-source.tar.gz | git get-tar-commit-id)" = deb4d7d9569b53cd454fe06e466d7e26c99c2029
