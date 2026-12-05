#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu
cd "$(dirname "$0")"
# Фиксированный архив дополнения для неизменяемого исходника v2.0.0.
tar --format=ustar --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner \
    --mode='u=rwX,go=rX' --transform='s,^linux,wind-file-types,' -cf - \
    linux | gzip -n
