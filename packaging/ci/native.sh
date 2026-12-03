#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu

family=$1
phase=$2
recipes=${RECIPES:-/recipes}
input=${INPUT:-/input}
output=${OUTPUT:-/out}
version=2.0.0
source="wind-$version-source.tar.gz"
binary="wind-$version-linux-x86_64.tar.gz"
export LC_ALL=C

removed() {
    test ! -e /usr/bin/wind
    test ! -e /usr/share/wind/runtime/hosted.c
    test ! -e /usr/share/licenses/wind/Wind-Output-and-Runtime-Exception.txt
}

case "$family:$phase" in
arch:build)
    pacman -Syu --noconfirm --needed base-devel clang namcap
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
        namcap PKGBUILD "$name-$version-"*.pkg.tar.* | tee "$output/$name-namcap.txt"
        if grep -Eq '(^| )E:' "$output/$name-namcap.txt"; then exit 1; fi
    done
    ;;
arch:test)
    pacman -Syu --noconfirm --needed clang gc
    pacman -U --noconfirm "$output/wind-lang-$version-"*.pkg.tar.zst
    sh "$recipes/ci/smoke-linux.sh" auto
    pacman -U --noconfirm "$output/wind-lang-bin-$version-"*.pkg.tar.zst
    if pacman -Q wind-lang; then exit 1; fi
    test "$(sha256sum /usr/bin/wind | cut -d ' ' -f1)" = "$(bsdtar -xOf "$input/$binary" ./bin/wind | sha256sum | cut -d ' ' -f1)"
    sh "$recipes/ci/smoke-linux.sh" auto
    pacman -R --noconfirm wind-lang-bin
    removed
    ;;
deb:build)
    export DEBIAN_FRONTEND=noninteractive
    apt-get update
    apt-get install -y --no-install-recommends build-essential debhelper libclang-dev lintian
    useradd -m builder
    cd /home/builder
    cp "$input/$source" "wind-lang_$version.orig.tar.gz"
    tar -xf "wind-lang_$version.orig.tar.gz"
    cp -a "$recipes/deb/debian" wind-source/
    chmod 755 wind-source/debian/rules
    case "$(. /etc/os-release; printf '%s' "$ID")" in
        ubuntu)
            series=$(. /etc/os-release; printf '%s' "$VERSION_CODENAME")
            sed -i "1s/) unstable;/) $series;/" wind-source/debian/changelog
            ;;
    esac
    chown -R builder:builder /home/builder
    cd wind-source
    runuser -u builder -- dpkg-buildpackage -us -uc
    cd ..
    if ! lintian --fail-on error "wind-lang_${version}-1_amd64.changes" > "$output/lintian.txt" 2>&1; then
        cat "$output/lintian.txt"; exit 1
    fi
    cp ./*.deb ./*.dsc ./*.debian.tar.* ./*.orig.tar.gz ./*.buildinfo ./*.changes "$output/"
    ;;
deb:test)
    export DEBIAN_FRONTEND=noninteractive
    apt-get update
    apt-get install -y --no-install-recommends clang libclang-dev libgc-dev "$output/wind-lang_${version}-1_amd64.deb"
    sh "$recipes/ci/smoke-linux.sh" auto
    apt-get install -y --reinstall "$output/wind-lang_${version}-1_amd64.deb"
    test "$(wind --version)" = "Wind $version"
    apt-get purge -y wind-lang
    removed
    ;;
fedora:build|suse:build)
    if test "$family" = fedora; then
        dnf install -y gcc make clang-devel rpm-build rpmlint
    else
        zypper -n refresh
        zypper -n install -y gcc make clang clang-devel rpm-build rpmlint
    fi
    top=$(mktemp -d)
    mkdir "$top/SOURCES"
    cp "$input/$source" "$top/SOURCES/"
    rpmbuild -ba --define "_topdir $top" "$recipes/rpm/wind-lang.spec"
    cp "$top"/RPMS/x86_64/*.rpm "$top"/SRPMS/*.rpm "$output/"
    test -f "$output"/wind-lang-"$version"-*.x86_64.rpm
    if ! rpmlint -r "$recipes/rpm/wind-lang.rpmlintrc" "$recipes/rpm/wind-lang.spec" "$output"/*.rpm > "$output/rpmlint.txt" 2>&1; then
        cat "$output/rpmlint.txt"; exit 1
    fi
    ;;
fedora:test|suse:test)
    if test "$family" = fedora; then
        dnf install -y clang clang-devel gc-devel "$output"/wind-lang-"$version"-*.x86_64.rpm
    else
        zypper -n refresh
        zypper -n install -y clang clang-devel gc-devel "$output"/wind-lang-"$version"-*.x86_64.rpm
    fi
    sh "$recipes/ci/smoke-linux.sh" auto
    rpm -U --replacepkgs "$output"/wind-lang-"$version"-*.x86_64.rpm
    test "$(wind --version)" = "Wind $version"
    rpm -e wind-lang
    removed
    ;;
alpine:build)
    apk add alpine-sdk clang-dev
    mkdir /build
    cp "$recipes/alpine/APKBUILD" "$input/$source" /build/
    cd /build
    abuild-keygen -an
    cp /root/.abuild/*.rsa.pub /etc/apk/keys/
    abuild -F -r
    cp /root/packages/x86_64/wind-lang-"$version"-r0.apk "$output/"
    cp /root/.abuild/*.rsa.pub "$output/"
    ;;
alpine:test)
    cp "$output"/*.rsa.pub /etc/apk/keys/
    apk add clang clang-dev gc-dev "$output/wind-lang-$version-r0.apk"
    sh "$recipes/ci/smoke-linux.sh" explicit
    apk fix wind-lang
    test "$(wind --version)" = "Wind $version"
    apk del wind-lang
    removed
    ;;
void:build)
    xbps-install -Suy xbps
    xbps-install -Sy git bash xtools base-devel shadow util-linux
    id builder >/dev/null 2>&1 || useradd -m builder
    runuser -u builder -- git clone --depth 1 https://github.com/void-linux/void-packages.git /home/builder/wind-void-packages
    cd /home/builder/wind-void-packages
    test ! -e srcpkgs/wind-lang
    cp -R "$recipes/void/wind-lang" srcpkgs/
    mkdir -p "hostdir/sources/wind-lang-$version"
    cp "$input/$source" "hostdir/sources/wind-lang-$version/"
    chown -R builder:builder srcpkgs/wind-lang hostdir
    printf '%s\n' 'XBPS_CHROOT_CMD=uchroot' > etc/conf
    runuser -u builder -- ./xbps-src binary-bootstrap
    runuser -u builder -- ./xbps-src -Q pkg wind-lang
    cp hostdir/binpkgs/wind-lang-"$version"*.xbps "$output/"
    ;;
void:test)
    xbps-install -Suy xbps
    xbps-install -Sy clang libclang-devel gc-devel
    xbps-rindex -a "$output"/wind-lang-"$version"*.xbps
    xbps-install -y -R "$output" wind-lang
    sh "$recipes/ci/smoke-linux.sh" explicit
    xbps-install -fy -R "$output" wind-lang
    test "$(wind --version)" = "Wind $version"
    xbps-remove -y wind-lang
    removed
    ;;
*) printf 'Unsupported test: %s %s\n' "$family" "$phase" >&2; exit 1 ;;
esac
