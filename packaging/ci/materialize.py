#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
import base64
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tarfile
from pathlib import Path
from tempfile import NamedTemporaryFile

root = Path(__file__).resolve().parents[2]
version = (root / 'VERSION').read_text().strip()
inputs, output = map(Path, sys.argv[1:])
source = inputs / f'wind-{version}-source.tar.gz'
binary = inputs / f'wind-{version}-linux-x86_64.tar.gz'


def digest(path, algorithm):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, algorithm)


sha = digest(source, 'sha256')
with tarfile.open(binary) as tar, NamedTemporaryFile() as temp:
    versions = []
    for name in ('wind', 'wndpkg', 'wndpkg-clang'):
        member = tar.getmember('./bin/' + name)
        if not member.isfile():
            raise SystemExit('missing Linux executable: ' + name)
        temp.seek(0)
        temp.truncate()
        with tar.extractfile(member) as elf:
            shutil.copyfileobj(elf, temp)
        temp.flush()
        info = subprocess.check_output(['readelf', '--version-info', temp.name], text=True,
                                       env=dict(os.environ, LC_ALL='C'))
        required = re.findall(r'Name: GLIBC_(\d+(?:\.\d+)+)\b', info)
        if not required:
            raise SystemExit('cannot determine glibc requirement: ' + name)
        versions.extend(required)
values = {'__WIND_SOURCE_SHA256__': sha.hexdigest(),
          '__WIND_SOURCE_SHA512__': digest(source, 'sha512').hexdigest(),
          '__WIND_SOURCE_SRI__': 'sha256-' + base64.b64encode(sha.digest()).decode(),
          '__WIND_BINARY_SHA256__': digest(binary, 'sha256').hexdigest(),
          '__WIND_GLIBC__': max(versions, key=lambda version: tuple(map(int, version.split('.'))))}
shutil.copytree(root / 'packaging', output, ignore=shutil.ignore_patterns('__pycache__'))
for path in ('arch/wind-lang/PKGBUILD', 'arch/wind-lang/.SRCINFO', 'arch/wind-lang-bin/PKGBUILD',
             'arch/wind-lang-bin/.SRCINFO', 'alpine/APKBUILD', 'void/wind-lang/template',
             'rpm/wind-lang.spec', 'nix/package.nix'):
    dest = output / path
    text = dest.read_text()
    for token, value in values.items():
        text = text.replace(token, value)
    if '__WIND_' in text:
        raise SystemExit(f'unresolved checksum in {path}')
    dest.write_text(text)
