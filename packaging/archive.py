#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
import hashlib
import gzip
import os
import re
import struct
import sys
import tarfile
import time
import zipfile
from pathlib import Path, PurePosixPath

ROOT = Path(__file__).resolve().parents[1]
VERSION = (ROOT / "VERSION").read_text(encoding="utf-8").strip()
PLATFORMS = {"linux-x86_64", "linux-aarch64", "linux-musl-x86_64", "linux-musl-aarch64",
             "windows-x86_64", "macos-x86_64", "macos-arm64"}
DOCS = ("README.md", "README.ru.md", "LANGUAGE.md", "INSTALL.md", "INSTALL.ru.md",
        "MIGRATION.md")
RUNTIME = (
    "README.md", "collections_gc.c", "collections_gc.h", "ffi_runtime.c", "ffi_runtime.h",
    "gc.c", "gc.h", "hosted.c", "hosted.h", "hosted_alloc.h", "hosted_clock.c", "hosted_clock.h", "hosted_control.c",
    "hosted_control.h", "hosted_http.c", "hosted_http.h", "hosted_json.c", "hosted_json.h",
    "hosted_sync.h", "hosted_thread.c", "hosted_thread.h",
    "hosted_numeric.h", "strings_gc.c", "strings_gc.h", "memcheck.c", "memcheck.h", "wind_path.h",
    "wind_fs_memcheck.c", "wind_fs_memcheck_internal.h", "wind_fs_memcheck_v1.h",
    "hosted_stdlib.c", "hosted_stdlib.h", "math.wnd", "STDLIB.md",
)
WINDOWS_NOTICES = ("COPYING.MinGW-w64-runtime.txt", "GCC-COPYING.RUNTIME.txt", "GCC-COPYING3.txt")
LICENSE_FILES = ("GPL-3.0-only.txt", "MIT.txt", "Wind-Output-and-Runtime-Exception.txt")
FILE_TYPES = "packaging/file-types"
LINUX_FILE_TYPES = {
    "share/mime/packages/wind-lang.xml": f"{FILE_TYPES}/linux/wind-lang.xml",
    **{f"share/icons/hicolor/{size}x{size}/mimetypes/text-x-wind.png":
       f"{FILE_TYPES}/linux/hicolor/{size}x{size}/mimetypes/text-x-wind.png"
       for size in (32, 48, 64, 128, 256)},
}
WINDOWS_ICONS = {f"{FILE_TYPES}/windows/wind.ico"}
FFI_FILES = ("main.wnd", "prepare.py", "cmath/wind.toml", "zlib/wind.toml", "zlib-manual/wind.toml")
PACKAGE_FILES = {
    "CONTRIBUTING.md", "packaging/upgrade.sh", "packaging/ci/distribution.py",
    "src/packager/build.mk", "src/packager/src/main.c", "src/packager/src/manager/clang_reader.c",
    "src/build/bundle.c", "src/build/bundle.h", "src/packager/src/core/elf.c",
    "src/packager/src/core/desktop.c", "src/packager/src/core/sdk.c",
    "src/packager/vm/controller.py", "src/packager/vm/guest.py",
    "src/packager/src/manager/reader.h", "src/packager/vendor/tomlc99/LICENSE",
    *(f"examples/ffi/{file}" for file in FFI_FILES),
}
WINDFETCH_FILES = {f"examples/WindFetch/{file}" for file in (
    "windfetch.wnd", "build-native.sh", "native/Makefile", "native/include/windfetch_native.h",
    "native/windfetch_native.c", "native/wind.toml", "fetchio/wind.toml",
    "fetchsys/wind.toml", "fetchcmd/wind.toml")}


def fail(message):
    sys.exit(f"archive: {message}")


