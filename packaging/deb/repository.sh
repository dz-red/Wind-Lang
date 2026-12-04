#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu
export LC_ALL=C

if test "$#" -ne 4; then
    printf 'Usage: %s SUITE VERIFIED_ARTIFACT_DIR NEW_REPO_DIR KEY_FINGERPRINT\n' "$0" >&2
    exit 2
fi
suite=$1
artifacts=$(realpath "$2")
repo=$3
signer=$4
case "$suite" in
    bookworm|trixie|jammy|noble|resolute) ;;
    *) printf 'Unsupported APT suite: %s\n' "$suite" >&2; exit 2 ;;
esac
case "$signer" in ''|*[!0-9A-Fa-f]*) exit 2 ;; esac
test "${#signer}" -eq 40

upstream=${WIND_VERSION:-2.0.0}
version=${WIND_DEB_VERSION:-$upstream-1}
source_sha=${WIND_SOURCE_SHA256:-f48291ada6169bbac5e27b901e79da1c6a00c9649edb20d29cd68b0555bb109f}
binary=wind-lang_${version}_amd64.deb
changes=wind-lang_${version}_amd64.changes
orig=wind-lang_$upstream.orig.tar.gz
source_files="wind-lang_${version}.dsc wind-lang_${version}.debian.tar.xz $orig"
(
    cd "$artifacts"
    sha256sum --strict -c SHA256SUMS
    printf '%s  %s\n' "$source_sha" "$orig" | sha256sum -c -
    grep -Fx "Distribution: $suite" "$changes"
    test "$(dpkg-deb -f "$binary" Package)" = wind-lang
    test "$(dpkg-deb -f "$binary" Version)" = "$version"
    test "$(dpkg-deb -f "$binary" Architecture)" = amd64
)

mkdir -- "$repo"
cd "$repo"
pool=pool/main/w/wind-lang
dist=dists/$suite
mkdir -p "$pool" "$dist/main/binary-amd64" "$dist/main/source"
if test -n "${WIND_PREVIOUS_APT:-}" && test -d "$WIND_PREVIOUS_APT/pool"; then
    cp -a "$WIND_PREVIOUS_APT/pool/." pool/
fi
for file in "$binary" $source_files; do
    if test -e "$pool/$file"; then cmp -- "$artifacts/$file" "$pool/$file"
    else cp -- "$artifacts/$file" "$pool/"; fi
done
apt-ftparchive packages "$pool" > "$dist/main/binary-amd64/Packages"
apt-ftparchive sources "$pool" > "$dist/main/source/Sources"
gzip -nk "$dist/main/binary-amd64/Packages" "$dist/main/source/Sources"
apt-ftparchive -o APT::FTPArchive::Release::Origin=Wind \
    -o APT::FTPArchive::Release::Label=Wind \
    -o "APT::FTPArchive::Release::Suite=$suite" \
    -o "APT::FTPArchive::Release::Codename=$suite" \
    -o APT::FTPArchive::Release::Architectures=amd64 \
    -o APT::FTPArchive::Release::Components=main \
    release "$dist" > Release
mv Release "$dist/Release"
gpg --batch --local-user "$signer" --digest-algo SHA256 --clearsign --output "$dist/InRelease" "$dist/Release"
gpg --batch --local-user "$signer" --digest-algo SHA256 --detach-sign --armor --output "$dist/Release.gpg" "$dist/Release"
gpg --batch --export "$signer" > wind-archive-keyring.gpg
gpgv --keyring "$PWD/wind-archive-keyring.gpg" "$dist/InRelease"
