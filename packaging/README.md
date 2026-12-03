# Linux packages for Wind

The upstream inputs are the [Wind 2.0.0 release](https://github.com/dz-red/Wind-Lang/releases/tag/v2.0.0), commit `deb4d7d9569b53cd454fe06e466d7e26c99c2029`. The separate [Linux packaging workflow](https://github.com/dz-red/Wind-Lang/actions/workflows/linux-packaging.yml) checks the released files against pinned digests, builds in distribution images and tests installation in fresh images. Its uploads are build artifacts, not public package repositories. A successful build on one release or libc does not validate packages for other targets.

Packages put `wind` in `/usr/bin`, resources under `/usr/share/wind` and the Wind license and output exception under `/usr/share/licenses/wind`. GCC is the default C compiler; install the distribution's Clang and Boehm development packages to use `--cc=clang` and `--boehm`. The Nix flake currently provides Hosted with WGC and GCC. For local, verified artifacts use `pacman -U ./file.pkg.tar.zst`, `apt install ./file.deb`, `dnf install ./file.rpm`, or `zypper install ./file.rpm` as administrator on the exact build target; respect the target's signature policy. Verify `SHA256SUMS` and the originating CI job before installing. Names for external repositories below are maintainer examples, not advertised download endpoints.

## Arch / CachyOS / Manjaro: AUR

`arch/wind-lang` and `arch/wind-lang-bin` are separate AUR repository payloads. The former builds from the release source; the latter preserves the x86-64 ELF bytes from the release. They cannot be installed together. The AUR contains recipes, not an official pacman binary repository. Build and review on a fully updated system with `base-devel`; for a clean Arch build use `pkgctl build` (devtools) in each directory. Regenerate `.SRCINFO` with `makepkg --printsrcinfo > .SRCINFO` after changes.

To submit, [register an AUR account](https://aur.archlinux.org/register), add your SSH **public** key to your profile, verify the host fingerprint against the [AUR submission guidelines](https://wiki.archlinux.org/title/AUR_submission_guidelines), then verify the account with `ssh -T aur@aur.archlinux.org`. After checking that the names remain available, run the following from the Wind checkout for each package (use the corresponding `name`):

```sh
name=wind-lang
work=$(mktemp -d)
git clone "ssh://aur@aur.archlinux.org/$name.git" "$work/$name"
cp "packaging/arch/$name/PKGBUILD" "packaging/arch/$name/.SRCINFO" "$work/$name/"
git -C "$work/$name" add -- PKGBUILD .SRCINFO
git -C "$work/$name" commit -m 'Initial package for Wind 2.0.0'
git -C "$work/$name" push origin HEAD:master
```

After the AUR entries are public, `yay -S wind-lang`, `yay -S wind-lang-bin`, or `paru -S wind-lang` can build/install from them. CachyOS and Manjaro users should confirm repository dependencies for their distribution snapshot.

## Debian and Ubuntu

The `deb/debian` directory is a non-native `3.0 (quilt)` package. Use the upstream source as `wind-lang_2.0.0.orig.tar.gz`, extract it, copy `debian/` inside `wind-source`, and build with `dpkg-buildpackage -us -uc` inside the target environment. CI supplies the `.deb` and the corresponding Debian source package components.

- **Launchpad PPA:** [create an account and activate a PPA](https://help.launchpad.net/Packaging/PPA), upload an OpenPGP public key to the keyserver Launchpad uses, and confirm the key in Launchpad. Use a separate PPA revision and the real series (e.g. `noble` or `resolute`) in `debian/changelog`. Build signed source with `debuild -S -sa -kFINGERPRINT`, then `dput ppa:OWNER/PROJECT <source.changes>`. Test the actual published build before advertising it.
- **Debian/APT:** use the validated binary and source packages. On a maintainer machine, a tool like `reprepro` or `aptly` should create a distinct suite per base distribution, index `.deb` and `.dsc`, and sign the repository metadata (`InRelease` and, if offered, `Release.gpg`) with a dedicated repository key. Publish the entire repository tree over HTTPS, for example in an enabled GitHub Pages site. Publish the public key fingerprint independently; never upload the private key. In the client's deb822 `.sources` file, set `Types: deb`, the real `URIs`, `Suites` and `Components`, and `Signed-By: /usr/share/keyrings/wind-archive-keyring.gpg`. Install the fingerprint-verified binary keyring at that path. After `apt update` verifies the signature, `apt install wind-lang` works for the configured suite. Do not mix Ubuntu and Debian builds in one suite.

## Fedora COPR and openSUSE OBS

Use the SRPM built by the matching job rather than assuming a Fedora RPM is suitable for openSUSE or Enterprise Linux.

- **COPR:** sign in with a [Fedora account](https://accounts.fedoraproject.org/), create `wind-lang` at [COPR](https://copr.fedorainfracloud.org/) with only the Fedora chroots that passed, and use the website to upload the verified SRPM. For CLI, authorize `copr-cli` via the [API settings](https://copr.fedorainfracloud.org/api/), keep its config private and run `copr-cli build OWNER/wind-lang PACKAGE.src.rpm`. Test the signed repo using `dnf copr enable OWNER/wind-lang`, then `dnf install wind-lang` once published. RHEL, Rocky Linux and AlmaLinux need separate chroots and tests, including their system GCC and development packages.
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

For upstream inclusion, create a separate nixpkgs derivation using the pinned source with a Nix SRI hash and `stdenv.mkDerivation`; retain the compiler wrapper and an installed Hosted smoke test. Submit a [nixpkgs PR](https://github.com/NixOS/nixpkgs/blob/master/CONTRIBUTING.md) once a maintainer accepts the role and the package passes review on both Linux architectures. The existing external flake is not an official nixpkgs entry.
