# Releasing Aether

This document is the release policy and checklist for maintainers. Releases
are driven by tags; the tag, the version file and the hand-written changelog
must agree before anything is published.

## Versioning

Aether uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

- The version lives only in the top-level `VERSION` file (`MAJOR.MINOR.PATCH`).
  CMake reads it for `project()`, the Nix package derives `version` from it,
  and the release workflow validates it. There is no second copy to update.
- Release tags are `v` followed by the exact `VERSION` value, for example
  `v1.0.0`. Pre-releases use a SemVer suffix such as `v1.1.0-rc.1`; any tag
  containing `-` is published as a GitHub pre-release.
- Bump `MAJOR` for incompatible changes to the CLI, keybinds, configuration or
  package outputs, `MINOR` for backwards-compatible features, and `PATCH` for
  fixes. Pre-1.0 releases follow the same rules as a matter of policy.

## Changelog

`CHANGELOG.md` follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/)
and is written by hand. Do not use git-cliff or another commit generator;
entries should describe user-visible changes, not commit messages.

- Add changes under `## [Unreleased]` as part of the PR that makes them, using
  the `Added`, `Changed`, `Deprecated`, `Removed`, `Fixed` and `Security`
  headings. Link related issues or pull requests when useful.
- For a release, rename `Unreleased` to the new version with its date, add a
  fresh empty `Unreleased` section, and update the comparison links at the
  bottom of the file.
- For a pre-release, keep `VERSION` at the base version (for example `1.0.0`)
  and give the changelog section the suffixed version (`1.0.0-rc.1`). After
  testing, rename that section to the final version and release date and tag
  the tested commit as `v1.0.0`. CI's version check accepts a prerelease
  section for `VERSION` (`--allow-prerelease`), while the release workflow
  still requires the section for the tag being published.
- The release body is generated from the version's changelog section by
  `scripts/release_notes.py`; CI runs the same script in `--check` mode so a
  missing section fails before a tag is pushed.

## Release workflow

`.github/workflows/release.yml` runs on `v*` tags and on manual dispatch of an
existing tag. It has three stages:

1. **validate** checks that `VERSION` is `MAJOR.MINOR.PATCH`, that the tag
   matches it (or is a pre-release of it), and that `CHANGELOG.md` has a
   section for the version.
2. **build** runs in a matrix (`x86_64` on `ubuntu-latest`, `aarch64` on
   `ubuntu-24.04-arm`) with `attestations: write` and `id-token: write`:
   - builds `packages.<system>.static` from the Nix flake;
   - packages a deterministic tarball (`tar --sort=name --mtime=@0 --owner=0
     --group=0 --numeric-owner` and `gzip -n`) containing the static binary,
     desktop entry, icon, README and LICENSE;
   - rejects dynamically linked binaries and checks `aether --version`;
   - runs the binary in a network-isolated `ubuntu:24.04` container to prove
     it has no host library dependencies;
   - generates a CycloneDX SBOM of the build-time dependency closure with
     `sbomnix` and checks its subject is `aether` at the expected version;
   - creates GitHub build provenance attestations for the tarballs and SBOMs.
3. **release** runs in the `release` environment, downloads both
   architectures, writes `SHA256SUMS`, renders the release body (changelog,
   asset table, verification and install commands, and a contributors list
   since the previous stable tag) and creates the GitHub release. Manual
   dispatch can update assets on an existing release. The checkout uses full
   history so the contributors list can be computed.

Each tarball is the core static build: built-in codecs plus WebP and the CPU
renderer only. Nix users get the full-featured package from the flake, and
`packages.<system>.static` is available there too. See
[build.md](build.md#releases) for the package details.

### Verifying a release

Users and maintainers can verify the downloaded assets with:

```sh
sha256sum -c --ignore-missing SHA256SUMS
for f in aether-*.tar.gz aether-*.cdx.json; do
  gh attestation verify "$f" --repo yashsio/aether
done
```

`gh attestation verify` validates the Sigstore-signed provenance against the
workflow identity and the source commit, so it requires no repository secret.
The SBOMs (`*.cdx.json`) document the build-time dependency closure and are
attached alongside the tarballs.

## Repository setup

These settings are configured once in the GitHub repository and are required
for the policy to hold:

- **Tag protection / ruleset** for `v*`: restrict tag creation and deletion
  to maintainers. A ruleset (Settings -> Rules -> Rulesets -> New tag ruleset)
  targeting `v*` with "Restrict creations" and "Restrict deletions" is the
  current mechanism; classic tag protection rules can be used instead.
- **`release` environment** (Settings -> Environments -> New environment):
  add required reviewers (maintainers) and restrict deployment branches and
  tags to `v*`. The `release` job waits for approval before it can write the
  GitHub release.
- **Actions permissions**: keep the default workflow token read-only
  (Settings -> Actions -> General -> Workflow permissions). The workflow
  requests `contents: write` only in the release job and `id-token: write` /
  `attestations: write` only in the build jobs.
- **Branch protection on `main`** with the CI checks required, so the commit
  being tagged has passed tests.

## Release checklist

1. Update `VERSION` and `CHANGELOG.md` in a PR (Unreleased entries moved to
   the new version, date filled in, compare links updated). Let CI pass and
   merge.
2. Confirm the checked-out `main` is the commit to release and the tree is
   clean. Optionally build `nix build .#static` and run the binary locally.
3. Create and push the signed tag:
   ```sh
   git tag -s "v$(cat VERSION)" -m "Aether $(cat VERSION)"
   git push origin "v$(cat VERSION)"
   ```
   Pushing requires maintainer access to `v*` tags.
4. Approve the `release` environment deployment when the build jobs finish.
5. Check the published release: tarballs for both architectures, SBOMs and
   `SHA256SUMS` are attached, the body matches the changelog, and the
   pre-release flag is correct. Verify one download with `sha256sum` and
   `gh attestation verify`.
6. Announce the release if applicable.

If a release is broken, delete the GitHub release (or mark it as a
pre-release), revert the fix on `main`, bump the patch version and cut a new
tag. Do not move or reuse a published tag; delete the bad tag only if the
release was never published.

## Distribution packages

Nix is the primary distribution channel and needs no extra automation: users
follow the flake's `main` branch or pin a tag.

AUR packaging, if maintained, lives outside this repository. Its `PKGBUILD`
should use the release tarball and checksum from `SHA256SUMS` rather than
building from a moving source; an update can be scripted against a release
tag, but publishing to the AUR requires a maintainer's SSH key and should not
run in the public release workflow. Do not commit `packaging/` or AUR files
here unless a maintainer explicitly decides to maintain them in-tree.