def source_file(name):
    if name in {*DOCS, *LINUX_FILE_TYPES.values(), *WINDOWS_ICONS, *PACKAGE_FILES, *WINDFETCH_FILES,
                f"{FILE_TYPES}/linux/Makefile", f"{FILE_TYPES}/make-icons.sh", f"{FILE_TYPES}/native-archive.sh",
                "LICENSE", *(f"LICENSES/{file}" for file in LICENSE_FILES),
                "CONTRIBUTING.md", "CHANGELOG.md", "SECURITY.md", "RELEASE_NOTES.md", "RELEASE_NOTES.ru.md",
                "Makefile", "VERSION", "flake.nix", "flake.lock", ".github/workflows/distribution.yml",
                "packaging/archive.py", "packaging/smoke.py", "packaging/arch/PKGBUILD",
                ".github/workflows/linux-packaging.yml", ".github/workflows/linux-pages.yml",
                ".github/workflows/native-qualification.yml",
                ".github/workflows/wndpkg-final.yml", "packaging/ci/qualification.sh",
                "packaging/README.md", "packaging/deb/repository.sh", "packaging/nix/package.nix",
                "packaging/alpine/APKBUILD", "packaging/rpm/wind-lang.spec", "packaging/rpm/wind-lang.rpmlintrc",
                "packaging/rpm/wind-lang-suse.rpmlintrc",
                "packaging/void/wind-lang/template", "packaging/deb/debian/source/format",
                "packaging/deb/debian/source/include-binaries",
                "packaging/pages/README.md", "packaging/pages/apk-parts.py", "packaging/pages/targets.json",
                "packaging/windows/Wind.iss", "packaging/windows/smoke-installer.ps1"}:
        return True
    return any(re.fullmatch(pattern, name) for pattern in (
        r"src/(?:[A-Za-z0-9_-]+/)?[A-Za-z0-9_-]+\.[ch]",
        r"src/packager/(?:build\.mk|README\.md)",
        r"src/packager/vm/(?:controller|guest)\.py",
        r"src/packager/tests/[A-Za-z0-9_-]+\.(?:py|c)",
        r"src/packager/(?:include/wndpkg|src(?:/(?:manager|core|platform))?)/[A-Za-z0-9_-]+\.[ch]",
        r"src/packager/vendor/tomlc99/(?:toml\.[ch]|LICENSE|UPSTREAM\.md)",
        r"runtime/[A-Za-z0-9_-]+\.[ch]", r"runtime/math\.wnd", r"runtime/(?:README|STDLIB)\.md",
        r"examples/(?:hosted|freestanding)/[A-Za-z0-9_-]+\.(?:wnd|md|ld|S|c)",
        r"logos/wind_[0-9]+x[0-9]+\.png",
        r"packaging/(?:macos|branding)/[a-z0-9-]+\.(?:sh|html|xml|md)",
        r"packaging/branding/render\.py",
        r"packaging/arch/wind-lang(?:-bin)?/(?:PKGBUILD|\.SRCINFO)",
        r"packaging/ci/(?:fetch-release|native|smoke-linux|file-types|smoke-freestanding)\.sh",
        r"packaging/ci/(?:hosted_threads\.(?:c|py)|hosted_frontend\.py|hosted-regressions\.sh)",
        r"packaging/ci/(?:cfg-test\.c|cfg-lifetime\.py)",
        r"tests/hosted-(?:names|scopes|functions|expr-types)\.sh",
        r"packaging/ci/(?:candidate-source|materialize|checksums|stdlib)\.py",
        r"packaging/ci/ffi/(?:(?:manual|cases|fetch|link)\.py|manual\.toml|probe\.[ch]|codec\.c)",
        r"packaging/ci/releases/v(?:0|[1-9][0-9]*)(?:\.(?:0|[1-9][0-9]*)){2}\.sha256",
        r"packaging/deb/debian/(?:changelog|control|copyright|rules)",
        r"packaging/pages/(?:sign|stage|test|test-site|tools)\.sh",
    ))


