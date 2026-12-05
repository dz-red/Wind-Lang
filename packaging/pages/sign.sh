#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu
export LC_ALL=C

family=$1
suite=$2
version=$3
input=/input
repo=/site/$family/$suite
previous=/previous/$family/$suite
umask 022

(cd "$input" && sha256sum --strict -c SHA256SUMS)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

gpg_setup() {
    GNUPGHOME=$work/gnupg
    export GNUPGHOME
    install -d -m 700 "$GNUPGHOME"
    gpg --batch --quiet --import /key/key
    signer=$(gpg --batch --with-colons --list-secret-keys | awk -F: '$1 == "fpr" { print $10 }')
    test "${#signer}" -eq 40
}

retain() {
    mkdir -p "$repo"
    if test -d "$previous/packages"; then cp -a "$previous/packages" "$repo/"; fi
    mkdir -p "$repo/packages"
}

case "$family" in
apt)
    gpg_setup
    mkdir -p "$(dirname "$repo")"
    set -- "$input"/wind-lang_"$version"-*_amd64.deb
    test "$#" -eq 1
    WIND_VERSION=$version WIND_DEB_VERSION=$(dpkg-deb -f "$1" Version) WIND_PREVIOUS_APT=$previous \
        WIND_SOURCE_SHA256=$WIND_SOURCE_SHA256 \
        sh /recipes/deb/repository.sh "$suite" "$input" "$repo" "$signer"
    printf '%s\n' "$signer" > "$repo/KEY-FINGERPRINT"
    key=wind-archive-keyring.gpg
    ;;
rpm)
    gpg_setup
    retain
    set -- "$input"/wind-lang-"$version"-*.x86_64.rpm "$input"/wind-lang-"$version"-*.src.rpm
    for package do
        dest=$repo/packages/$(basename "$package")
        test ! -e "$dest"
        cp "$package" "$dest"
        rpmsign --delsign "$dest"
        rpmsign --define '_openpgp_sign gpg' --define "_openpgp_sign_id $signer" \
            --define "_gpg_name $signer" --rpmv4 --addsign "$dest"
    done
    gpg --batch --armor --export "$signer" > "$repo/wind-rpm.asc"
    rpmkeys --import "$repo/wind-rpm.asc"
    rpmkeys --checksig "$repo/packages/"*.rpm
    createrepo_c --checksum sha256 "$repo"
    gpg --batch --local-user "$signer" --digest-algo SHA256 --armor --detach-sign \
        --output "$repo/repodata/repomd.xml.asc" "$repo/repodata/repomd.xml"
    cp "$repo/wind-rpm.asc" "$repo/repodata/repomd.xml.key"
    gpg --batch --verify "$repo/repodata/repomd.xml.asc" "$repo/repodata/repomd.xml"
    printf '%s\n' "$signer" > "$repo/KEY-FINGERPRINT"
    key=wind-rpm.asc
    ;;
apk)
    mkdir -p "$repo/x86_64"
    if test -d "$previous/x86_64"; then cp -a "$previous/x86_64/"*.apk "$repo/x86_64/"; fi
    set -- "$input"/wind-lang-"$version"-r*.apk
    test "$#" -eq 1
    dest=$repo/x86_64/$(basename "$1")
    test ! -e "$dest"
    install -m 600 /key/key "$work/wind-apk.rsa"
    openssl pkey -in "$work/wind-apk.rsa" -pubout -out "$repo/wind-apk.rsa.pub"
    install -m 644 "$repo/wind-apk.rsa.pub" /etc/apk/keys/wind-apk.rsa.pub
    python3 /recipes/pages/apk-parts.py "$1" "$work/control.gz" "$work/data.gz"
    abuild-sign -t RSA256 -k "$work/wind-apk.rsa" -p "$repo/wind-apk.rsa.pub" "$work/control.gz"
    cat "$work/control.gz" "$work/data.gz" > "$dest"
    cd "$repo/x86_64"
    apk index -o APKINDEX.tar.gz ./*.apk
    abuild-sign -t RSA256 -k "$work/wind-apk.rsa" -p "$repo/wind-apk.rsa.pub" "$repo/x86_64/APKINDEX.tar.gz"
    key=wind-apk.rsa.pub
    ;;
xbps)
    mkdir -p "$repo"
    if test -d "$previous"; then
        cp -a "$previous/"*.xbps "$previous/"*.xbps.sig2 "$repo/"
    fi
    set -- "$input"/wind-lang-"$version"_*.xbps
    test "$#" -eq 1
    dest=$repo/$(basename "$1")
    test ! -e "$dest"
    cp "$1" "$dest"
    openssl pkey -in /key/key -pubout -out "$repo/wind-xbps.pem"
    xbps-rindex -a "$repo/"*.xbps
    xbps-rindex --sign --signedby 'Wind Linux Packages' --privkey /key/key "$repo"
    xbps-rindex --sign-pkg --privkey /key/key "$dest"
    ssh-keygen -i -m PKCS8 -f "$repo/wind-xbps.pem" > "$work/xbps.pub"
    ssh-keygen -E md5 -lf "$work/xbps.pub" | awk '{sub(/^MD5:/,"",$2); print $2}' > "$repo/KEY-FINGERPRINT"
    key=wind-xbps.pem
    ;;
*) exit 2 ;;
esac
(cd "$repo" && sha256sum "$key" > KEY-SHA256)
if test "$family" = apk; then cut -d ' ' -f1 "$repo/KEY-SHA256" > "$repo/KEY-FINGERPRINT"; fi
if test -r "$previous/KEY-SHA256"; then (cd "$repo" && sha256sum -c "$previous/KEY-SHA256"); fi
