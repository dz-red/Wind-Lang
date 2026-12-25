#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Install the two example packages in the current project."""
import argparse
from pathlib import Path
import subprocess

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--manual", action="store_true", help="prepare zlib without libclang")
parser.add_argument("--wndpkg", default="wndpkg")
args = parser.parse_args()
for name in ("cmath", "zlib-manual" if args.manual else "zlib"):
    subprocess.run([args.wndpkg, "install", "--offline", "--local",
                    Path(__file__).resolve().parent / name], check=True)
