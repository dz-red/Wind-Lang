#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu

tag=$1
printf '%s\n' "$tag" | LC_ALL=C grep -Exq 'v(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)'
version=${tag#v}
source=wind-$version-source.tar.gz
binary=wind-$version-linux-x86_64.tar.gz
manifest=$(realpath "$(dirname "$0")/releases/$tag.sha256")
if ! test -r "$manifest"; then
    printf 'No recipes reviewed for %s\n' "$tag" >&2
    exit 1
fi
cd "$2"
url="https://github.com/dz-red/Wind-Lang/releases/download/$tag"
for file in SHA256SUMS "$source" "$binary"; do
    awk -v file="$file" '$2 == file { print; n++ } END { exit n != 1 }' "$manifest" > .asset.sha256
    curl --proto '=https' -fLsS --retry 3 "$url/$file" -o "$file"
    sha256sum --strict -c .asset.sha256
done
for file in "$source" "$binary"; do
    awk -v file="$file" '$2 == file { print; n++ } END { exit n != 1 }' SHA256SUMS > .asset.sha256
    sha256sum --strict -c .asset.sha256
done
rm .asset.sha256
remote=https://github.com/dz-red/Wind-Lang.git
commit=$(git ls-remote "$remote" "refs/tags/$tag" "refs/tags/$tag^{}" | awk 'END {print $1}')
printf '%s\n' "$commit" | LC_ALL=C grep -Exq '[0-9a-f]{40}'
if test "$tag" = v2.0.0; then test "$commit" = deb4d7d9569b53cd454fe06e466d7e26c99c2029; fi
test "$(gzip -dc "$source" | git get-tar-commit-id)" = "$commit"
test "$(tar -xOf "$source" wind-source/VERSION)" = "$version"