def verify_source(source, staged):
    seen = set()
    with tarfile.open(source, "r:gz") as archive:
        for member in archive:
            path = PurePosixPath(member.name)
            if (path.parts[:1] != ("wind-source",) or ".." in path.parts or
                    member.name.rstrip("/") != path.as_posix()):
                fail(f"invalid source path: {member.name}")
            if ".gitignore" in path.parts or "WindSnake" in path.parts or "bindings" in path.parts:
                fail(f"unexpected source path: {member.name}")
            if member.isdir():
                continue
            name = PurePosixPath(*path.parts[1:]).as_posix()
            if not member.isfile() or not source_file(name) or name in seen:
                fail(f"unexpected source member: {member.name}")
            seen.add(name)
            installed = staged.get(name)
            if installed is not None:
                with archive.extractfile(member) as stream:
                    contents = stream.read()
                if installed.read_bytes().replace(b"\r\n", b"\n") != contents.replace(b"\r\n", b"\n"):
                    fail(f"installed file differs from corresponding source: {name}")
    required = {*staged, *PACKAGE_FILES, *WINDOWS_ICONS, *LINUX_FILE_TYPES.values(), f"{FILE_TYPES}/linux/Makefile",
                 "logos/wind_1024x1024.png", "Makefile", "VERSION", "src/main.c", "src/build/cli.c", "src/build/platform.c",
                 "packaging/archive.py", "packaging/windows/Wind.iss", "flake.nix", "flake.lock",
                 "src/sema/nominal.c", "examples/freestanding/oop.wnd", "examples/freestanding/oop-allocator.c",
                 "packaging/ci/smoke-freestanding.sh"}
    if seen & WINDFETCH_FILES:
        required.update(WINDFETCH_FILES)
    if required - seen:
        fail(f"incomplete corresponding source: {', '.join(sorted(required - seen))}")


def inside(parent, child):
    return parent == child or parent in child.parents


def verify_executable(path, platform, prefix, installer=False):
    data = path.read_bytes()
    if platform.startswith("linux-"):
        machine = b"\xb7\x00" if platform.endswith("aarch64") else b"\x3e\x00"
        valid = data.startswith(b"\x7fELF\x02\x01") and data[18:20] == machine
    elif platform.startswith("macos-"):
        cpu = 0x01000007 if platform.endswith("x86_64") else 0x0100000C
        valid = data.startswith(b"\xcf\xfa\xed\xfe" + struct.pack("<I", cpu))
    else:
        offset = int.from_bytes(data[60:64], "little")
        machines = {b"\x64\x86", b"\x4c\x01"} if installer else {b"\x64\x86"}
        valid = (data.startswith(b"MZ") and data[offset:offset + 4] == b"PE\0\0"
                 and data[offset + 4:offset + 6] in machines)
    if not valid:
        fail(f"unexpected executable format/architecture for {path.name}")
    for location in {ROOT, prefix}:
        if location == location.parent:
            continue
        for spelling in {str(location), location.as_posix()}:
            if any(spelling.encode(encoding) in data for encoding in ("utf-8", "utf-16le")):
                fail(f"build or staging path embedded in {path.name}")


def make_archive(prefix, out, files, windows):
    epoch = int(os.environ.get("SOURCE_DATE_EPOCH", "0"))
    if windows:
        with zipfile.ZipFile(out, "x") as archive:
            for name in sorted(files):
                info = zipfile.ZipInfo(name, time.gmtime(max(315532800, epoch))[:6])
                info.external_attr = (0o100755 if name.startswith("bin/") else 0o100644) << 16
                archive.writestr(info, (prefix / name).read_bytes(), compress_type=zipfile.ZIP_DEFLATED)
    else:
        with out.open("xb") as stream, gzip.GzipFile(filename="", mode="wb", fileobj=stream, mtime=epoch) as gz:
            with tarfile.open(fileobj=gz, mode="w") as archive:
                for name in sorted(files):
                    path = prefix / name
                    info = archive.gettarinfo(path, "./" + name)
                    info.uid = info.gid = 0
                    info.uname = info.gname = ""
                    info.mtime = epoch
                    info.mode = 0o755 if name.startswith("bin/") else 0o644
                    with path.open("rb") as member:
                        archive.addfile(info, member)


