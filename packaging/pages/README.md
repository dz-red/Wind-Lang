# Publishing the Linux repositories

[`Linux packaging`](../../.github/workflows/linux-packaging.yml) builds and tests the native packages. [`Linux repositories`](../../.github/workflows/linux-pages.yml) takes a successful packaging run, checks the upstream release and its checksums, and assembles separate repositories. The signed candidate must pass a native HTTP install, smoke test, reinstall and removal for every target before the workflow pushes `gh-pages` and deploys to [GitHub Pages](https://dz-red.github.io/Wind-Lang/). A second matrix tests the public HTTPS endpoint. When another release is available, the pre-deployment matrix first installs the previous public version and checks the upgrade to the candidate.

## Runs and versions

```sh
gh workflow run linux-pages.yml --ref main -f build-run="$RUN_ID" -f source-tag=v4.1.0
gh workflow run linux-pages.yml --ref main -f build-run="$RUN_ID" -f source-tag=v4.1.0 -f publish=true
```

Use the successful distribution run on `main` as `RUN_ID` for preview. For V4 publication, the gate also accepts the official `ci/wndpkg-release` distribution run after verifying each Linux repository job. With `publish=false`, temporary keys and the source from that run let you test an upgrade before a tag exists. With `publish=true`, the workflow requires a published stable release at that exact commit and a reviewed manifest `packaging/ci/releases/<tag>.sha256` on `main` pinning `SHA256SUMS`, the source archive and the Linux x86-64 binary archive. It then uses the `linux-signing` environment. Run this step manually only after publication is approved; no release event starts deployment automatically. Keep package revisions monotonic for all targets.

Existing package files are retained in each target's directory. A repeated deployment of the same upstream tag must reuse the exact same build run and signed tree; it cannot overwrite 2.0.0 with a newly built set. XBPS indexes the newest package per name but retains older signed files. To recover a deployment failure after the branch has been pushed, dispatch with the same tag and build run and `publish=true` again.

## Signing credentials

`linux-signing` expects four separate credentials: `WIND_APT_GPG` and `WIND_RPM_GPG` (armored OpenPGP signing keys), `WIND_APK_RSA` and `WIND_XBPS_RSA` (RSA PEM keys). Only their public counterparts are deployed. `KEY-FINGERPRINT` identifies the public key for a target; `KEY-SHA256` pins the exact public key file. For XBPS, the fingerprint is displayed in the native client's SSH-style MD5 format; `KEY-SHA256` is the stronger file pin.

The encrypted initial backup is held separately from Git. On its owner machine it is `~/.local/share/wind-pages-signing/keys.tar.gpg`, with a backup passphrase in the desktop keyring entry **Wind Pages signing backup**. Keep independently recoverable copies of the encrypted archive and the passphrase. Use `gh secret set NAME --env linux-signing` with redirected input when restoring a credential; never put the actual value in a command argument or print it. Changing a public signing key intentionally requires a migration plan and updated client pins; an accidental change is rejected by the workflow.
