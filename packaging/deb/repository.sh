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

version=2.0.0-1
binary=wind-lang_${version}_amd64.deb
changes=wind-lang_${version}_amd64.changes
orig=wind-lang_2.0.0.orig.tar.gz
source_files="wind-lang_${version}.dsc wind-lang_${version}.debian.tar.xz $orig"
(
    cd "$artifacts"
    sha256sum --strict -c SHA256SUMS
    printf '%s  %s\n' f48291ada6169bbac5e27b901e79da1c6a00c9649edb20d29cd68b0555bb109f "$orig" | sha256sum -c -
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
for file in "$binary" $source_files; do
    cp -- "$artifacts/$file" "$pool/"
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