def main(args):
    if len(args) != 3 or not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]*", VERSION):
        fail("usage: archive.py <installed-prefix> <output-directory> <platform-arch>")
    prefix, out = (Path(arg).resolve(strict=True) for arg in args[:2])
    platform = args[2]
    if platform not in PLATFORMS or inside(prefix, out) or inside(out, prefix):
        fail("unsupported platform or overlapping input/output directories")
    windows = platform.startswith("windows-")
    name = f"wind-{VERSION}-{platform}"
    binary_name = "bin/wind.exe" if windows else "bin/wind"
    license_dir = "share/licenses/wind"
    installed = {f"share/doc/wind/{doc}": doc for doc in DOCS}
    installed.update({f"share/wind/runtime/{file}": f"runtime/{file}" for file in RUNTIME})
    installed["share/doc/wind/wndpkg.md"] = "src/packager/README.md"
    installed[f"{license_dir}/tomlc99.txt"] = "src/packager/vendor/tomlc99/LICENSE"
    for file in FFI_FILES:
        installed[f"share/wind/examples/ffi/{file}"] = f"examples/ffi/{file}"
    installed.update({f"{license_dir}/{file}": f"LICENSES/{file}" for file in LICENSE_FILES})
    installed[f"{license_dir}/LICENSE"] = "LICENSE"
    if platform.startswith("linux-"):
        installed.update(LINUX_FILE_TYPES)
    manager = "bin/wndpkg.exe" if windows else "bin/wndpkg"
    expected = set(installed) | {binary_name, manager}
    if platform.startswith("linux-"):
        expected.add("bin/wndpkg-clang")
    if windows:
        expected.update(f"{license_dir}/{file}" for file in WINDOWS_NOTICES)
    dirs = {p.as_posix() for file in expected for p in PurePosixPath(file).parents}
    found = set()
    for path in prefix.rglob("*"):
        relative = path.relative_to(prefix).as_posix()
        if path.is_symlink() or getattr(path, "is_junction", lambda: False)():
            fail(f"unexpected staged link: {relative}")
        if path.is_dir() and relative in dirs:
            continue
        if not path.is_file() or relative not in expected or not path.stat().st_size:
            fail(f"unexpected or empty staged member: {relative}")
        found.add(relative)
    if expected != found:
        fail(f"missing staged files: {', '.join(sorted(expected - found))}")

    inputs = {"wind-source.tar.gz"}
    if windows:
        inputs.add(f"{name}-setup.exe")
    elif platform.startswith("macos-"):
        inputs.add(f"{name}.pkg")
    if {p.name for p in out.iterdir()} != inputs or any((out / f).is_symlink() for f in inputs):
        fail("output directory must contain only the matching wind-source.tar.gz and, on Windows, the installer")
    corresponding = {source: prefix / path for path, source in installed.items()}
    corresponding["VERSION"] = ROOT / "VERSION"
    verify_source(out / "wind-source.tar.gz", corresponding)
    verify_executable(prefix / binary_name, platform, prefix)
    verify_executable(prefix / manager, platform, prefix)
    if platform.startswith("linux-"):
        verify_executable(prefix / "bin/wndpkg-clang", platform, prefix)
    if windows:
        verify_executable(out / f"{name}-setup.exe", platform, prefix, installer=True)
    elif platform.startswith("macos-"):
        with (out / f"{name}.pkg").open("rb") as package:
            if package.read(4) != b"xar!":
                fail("expected a flat macOS installer package")
    packaged = out / (name + (".zip" if windows else ".tar.gz"))
    make_archive(prefix, packaged, expected, windows)
    source_name = f"wind-{VERSION}-source.tar.gz"
    (out / "wind-source.tar.gz").rename(out / source_name)
    inputs.remove("wind-source.tar.gz")
    inputs.add(source_name)
    with (out / "SHA256SUMS").open("x", encoding="utf-8", newline="\n") as checksums:
        for file in sorted(inputs | {packaged.name}):
            with (out / file).open("rb") as stream:
                digest = hashlib.file_digest(stream, "sha256").hexdigest()
            checksums.write(f"{digest}  {file}\n")


if __name__ == "__main__":
    main(sys.argv[1:])
