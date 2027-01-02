#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu

family=$1
phase=$2
recipes=${RECIPES:-/recipes}
input=${INPUT:-/input}
output=${OUTPUT:-/out}
version=${WIND_VERSION:?}
source="wind-$version-source.tar.gz"
binary="wind-$version-linux-x86_64.tar.gz"
export LC_ALL=C

installed_types() {
    sh "$recipes/ci/file-types.sh" installed /usr/share
}

suse_refresh() {
    if test "$(. /etc/os-release; printf '%s' "$ID")" = opensuse-tumbleweed; then
        sed -i 's|http://download.opensuse.org/tumbleweed/|https://downloadcontentcdn.opensuse.org/tumbleweed/|g' /etc/zypp/repos.d/*.repo
    fi
    for delay in 2 5 10; do
        if zypper -n refresh -f; then break; fi
        sleep "$delay"
    done
    zypper -n refresh
    if test "$(. /etc/os-release; printf '%s' "$ID")" = opensuse-tumbleweed; then
        zypper -n dup -y
    fi
}

removed() {
    test ! -e /usr/bin/wndpkg
    test ! -e /usr/bin/wndpkg-clang
    test ! -e /usr/bin/wind
    test ! -e /usr/share/wind/runtime/hosted.c
    test ! -e /usr/share/licenses/wind/Wind-Output-and-Runtime-Exception.txt
    sh "$recipes/ci/file-types.sh" removed /usr/share
}

case "$family:$phase" in
arch:build)
    pacman-key --init
    pacman-key --populate archlinux
    pacman -Syu --noconfirm --needed base-devel clang curl openssl libarchive cjson namcap shared-mime-info hicolor-icon-theme
    useradd -m builder
    for name in wind-lang wind-lang-bin; do
        work=$(mktemp -d)
        cp "$recipes/arch/$name/PKGBUILD" "$work/"
        cp "$input/$source" "$input/$binary" "$work/"
        chown -R builder:builder "$work"
        cd "$work"
        runuser -u builder -- makepkg --printsrcinfo > generated
        diff -u "$recipes/arch/$name/.SRCINFO" generated
        runuser -u builder -- makepkg --noconfirm
        for pkg in "$name-$version-"*.pkg.tar.*; do
            case "$pkg" in *.sig) continue ;; esac
            cp "$pkg" "$output/"
        done
        if ! namcap PKGBUILD "$name-$version-"*.pkg.tar.* > "$output/$name-namcap.txt" 2>&1 ||
            grep -Eq '(^| )E:' "$output/$name-namcap.txt"; then
            cat "$output/$name-namcap.txt"; exit 1
        fi
    done
    ;;
arch:test)
    pacman-key --init
    pacman-key --populate archlinux
    pacman -Syu --noconfirm --needed clang gc
    pacman -U --noconfirm "$input/previous/wind-lang-2.0.1-1-x86_64.pkg.tar.zst"
    test "$(wind --version)" = 'Wind 2.0.1'
    pacman -U --noconfirm "$output/wind-lang-$version-"*.pkg.tar.zst
    installed_types
    sh "$recipes/ci/smoke-linux.sh"
    if pacman -U --noconfirm "$output/wind-lang-bin-$version-"*.pkg.tar.zst > /tmp/arch-conflict 2>&1; then
        printf '%s\n' 'Both Wind variants were accepted' >&2
        exit 1
    fi
    cat /tmp/arch-conflict
    grep -F 'are in conflict' /tmp/arch-conflict
    pacman -U --noconfirm "$output/wind-lang-$version-"*.pkg.tar.zst
    installed_types
    test "$(wind --version)" = "Wind $version"
    pacman -R --noconfirm wind-lang
    removed
    pacman -U --noconfirm "$input/previous/wind-lang-bin-2.0.1-1-x86_64.pkg.tar.zst"
    test "$(wind --version)" = 'Wind 2.0.1'
    pacman -U --noconfirm "$output/wind-lang-bin-$version-"*.pkg.tar.zst
    installed_types
    if pacman -Qq | grep -Fx wind-lang; then exit 1; fi
    test "$(sha256sum /usr/bin/wind | cut -d ' ' -f1)" = "$(bsdtar -xOf "$input/$binary" ./bin/wind | sha256sum | cut -d ' ' -f1)"
    sh "$recipes/ci/smoke-linux.sh"
    pacman -U --noconfirm "$output/wind-lang-bin-$version-"*.pkg.tar.zst
    installed_types
    pacman -R --noconfirm wind-lang-bin
    removed
    ;;
deb:build)
    export DEBIAN_FRONTEND=noninteractive
    apt-get update
    apt-get install -y --no-install-recommends build-essential debhelper libclang-dev libssl-dev libcurl4-openssl-dev libarchive-dev libcjson-dev lintian
    useradd -m builder
    cd /home/builder
    cp "$input/$source" "wind-lang_$version.orig.tar.gz"
    tar -xf "wind-lang_$version.orig.tar.gz"
    cp -a "$recipes/deb/debian" wind-source/
    chmod 755 wind-source/debian/rules
    series=$(. /etc/os-release; printf '%s' "$VERSION_CODENAME")
    sed -i "1s/) unstable;/) $series;/" wind-source/debian/changelog
    chown -R builder:builder /home/builder
    cd wind-source
    runuser -u builder -- dpkg-buildpackage -us -uc
    cd ..
    if ! runuser -u builder -- lintian --fail-on error wind-lang_*_amd64.changes > "$output/lintian.txt" 2>&1; then
        cat "$output/lintian.txt"; exit 1
    fi
    cp ./*.deb ./*.dsc ./*.debian.tar.* ./*.orig.tar.gz ./*.buildinfo ./*.changes "$output/"
    ;;
deb:test)
    export DEBIAN_FRONTEND=noninteractive
    apt-get update
    apt-get install -y --no-install-recommends apt-utils gnupg gpgv
    series=$(. /etc/os-release; printf '%s' "$VERSION_CODENAME")
    GNUPGHOME=$(mktemp -d)
    export GNUPGHOME
    trap 'rm -rf "$GNUPGHOME"' EXIT
    gpg --batch --pinentry-mode loopback --passphrase '' --quick-generate-key 'Wind APT CI' rsa2048 sign 1d
    signer=$(gpg --batch --with-colons --list-secret-keys | awk -F: '$1 == "fpr" { print $10; exit }')
    repo=/tmp/wind-apt
    set -- "$output"/wind-lang_"$version"-*_amd64.deb
    test "$#" -eq 1
    deb=$1
    deb_version=$(dpkg-deb -f "$deb" Version)
    WIND_VERSION=$version WIND_DEB_VERSION=$deb_version WIND_SOURCE_SHA256=$(sha256sum "$input/$source" | cut -d ' ' -f1) \
        sh "$recipes/deb/repository.sh" "$series" "$output" "$repo" "$signer"
    install -Dm644 "$repo/wind-archive-keyring.gpg" /etc/apt/keyrings/wind-archive-keyring.gpg
    printf '%s\n' 'Types: deb deb-src' "URIs: file:$repo" "Suites: $series" 'Components: main' \
        'Signed-By: /etc/apt/keyrings/wind-archive-keyring.gpg' > /etc/apt/sources.list.d/wind.sources
    apt-get update
    apt-cache showsrc wind-lang | grep -Fx "Version: $deb_version"
    apt-get install -y --no-install-recommends clang libgc-dev wind-lang
    installed_types
    sh "$recipes/ci/smoke-linux.sh"
    apt-get install -y --reinstall wind-lang
    installed_types
    test "$(wind --version)" = "Wind $version"
    apt-get purge -y wind-lang
    removed
    rm /etc/apt/sources.list.d/wind.sources
    apt-get update
    apt-get install -y --no-install-recommends "$deb"
    installed_types
    test "$(wind --version)" = "Wind $version"
    apt-get purge -y wind-lang
    removed
    ;;
fedora:build|suse:build)
    if test "$family" = fedora; then
        dnf install -y gcc make clang-devel 'pkgconfig(libcurl)' 'pkgconfig(libcrypto)' 'pkgconfig(libarchive)' 'pkgconfig(libcjson)' rpm-build rpmlint rpm-sign gnupg2
    else
        suse_refresh
        zypper -n install -y gcc make clang clang-devel 'pkgconfig(libcurl)' 'pkgconfig(libcrypto)' 'pkgconfig(libarchive)' 'pkgconfig(libcjson)' rpm-build rpmlint gpg2
    fi
    top=$(mktemp -d)
    mkdir "$top/SOURCES"
    cp "$input/$source" "$top/SOURCES/"
    rpmbuild -ba --define "_topdir $top" "$recipes/rpm/wind-lang.spec"
    cp "$top"/RPMS/x86_64/*.rpm "$top"/SRPMS/*.rpm "$output/"
    test -f "$output"/wind-lang-"$version"-*.x86_64.rpm
    lint=wind-lang.rpmlintrc
    if test "$family" = suse; then lint=wind-lang-suse.rpmlintrc; fi
    if ! rpmlint -r "$recipes/rpm/$lint" "$recipes/rpm/wind-lang.spec" "$output"/*.rpm > "$output/rpmlint.txt" 2>&1; then
        cat "$output/rpmlint.txt"; exit 1
    fi
    GNUPGHOME=$(mktemp -d)
    export GNUPGHOME
    trap 'rm -rf "$GNUPGHOME"' EXIT
    gpg --batch --pinentry-mode loopback --passphrase '' --quick-generate-key 'Wind Packaging CI' rsa2048 sign 1d
    signer=$(gpg --batch --with-colons --list-secret-keys | awk -F: '$1 == "fpr" { print $10; exit }')
    test -n "$signer"
    gpg --batch --armor --export "$signer" > "$output/ci-rpm-key.asc"
    rpmsign --define '_openpgp_sign gpg' --define "_openpgp_sign_id $signer" \
        --define "_gpg_name $signer" --addsign "$output"/wind-lang-"$version"-*.x86_64.rpm
    ;;
fedora:test|suse:test)
    rpm --import "$output/ci-rpm-key.asc"
    rpm --checksig "$output"/wind-lang-"$version"-*.x86_64.rpm
    if test "$family" = fedora; then
        dnf --setopt=localpkg_gpgcheck=1 install -y clang gc-devel "$output"/wind-lang-"$version"-*.x86_64.rpm
    else
        suse_refresh
        zypper -n install -y clang gc-devel "$output"/wind-lang-"$version"-*.x86_64.rpm
    fi
    installed_types
    sh "$recipes/ci/smoke-linux.sh"
    rpm -U --replacepkgs "$output"/wind-lang-"$version"-*.x86_64.rpm
    installed_types
    test "$(wind --version)" = "Wind $version"
    rpm -e wind-lang
    removed
    ;;
alpine:build)
    apk add alpine-sdk clang-dev curl-dev openssl-dev libarchive-dev cjson-dev
    mkdir /build /build/distfiles
    cp "$recipes/alpine/APKBUILD" /build/
    cp "$input/$source" /build/distfiles/
    cd /build
    abuild-keygen -an
    cp /root/.abuild/*.rsa.pub /etc/apk/keys/
    SRCDEST=/build/distfiles abuild -F -r
    cp /root/packages/x86_64/wind-lang-"$version"-r*.apk "$output/"
    cp /root/packages/x86_64/APKINDEX.tar.gz "$output/"
    cp /root/.abuild/*.rsa.pub "$output/"
    ;;
alpine:test)
    cp "$output"/*.rsa.pub /etc/apk/keys/
    mkdir -p /tmp/wind-apk/x86_64
    cp "$output"/*.apk "$output/APKINDEX.tar.gz" /tmp/wind-apk/x86_64/
    printf '%s\n' /tmp/wind-apk >> /etc/apk/repositories
    apk add clang gc-dev shared-mime-info hicolor-icon-theme wind-lang
    installed_types
    sh "$recipes/ci/smoke-linux.sh"
    apk fix wind-lang
    installed_types
    test "$(wind --version)" = "Wind $version"
    apk del wind-lang
    removed
    ;;
void:build)
    xbps-install -Suy xbps
    xbps-install -Sy git bash xtools base-devel
    id builder >/dev/null 2>&1 || useradd -m builder
    usermod -aG xbuilder builder
    void_tree=df9bad0942905a92f3c48db955bdf970e78d080c
    runuser -u builder -- git init /home/builder/wind-void-packages
    cd /home/builder/wind-void-packages
    runuser -u builder -- git fetch --depth 1 https://github.com/void-linux/void-packages.git "$void_tree"
    runuser -u builder -- git checkout --detach FETCH_HEAD
    test ! -e srcpkgs/wind-lang
    cp -R "$recipes/void/wind-lang" srcpkgs/
    mkdir -p "hostdir/sources/wind-lang-$version"
    cp "$input/$source" "hostdir/sources/wind-lang-$version/"
    chown -R builder:builder srcpkgs/wind-lang hostdir
    printf '%s\n' 'XBPS_CHROOT_CMD=uchroot' > etc/conf
    runuser -u builder -- ./xbps-src binary-bootstrap
    runuser -u builder -- ./xbps-src -1 -Q pkg wind-lang
    cp hostdir/binpkgs/wind-lang-"$version"*.xbps "$output/"
    ;;
void:test)
    xbps-install -Suy xbps
    xbps-install -Sy clang21 gc-devel
    repo=$(mktemp -d)
    cp "$output"/wind-lang-"$version"*.xbps "$repo/"
    xbps-rindex -a "$repo"/*.xbps
    xbps-install -y -R "$repo" wind-lang
    installed_types
    sh "$recipes/ci/smoke-linux.sh"
    xbps-install -fy -R "$repo" wind-lang
    installed_types
    test "$(wind --version)" = "Wind $version"
    xbps-remove -y wind-lang
    removed
    ;;
*) printf 'Unsupported test: %s %s\n' "$family" "$phase" >&2; exit 1 ;;
esac
