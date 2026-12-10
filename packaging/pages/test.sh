#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu
export LC_ALL=C

target=$1 family=$2 suite=$3 base=$4 previous=${5:-}
pins=/pins/$family/$suite
repo=$base/$family/$suite
export DEBIAN_FRONTEND=noninteractive
mode=auto
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
export XDG_CONFIG_HOME=$work/xdg-config
mkdir "$XDG_CONFIG_HOME"
printf '[Default Applications]\ntext/x-wind=sentinel.desktop;\ntext/x-windbind=sentinel.desktop;\n' > "$XDG_CONFIG_HOME/mimeapps.list"
sha256sum "$XDG_CONFIG_HOME/mimeapps.list" > original-mimeapps.sha256

case "$family:$target" in
apt:*)
    apt-get update
    apt-get install -y --no-install-recommends curl ca-certificates clang libclang-dev libgc-dev
    key=wind-archive-keyring.gpg
    ;;
rpm:fedora-*)
    command -v curl >/dev/null || dnf install -y curl
    dnf install -y clang clang-devel gc-devel
    key=wind-rpm.asc
    ;;
    rpm:opensuse-*)
        if test "$target" = opensuse-tumbleweed; then
            sed -i 's|http://download.opensuse.org/tumbleweed/|https://downloadcontentcdn.opensuse.org/tumbleweed/|g' /etc/zypp/repos.d/*.repo
        fi
        zypper -n refresh
        zypper -n install -y curl clang clang-devel gc-devel
        key=wind-rpm.asc
        ;;
apk:*) apk add curl clang clang-dev gc-dev; key=wind-apk.rsa.pub; mode=explicit ;;
xbps:*)
    xbps-install -Suy xbps
    xbps-install -Sy curl clang21-devel libclang21 gc-devel python3
    key=wind-xbps.pem
    mode=explicit
    ;;
*) exit 2 ;;
esac

configure() {
    url=$1
    curl --fail --silent --show-error --retry 3 "$url/$key" -o "$key"
    sha256sum -c "$pins/KEY-SHA256"
    case "$family:$target" in
    apt:*)
        install -Dm644 "$key" /etc/apt/keyrings/wind.gpg
        printf '%s\n' 'Types: deb deb-src' "URIs: $url" "Suites: $suite" 'Components: main' \
            'Signed-By: /etc/apt/keyrings/wind.gpg' > /etc/apt/sources.list.d/wind.sources
        apt-get update
        apt-cache showsrc wind-lang >/dev/null
        ;;
    rpm:*)
        install -Dm644 "$key" /etc/pki/wind-rpm.asc
        rpm --import /etc/pki/wind-rpm.asc
        case "$target" in
        fedora-*) dir=/etc/yum.repos.d ;;
        *) dir=/etc/zypp/repos.d ;;
        esac
        printf '%s\n' '[wind]' 'name=Wind' "baseurl=$url" 'enabled=1' 'gpgcheck=1' \
            'repo_gpgcheck=1' 'pkg_gpgcheck=1' 'gpgkey=file:///etc/pki/wind-rpm.asc' > "$dir/wind.repo"
        case "$target" in
        fedora-*) dnf makecache --refresh -y ;;
        *) zypper -n refresh -f wind ;;
        esac
        ;;
    apk:*)
        install -m644 "$key" /etc/apk/keys/wind-apk.rsa.pub
        apk update --repository "$url"
        ;;
    xbps:*)
        fingerprint=$(cat "$pins/KEY-FINGERPRINT")
        install -d /var/db/xbps/keys
        python3 - "$fingerprint" "$key" <<'PY'
import pathlib, plistlib, subprocess, sys

fingerprint, name = sys.argv[1:]
key = pathlib.Path(name).read_bytes()
bits = subprocess.check_output(["openssl", "pkey", "-pubin", "-in", name, "-noout", "-text"]).split()[1]
path = pathlib.Path("/var/db/xbps/keys", f"{fingerprint}.plist")
path.write_bytes(plistlib.dumps({"public-key": key, "public-key-size": int(bits[1:]),
                               "signature-by": "Wind Linux Packages"}))
PY
        xbps-install -S -R "$url" </dev/null
        ;;
    esac
}

manage() {
    op=$1
    case "$family:$target:$op" in
    apt:*:add) apt-get install -y wind-lang ;;
    apt:*:update) apt-get install -y --only-upgrade wind-lang ;;
    apt:*:reinstall) apt-get install -y --reinstall wind-lang ;;
    apt:*:remove) apt-get purge -y wind-lang ;;
    rpm:fedora-*:add) dnf install -y wind-lang ;;
    rpm:fedora-*:update) dnf upgrade -y wind-lang ;;
    rpm:fedora-*:reinstall) dnf reinstall -y wind-lang ;;
    rpm:fedora-*:remove) dnf remove -y wind-lang ;;
    rpm:opensuse-*:add) zypper -n install -y --from wind wind-lang ;;
    rpm:opensuse-*:update) zypper -n update -y wind-lang ;;
    rpm:opensuse-*:reinstall) zypper -n install -y --force --from wind wind-lang ;;
    rpm:opensuse-*:remove) zypper -n remove -y wind-lang ;;
    apk:*:add) apk add --repository "$url" wind-lang ;;
    apk:*:update) apk upgrade --repository "$url" wind-lang ;;
    apk:*:reinstall) apk fix --repository "$url" wind-lang ;;
    apk:*:remove) apk del wind-lang ;;
    xbps:*:add) xbps-install -y -R "$url" wind-lang ;;
    xbps:*:update) xbps-install -uy -R "$url" wind-lang ;;
    xbps:*:reinstall) xbps-install -fy -R "$url" wind-lang ;;
    xbps:*:remove) xbps-remove -y wind-lang ;;
    *) exit 2 ;;
    esac
}

if test -n "$previous"; then
    if test -d /pins/previous-pins; then pins=/pins/previous-pins/$family/$suite; fi
    configure "$previous/$family/$suite"
    manage add
    test "$(wind --version)" = "Wind $WIND_PREVIOUS_VERSION"
    pins=/pins/$family/$suite
    configure "$repo"
    manage update
else
    configure "$repo"
    manage add
fi
if test "$WIND_VERSION" != 2.0.0; then sh /recipes/ci/file-types.sh installed /usr/share; fi
sh /recipes/ci/smoke-linux.sh "$mode"
manage reinstall
if test "$WIND_VERSION" != 2.0.0; then sh /recipes/ci/file-types.sh installed /usr/share; fi
test "$(wind --version)" = "Wind $WIND_VERSION"
manage remove
test ! -e /usr/bin/wind
test ! -e /usr/share/wind/runtime/hosted.c
test ! -e /usr/share/licenses/wind/Wind-Output-and-Runtime-Exception.txt
sh /recipes/ci/file-types.sh removed /usr/share
sha256sum -c original-mimeapps.sha256
