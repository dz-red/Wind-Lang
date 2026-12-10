#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail
set +x
export LC_ALL=C

previous=$(git -C previous rev-parse HEAD)
old_tag=
if [[ -f previous/RELEASE.txt ]]; then
    old_tag=$(<previous/RELEASE.txt)
    [[ $old_tag =~ ^v[0-9]+\.[0-9]+\.[0-9]+$ ]]
fi
printf 'parent=%s\n' "$previous" >> "$GITHUB_OUTPUT"
mkdir site
if [[ $PUBLISH == true && $old_tag == "$TAG" ]]; then
    test "$(<previous/BUILD-RUN.txt)" = "$RUN_ID"
    cp -a previous/{apt,rpm,apk,xbps,index.html,RELEASE.txt,BUILD-RUN.txt,SHA256SUMS} site/
    if [[ -d previous/archive ]]; then cp -a previous/archive site/; fi
    (cd site && sha256sum --strict -c SHA256SUMS)
    exit 0
fi
if [[ $PUBLISH == true && -n $old_tag ]]; then
    test "$(printf '%s\n%s\n' "$old_tag" "$TAG" | sort -V | tail -n 1)" = "$TAG"
    printf 'previous=%s\n' "$old_tag" >> "$GITHUB_OUTPUT"
    mkdir -p "site/archive/$old_tag"
    if [[ -d previous/archive ]]; then cp -a previous/archive/. site/archive/; fi
    cp -a previous/{apt,rpm,apk,xbps,index.html,RELEASE.txt,BUILD-RUN.txt,SHA256SUMS} "site/archive/$old_tag/"
fi
previous_dir=$PWD/previous
if [[ $PUBLISH != true ]]; then
    previous_dir=$(mktemp -d)
    if [[ -n $old_tag && $old_tag != "$TAG" ]]; then
        printf 'previous=%s\n' "$old_tag" >> "$GITHUB_OUTPUT"
        while read -r family suite; do
            dir="site/previous-pins/$family/$suite"
            mkdir -p "$dir"
            cp "previous/$family/$suite/KEY-SHA256" "previous/$family/$suite/KEY-FINGERPRINT" "$dir/"
        done < <(jq -r '.[] | [.family, .suite] | join(" ")' packaging/pages/targets.json)
    fi
fi

keys=$(mktemp -d)
trap 'rm -rf "$keys"; if [[ $PUBLISH != true ]]; then rmdir "$previous_dir"; fi' EXIT
umask 077
if [[ $PUBLISH == true ]]; then
    if [[ -z $APT_KEY || -z $RPM_KEY || -z $APK_KEY || -z $XBPS_KEY ]]; then
        printf '%s\n' 'linux-signing needs WIND_APT_GPG, WIND_RPM_GPG, WIND_APK_RSA and WIND_XBPS_RSA' >&2
        exit 1
    fi
    printf '%s\n' "$APT_KEY" > "$keys/apt"
    printf '%s\n' "$RPM_KEY" > "$keys/rpm"
    printf '%s\n' "$APK_KEY" > "$keys/apk"
    printf '%s\n' "$XBPS_KEY" > "$keys/xbps"
else
    for family in apt rpm; do
        GNUPGHOME=$keys/$family.gpg
        mkdir "$GNUPGHOME"
        export GNUPGHOME
        gpg --batch --pinentry-mode loopback --passphrase '' --quick-generate-key "Wind CI $family" rsa2048 sign 1d
        gpg --batch --armor --export-secret-keys > "$keys/$family"
        gpgconf --kill gpg-agent
    done
    unset GNUPGHOME
    for family in apk xbps; do openssl genrsa -out "$keys/$family" 2048; done
fi
unset APT_KEY RPM_KEY APK_KEY XBPS_KEY
umask 022

for pair in 'apt debian:13' 'rpm fedora:44' 'apk alpine:3.24' 'xbps ghcr.io/void-linux/void-glibc-full'; do
    read -r family image <<< "$pair"
    docker build --tag "wind-sign-$family" --file - packaging/pages <<EOF
FROM $image
COPY tools.sh /tmp/tools.sh
RUN sh /tmp/tools.sh $family
EOF
done

while read -r target family suite; do
    input="$PWD/packages/wind-$target"
    if [[ -r $input/RELEASE-TAG.txt ]]; then
        test "$(<"$input/RELEASE-TAG.txt")" = "$TAG"
        if [[ $TAG == v3.0.0 ]]; then test "$(<"$input/SOURCE-SHA256.txt")" = "$WIND_SOURCE_SHA256"; fi
    else
        test "$RUN_ID:$TAG" = 47404811056:v2.0.0
    fi
    image=wind-sign-$family
    if [[ $target == void-musl ]]; then arch=x86_64-musl; else arch=x86_64; fi
    docker run --rm --network none -e WIND_SOURCE_SHA256 -e "XBPS_ARCH=$arch" \
        -v "$PWD/packaging:/recipes:ro" -v "$input:/input:ro" \
        -v "$PWD/site:/site" -v "$previous_dir:/previous:ro" \
        -v "$keys/$family:/key/key:ro" "$image" \
        sh /recipes/pages/sign.sh "$family" "$suite" "${TAG#v}"
done < <(jq -r '.[] | [.target, .family, .suite] | join(" ")' packaging/pages/targets.json)

printf '%s\n' "$TAG" > site/RELEASE.txt
printf '%s\n' "$RUN_ID" > site/BUILD-RUN.txt
cat > site/index.html <<EOF
<!doctype html>
<html lang="en">
<meta charset="utf-8">
<title>Wind Linux packages</title>
<h1>Wind ${TAG#v} Linux repositories</h1>
<p>See <a href="https://github.com/dz-red/Wind-Lang/blob/main/INSTALL.md">installation instructions</a>
and the <a href="https://github.com/dz-red/Wind-Lang/actions/runs/$RUN_ID">native build and test run</a>.
<a href="https://github.com/dz-red/Wind-Lang/releases/download/$TAG/wind-${TAG#v}-source.tar.gz">Corresponding source</a>.</p>
<ul>
EOF
while read -r target family suite; do
    printf '<li>%s: <a href="%s/%s/KEY-FINGERPRINT">signing fingerprint</a></li>\n' "$target" "$family" "$suite"
done < <(jq -r '.[] | [.target, .family, .suite] | join(" ")' packaging/pages/targets.json) >> site/index.html
printf '</ul>\n<p><a href="SHA256SUMS">Repository file checksums</a></p>\n</html>\n' >> site/index.html
sudo chown -R "$(id -u):$(id -g)" site
(
    cd site
    shopt -s globstar nullglob
    for file in BUILD-RUN.txt RELEASE.txt index.html apt/**/* rpm/**/* apk/**/* xbps/**/* archive/**/*; do
        if [[ -f $file ]]; then sha256sum -- "$file"; fi
    done > SHA256SUMS
)
