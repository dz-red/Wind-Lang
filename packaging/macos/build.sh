#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
stage=$1
out=$2
arch=$3
case "$arch" in x86_64|arm64) ;; *) exit 2 ;; esac
version=$(tr -d '\r\n' < "$root/VERSION")
test "$(uname -m)" = "$arch"
lipo "$stage/bin/wind" -verify_arch "$arch"
lipo "$stage/bin/wndpkg" -verify_arch "$arch"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir "$work/resources"
cp "$root/LICENSE" "$work/resources/LICENSE.txt"
sips -Z 160 "$root/logos/wind_1024x1024.png" --out "$work/resources/wind.png" >/dev/null
sed "s/__VERSION__/$version/g" "$root/packaging/macos/welcome.html" > "$work/resources/welcome.html"
sed -e "s/__VERSION__/$version/g" -e "s/__ARCH__/$arch/g" "$root/packaging/macos/distribution.xml" > "$work/distribution.xml"
mkdir "$work/scripts"
cp "$root/packaging/upgrade.sh" "$work/scripts/"
cat > "$work/scripts/postinstall" <<'EOF'
#!/bin/sh
exec /bin/sh "$(dirname "$0")/upgrade.sh" "$3/usr/local" darwin
EOF
chmod 755 "$work/scripts/postinstall"
pkgbuild --scripts "$work/scripts" --root "$stage" --identifier io.github.dz-red.wind --version "$version" \
    --install-location /usr/local --ownership recommended "$work/wind-core.pkg"
productbuild --distribution "$work/distribution.xml" --resources "$work/resources" \
    --package-path "$work" "$out/wind-$version-macos-$arch.pkg"
