# Linux packages for Wind

The upstream inputs are the [Wind 2.0.0 release](https://github.com/dz-red/Wind-Lang/releases/tag/v2.0.0), commit `deb4d7d9569b53cd454fe06e466d7e26c99c2029`. The separate [Linux packaging workflow](https://github.com/dz-red/Wind-Lang/actions/workflows/linux-packaging.yml) checks the released files against pinned digests, builds in distribution images and tests installation in fresh images. Its uploads are build artifacts, not public package repositories. A successful build on one release or libc does not validate packages for other targets. The first release is tested by reinstalling the same package and removing it; there is no previous published `wind-lang` version to upgrade from.

System packages put `wind` in `/usr/bin`, resources under `/usr/share/wind` and the Wind license and output exception under `/usr/share/licenses/wind`. GCC is the default C compiler; install the distribution's Clang and Boehm development packages to use `--cc=clang` and `--boehm`. The Nix flake provides Hosted with WGC and GCC. For local files, verify `SHA256SUMS` and use only the build for your exact distribution, release, architecture and libc. CI signing keys are disposable and must not be used for a public repository. Names for external repositories below are maintainer examples, not advertised download endpoints.

| Target | Verified status | Availability |
| --- | --- | --- |
| Debian 12/13; Ubuntu 22.04/24.04/26.04, amd64 | DEB build, Lintian, signed test APT repo, standalone install and purge | [Standalone DEB files and corresponding source](https://github.com/dz-red/Wind-Lang/releases/tag/linux-packages-v2.0.0). No public APT repo or PPA. |
| Arch Linux, x86-64 | Both packages built with `makepkg`; `namcap`, install, conflict, checksum and removal checks | AUR recipes ready for maintainer submission. CachyOS and Manjaro were not tested separately. |
| Fedora 44/45; openSUSE Leap 16.0 and Tumbleweed, x86-64 | SRPM/RPM, `rpmlint`, signed test install and removal on each target | CI artifacts only; COPR/OBS pending. RHEL, Rocky and AlmaLinux were not validated. |
| Alpine 3.24, x86-64 musl | Native APK and signed repository install/removal; explicit WindBind | CI artifacts only. |
| Void, x86-64 glibc and musl | Separate `xbps-src` builds and install/removal; explicit WindBind | CI artifacts only. |
| Nix, x86-64 and AArch64 Linux | Stable flake check, build, run and profile install/removal | [Published upstream flake](https://github.com/dz-red/Wind-Lang/tree/v2.0.0); no nixpkgs entry. |

See the [verified CI run](https://github.com/dz-red/Wind-Lang/actions/runs/47404811056) for logs and native build artifacts.

## Arch / CachyOS / Manjaro: AUR

`arch/wind-lang` and `arch/wind-lang-bin` are separate AUR repository payloads. The former builds from the release source; the latter preserves the x86-64 ELF bytes from the release. They cannot be installed together. The AUR contains recipes, not an official pacman binary repository. Build and review on a fully updated system with `base-devel`; for a clean Arch build use `pkgctl build` (devtools) in each directory. Regenerate `.SRCINFO` with `makepkg --printsrcinfo > .SRCINFO` after changes.

To submit, [register an AUR account](https://aur.archlinux.org/register), add your SSH **public** key to your profile, verify the host fingerprint against the [AUR submission guidelines](https://wiki.archlinux.org/title/AUR_submission_guidelines), then verify the account with `ssh -T aur@aur.archlinux.org`. After checking that the names remain available, run the following from the Wind checkout for each package (use the corresponding `name`):

```sh
name=wind-lang
work=$(mktemp -d)
git -c init.defaultBranch=master clone "ssh://aur@aur.archlinux.org/$name.git" "$work/$name"
cp "packaging/arch/$name/PKGBUILD" "packaging/arch/$name/.SRCINFO" "$work/$name/"
install -m 644 LICENSES/MIT.txt "$work/$name/LICENSE"
# Перед коммитом добавьте имя и публичный контакт сопровождающего в PKGBUILD.
git -C "$work/$name" add -- PKGBUILD .SRCINFO LICENSE
git -C "$work/$name" commit -m 'Initial package for Wind 2.0.0'
git -C "$work/$name" push origin HEAD:master
```

The AUR entries are not published. CachyOS and Manjaro must be checked independently before being listed as tested.

## Debian and Ubuntu

The `deb/debian` directory is a non-native `3.0 (quilt)` package. Use the upstream source as `wind-lang_2.0.0.orig.tar.gz`, extract it, copy `debian/` inside `wind-source`, and build with `dpkg-buildpackage -us -uc` inside the target environment. CI supplies the `.deb` and the corresponding Debian source package components.

- **Launchpad PPA:** [create an account and activate a PPA](https://help.launchpad.net/Packaging/PPA), upload an OpenPGP public key to the keyserver Launchpad uses, and confirm the key in Launchpad. Use a separate PPA revision and the real series (e.g. `noble` or `resolute`) in `debian/changelog`. Build signed source with `debuild -S -sa -kFINGERPRINT`, then `dput ppa:OWNER/PROJECT <source.changes>`. Test the actual published build before advertising it.
- **Debian/APT (prepared, not published):** on the signing machine install `apt-utils`, `gnupg`, `gpgv` and `dpkg`. Download the artifact for one successful target job, verify its provenance and run `sh packaging/deb/repository.sh SUITE ARTIFACT_DIR NEW_LOCAL_REPO_DIR KEY_FINGERPRINT`. The script indexes the binary and source packages, checks the suite and upstream archive, signs `InRelease` and `Release.gpg`, and exports only the public key. Serve each suite tree at its own HTTPS URL, for example under `apt/SUITE/` via GitHub Pages; for branch-based Pages put a `.nojekyll` file at the site root. Publish the fingerprint through an independent trusted channel. On clients install the fingerprint-verified key at `/etc/apt/keyrings/wind-archive-keyring.gpg` and set `Types: deb`, the real `URIs`, `Suites`, `Components: main`, and `Signed-By: /etc/apt/keyrings/wind-archive-keyring.gpg` in `/etc/apt/sources.list.d/wind.sources`. Use `Types: deb deb-src` to opt into source downloads. Test the public URL on a clean client before advertising it. Never upload the private key.

## Fedora COPR and openSUSE OBS

Use the SRPM built by the matching job rather than assuming a Fedora RPM is suitable for openSUSE or Enterprise Linux.

- **COPR:** sign in with a [Fedora account](https://accounts.fedoraproject.org/), create `wind-lang` at [COPR](https://copr.fedorainfracloud.org/) with only the Fedora chroots that passed, and use the website to upload the verified SRPM. For CLI, authorize `copr-cli` via the [API settings](https://copr.fedorainfracloud.org/api/), keep its config private and run `copr-cli build OWNER/wind-lang PACKAGE.src.rpm`. Test the signed repo using `dnf copr enable OWNER/wind-lang`, then `dnf install wind-lang` once published. RHEL needs a matching UBI/RHEL environment and access to the build dependencies; Rocky and AlmaLinux need their own checks with their development and, where required, EPEL repositories. In all three cases verify GCC, libclang, Boehm and the RPM's detected glibc requirements. Do not reuse the Fedora binary.
- **OBS:** sign in to [OBS](https://build.opensuse.org/), create `home:OWNER/wind-lang` and enable only the successful Leap/Tumbleweed repositories. Use `osc -A https://api.opensuse.org checkout home:OWNER wind-lang`; upload `wind-lang.spec` and the exact verified upstream `wind-2.0.0-source.tar.gz` there with `osc add …` and `osc commit`. Once builds are public, use the repository URL displayed by OBS, verify its signing key, add with `zypper ar -f URL wind-lang` and use `zypper install wind-lang`.

## Alpine and Void

- **Alpine:** `alpine/APKBUILD` uses the upstream source and its SHA-512. CI uses an ephemeral APK signing key for its install test. Use a stable maintainer key for a public repository and sign both the native packages and its index (see [`abuild`](https://wiki.alpinelinux.org/wiki/Abuild_and_Helpers)). Publish only the public key and verified fingerprint. Once it is installed in `/etc/apk/keys/` and the corresponding repository is configured, `apk add wind-lang` checks repository signatures. Alternatively submit a tested recipe to [aports](https://gitlab.alpinelinux.org/alpine/aports), following its contribution requirements; official inclusion is decided by Alpine.
- **Void:** stage `void/wind-lang/template` as `srcpkgs/wind-lang/template` in [void-packages](https://github.com/void-linux/void-packages), then use `./xbps-src binary-bootstrap` and `./xbps-src pkg wind-lang`. Use separate native x86-64 glibc and musl repositories, and do not use `XBPS_CHROOT_CMD=ethereal` outside a disposable container. For remote publishing use `xbps-rindex -a`, sign the repository with `xbps-rindex --sign` and packages with `xbps-rindex --sign-pkg`; publish the key fingerprint independently. With the verified repository configured, use `xbps-install -S wind-lang`. A Void submission also requires a reachable maintainer email, not a GitHub no-reply address.

## Nix

Use the upstream pinned flake; this does not depend on inclusion in nixpkgs:

```sh
nix profile install 'github:dz-red/Wind-Lang/v2.0.0#wind'
nix run 'github:dz-red/Wind-Lang/v2.0.0#wind' -- --version
```

[`nix/package.nix`](nix/package.nix) is a separate nixpkgs candidate. CI builds it with the release's pinned toolchain on both Linux architectures. Before opening a [nixpkgs PR](https://github.com/NixOS/nixpkgs/blob/master/CONTRIBUTING.md), an accountable human maintainer must review the candidate, add their maintainership metadata, test it on the target nixpkgs branch and follow the project's [automation disclosure policy](https://github.com/NixOS/nixpkgs/blob/master/CONTRIBUTING.md#automationai-policy). No PR has been submitted; the external flake is already available.
