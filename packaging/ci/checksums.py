#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
import hashlib
import shutil
import sys
from pathlib import Path

inputs, output = map(Path, sys.argv[1:])
output.mkdir()
checksums = {}
for prefix in sorted(inputs.iterdir()):
    for path in sorted(prefix.iterdir()):
        if path.name == 'SHA256SUMS':
            continue
        if not path.is_file() or path.is_symlink():
            raise SystemExit(f'invalid release artifact: {path}')
        relative = Path(path.name) if prefix.name in {
            'wind-linux-x86_64', 'wind-linux-aarch64', 'wind-linux-musl-x86_64', 'wind-linux-musl-aarch64',
            'wind-windows-x86_64', 'wind-macos-x86_64', 'wind-macos-arm64'
        } else Path('packages', prefix.name.removeprefix('wind-'), path.name)
        with path.open('rb') as stream:
            digest = hashlib.file_digest(stream, 'sha256').hexdigest()
        if relative in checksums:
            if checksums[relative] != digest:
                raise SystemExit(f'conflicting release asset: {relative}')
            continue
        dest = output / relative
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(path, dest)
        checksums[relative] = digest
with (output / 'SHA256SUMS').open('x') as out:
    for name in sorted(checksums):
        out.write(f'{checksums[name]}  {name.as_posix()}\n')
