#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu
case "$1" in
    apt) apt-get update && apt-get install -y --no-install-recommends apt-utils gnupg gpgv ;;
    rpm) dnf install -y rpm-sign gnupg2 createrepo_c ;;
    apk) apk add abuild python3 openssl gzip coreutils ;;
    xbps) xbps-install -Suy xbps && xbps-install -Sy openssl openssh ;;
    *) exit 2 ;;
esac
