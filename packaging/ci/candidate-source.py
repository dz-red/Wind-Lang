#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
import argparse
import gzip
import importlib.util
import subprocess
import sys
import tarfile
from pathlib import Path

root = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('wind_archive', root / 'packaging/archive.py')
archive = importlib.util.module_from_spec(spec)
sys.dont_write_bytecode = True
spec.loader.exec_module(archive)


def git(*args):
    return subprocess.check_output(['git', *args], cwd=root)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('output', type=Path)
    parser.add_argument('--worktree', action='store_true', help='local verification only; no commit provenance')
    args = parser.parse_args()
    if args.worktree:
        raw = git('ls-files', '-z', '-c', '-o', '--exclude-standard')
    else:
        raw = git('ls-tree', '-r', '-z', '--name-only', 'HEAD')
    files = sorted({name for name in raw.decode().split('\0') if archive.source_file(name)
                    and (not args.worktree or (root / name).is_file())})
    with args.output.open('xb') as output:
        with gzip.GzipFile(filename='', mode='wb', fileobj=output, mtime=0) as gz:
            if not args.worktree:
                process = subprocess.Popen(['git', 'archive', '--format=tar', '--prefix=wind-source/',
                                            'HEAD', '--', *files], cwd=root, stdout=subprocess.PIPE)
                with process.stdout:
                    for block in iter(lambda: process.stdout.read(65536), b''):
                        gz.write(block)
                if process.wait():
                    raise SystemExit('git archive failed')
            else:
                with tarfile.open(fileobj=gz, mode='w') as tar:
                    for name in files:
                        info = tar.gettarinfo(root / name, 'wind-source/' + name)
                        if not info.isfile():
                            raise SystemExit(f'not a regular source file: {name}')
                        info.uid = info.gid = info.mtime = 0
                        info.uname = info.gname = ''
                        with (root / name).open('rb') as stream:
                            tar.addfile(info, stream)


if __name__ == '__main__':
    main()
