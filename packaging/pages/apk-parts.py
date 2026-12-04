# SPDX-License-Identifier: MIT
import io
import pathlib
import sys
import tarfile
import zlib


def member(data):
    decoder = zlib.decompressobj(wbits=31)
    unpacked = decoder.decompress(data)
    if not decoder.eof:
        raise ValueError("truncated gzip member")
    size = len(data) - len(decoder.unused_data)
    return data[:size], unpacked, decoder.unused_data


original = pathlib.Path(sys.argv[1]).read_bytes()
_, signature, remaining = member(original)
with tarfile.open(fileobj=io.BytesIO(signature), mode="r:") as archive:
    [entry] = archive.getmembers()
    if not entry.isfile() or not entry.name.startswith(".SIGN."):
        raise ValueError("expected one pre-existing APK signature")
control, metadata, data = member(remaining)
with tarfile.open(fileobj=io.BytesIO(metadata), mode="r:") as archive:
    if not archive.getmember(".PKGINFO").isfile():
        raise ValueError("missing APK control metadata")
if member(data)[2]:
    raise ValueError("unexpected trailing APK data")
pathlib.Path(sys.argv[2]).write_bytes(control)
pathlib.Path(sys.argv[3]).write_bytes(data)
