# Publishing the Linux repositories

[`Linux packaging`](../../.github/workflows/linux-packaging.yml) builds and tests the native packages. [`Linux repositories`](../../.github/workflows/linux-pages.yml) takes a successful packaging run, checks the upstream release and its checksums, and assembles separate repositories. The signed candidate must pass a native HTTP install, smoke test, reinstall and removal for every target before the workflow pushes `gh-pages` and deploys to [GitHub Pages](https://dz-red.github.io/Wind-Lang/). A second matrix tests the public HTTPS endpoint. When another release is available, the pre-deployment matrix first installs the previous public version and checks the upgrade to the candidate.

## Runs and versions

```sh
gh workflow run linux-pages.yml --ref main -f build-run=47404811056 -f source-tag=v2.0.0
gh workflow run linux-pages.yml --ref main -f build-run=47404811056 -f source-tag=v2.0.0 -f publish=true
```

The first command uses temporary keys and does not deploy. The second uses the `linux-signing` environment, restricted to `main`. For a new release, prepare the tagged upstream archives and GitHub release draft first. Before publishing the draft, commit the reviewed native recipes (version, dependencies, checksums and arch `.SRCINFO`) and a manifest `packaging/ci/releases/<tag>.sha256` to `main`. The manifest pins `SHA256SUMS`, the source archive and the Linux x86-64 binary archive. Release-triggered packaging uses the recipes from `main` and the source from the release tag. A successful stable release-triggered build starts publication automatically; a normal push build does not. Unreviewed tags fail closed. The build scripts expect the first Debian revision (`-1`) for each new upstream version. Keep package revisions monotonic for all targets.

Existing package files are retained in each target's directory. A repeated deployment of the same upstream tag must reuse the exact same build run and signed tree; it cannot overwrite 2.0.0 with a newly built set. XBPS indexes the newest package per name but retains older signed files. To recover a deployment failure after the branch has been pushed, dispatch with the same tag and build run and `publish=true` again.

## Signing credentials

`linux-signing` expects four separate credentials: `WIND_APT_GPG` and `WIND_RPM_GPG` (armored OpenPGP signing keys), `WIND_APK_RSA` and `WIND_XBPS_RSA` (RSA PEM keys). Only their public counterparts are deployed. `KEY-FINGERPRINT` identifies the public key for a target; `KEY-SHA256` pins the exact public key file. For XBPS, the fingerprint is displayed in the native client's SSH-style MD5 format; `KEY-SHA256` is the stronger file pin.

The encrypted initial backup is held separately from Git. On its owner machine it is `~/.local/share/wind-pages-signing/keys.tar.gpg`, with a backup passphrase in the desktop keyring entry **Wind Pages signing backup**. Keep independently recoverable copies of the encrypted archive and the passphrase. Use `gh secret set NAME --env linux-signing` with redirected input when restoring a credential; never put the actual value in a command argument or print it. Changing a public signing key intentionally requires a migration plan and updated client pins; an accidental change is rejected by the workflow.
