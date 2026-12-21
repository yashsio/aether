#!/usr/bin/env python3
"""Generate the GitHub release body from CHANGELOG.md and the built assets.

Usage:
    RELEASE_TAG=v1.0.0 python3 scripts/release_notes.py dist
    RELEASE_TAG=v1.0.0 python3 scripts/release_notes.py --check
    RELEASE_TAG=v1.0.0 python3 scripts/release_notes.py --check --allow-prerelease

The changelog section for the tag's version (or its base version for
prereleases such as v1.0.0-beta.1) is embedded in the release body together
with download, verification and installation instructions. With
--allow-prerelease a version without its own section also accepts a
prerelease section such as [1.0.0-rc.1]; CI uses this while a release
candidate is being prepared.
"""

from __future__ import annotations

import os
import re
import subprocess
import sys
from pathlib import Path

REPO = "yashsio/aether"
HEADING = re.compile(r"^## \[([^\]]+)\]")
LINK_REF = re.compile(r"^\[[^\]]+\]:\s")


def release_tag() -> str:
    tag = os.environ.get("RELEASE_TAG", "").strip()
    if not tag:
        sys.exit("RELEASE_TAG is not set")
    return tag


def changelog_section(text: str, version: str) -> str | None:
    lines = text.splitlines()
    start = None
    for index, line in enumerate(lines):
        match = HEADING.match(line)
        if start is None:
            if match and match.group(1) == version:
                start = index + 1
            continue
        if match:
            return "\n".join(lines[start:index]).strip("\n")
        if LINK_REF.match(line):
            return "\n".join(lines[start:index]).strip("\n")
    if start is not None:
        return "\n".join(lines[start:]).strip("\n")
    return None


def find_section(text: str, version: str, *, allow_prerelease: bool = False) -> str | None:
    base = version.split("-", 1)[0]
    candidates = [version, base]
    if allow_prerelease:
        prefix = f"{base}-"
        for line in text.splitlines():
            match = HEADING.match(line)
            if match and match.group(1).startswith(prefix):
                candidates.append(match.group(1))
    for candidate in dict.fromkeys(candidates):
        section = changelog_section(text, candidate)
        if section:
            return section
    return None


def platform_for(asset: Path) -> str:
    if "x86_64" in asset.name:
        return "Linux x86_64"
    if "aarch64" in asset.name:
        return "Linux aarch64"
    return "Linux"


def asset_order(asset: Path) -> tuple[int, str]:
    for index, arch in enumerate(("x86_64", "aarch64")):
        if arch in asset.name:
            return index, asset.name
    return len(("x86_64", "aarch64")), asset.name


NOREPLY = re.compile(r"^(?:\d+\+)?([A-Za-z0-9-]+)@users\.noreply\.github\.com$")
COAUTHOR = re.compile(r"^\s*(.*?)\s*<([^>]+)>\s*$")


def contributor_label(name: str, email: str) -> str | None:
    """Return a display label for a commit author, or None for bots."""
    name = name.strip()
    email = email.strip()
    if name.endswith("[bot]") or "[bot]" in email:
        return None
    match = NOREPLY.match(email)
    if match:
        return f"@{match.group(1)}"
    return name or None


def git_output(args: list[str]) -> str | None:
    try:
        result = subprocess.run(
            ["git", *args], check=True, capture_output=True, text=True
        )
    except (OSError, subprocess.CalledProcessError):
        return None
    return result.stdout


def git_contributors(tag: str) -> list[str]:
    """List authors and co-authors since the previous stable tag."""
    previous = git_output(
        [
            "describe", "--tags", "--abbrev=0", "--match", "v*",
            "--exclude", "v*-*", f"{tag}^",
        ]
    )
    revision = f"{previous.strip()}..{tag}" if previous else tag
    log = git_output(
        [
            "log",
            "--format=%x1e%aN%x1f%aE%x1f%(trailers:key=Co-authored-by,valueonly)",
            revision,
        ]
    )
    if log is None:
        return []

    labels: set[str] = set()
    for record in log.split("\x1e"):
        if not record.strip():
            continue
        fields = record.split("\x1f")
        label = contributor_label(fields[0], fields[1] if len(fields) > 1 else "")
        if label:
            labels.add(label)
        coauthors = fields[2] if len(fields) > 2 else ""
        for coauthor in coauthors.splitlines():
            match = COAUTHOR.match(coauthor)
            if match:
                label = contributor_label(match.group(1), match.group(2))
                if label:
                    labels.add(label)
    return sorted(labels, key=str.casefold)


def build_body(
    tag: str,
    section: str,
    assets: list[Path],
    sboms: list[Path],
    contributors: list[str],
) -> str:
    lines = ["## What's Changed", "", section, "", "## Downloads", ""]
    lines += ["| Platform | Asset |", "| --- | --- |"]
    for asset in assets:
        lines.append(f"| {platform_for(asset)} | `{asset.name}` |")
    lines.append("")

    if sboms:
        lines += ["### Software bill of materials", ""]
        for sbom in sboms:
            lines.append(f"- `{sbom.name}` (CycloneDX, build-time dependencies)")
        lines.append("")

    first = assets[0].name
    directory = first.removesuffix(".tar.gz")
    patterns = "aether-*.tar.gz aether-*.cdx.json" if sboms else "aether-*.tar.gz"
    lines += [
        "## Verify",
        "",
        "Download `SHA256SUMS` and the assets you need, then verify them with",
        "the GitHub CLI (`gh attestation verify` checks the signed build",
        "provenance issued by this workflow):",
        "",
        "```sh",
        "sha256sum -c --ignore-missing SHA256SUMS",
        f"for f in {patterns}; do",
        f"  gh attestation verify \"$f\" --repo {REPO}",
        "done",
        "```",
        "",
        "## Install",
        "",
        "```sh",
        f"tar -xzf {first}",
        f"install -Dm755 {directory}/bin/aether ~/.local/bin/aether",
        f"install -Dm644 {directory}/share/applications/aether.desktop ~/.local/share/applications/aether.desktop",
        f"install -Dm644 {directory}/share/icons/hicolor/scalable/apps/aether.svg ~/.local/share/icons/hicolor/scalable/apps/aether.svg",
        "```",
        "",
        f"The tarball is a static binary; replace `{first}` with the aarch64 "
        "asset on ARM systems. Nix users can install the same release with "
        f"`nix run github:{REPO}/{tag}` or `nix profile install github:{REPO}/{tag}`.",
    ]
    if contributors:
        lines += [
            "",
            "## Contributors",
            "",
            "Thanks to everyone who contributed to this release:",
            "",
            *(f"- {contributor}" for contributor in contributors),
        ]
    return "\n".join(lines) + "\n"


def main() -> None:
    flags = {arg for arg in sys.argv[1:] if arg.startswith("--")}
    args = [arg for arg in sys.argv[1:] if not arg.startswith("--")]
    check_only = "--check" in flags
    allow_prerelease = "--allow-prerelease" in flags
    dist = Path(args[0] if args else "dist")
    tag = release_tag()
    version = tag[1:] if tag.startswith("v") else tag

    text = Path("CHANGELOG.md").read_text(encoding="utf-8")
    section = find_section(text, version, allow_prerelease=allow_prerelease)
    if section is None:
        sys.exit(f"CHANGELOG.md has no section for {version}")

    if check_only:
        print(f"CHANGELOG.md has release notes for {version}")
        return

    assets = sorted(dist.glob("*.tar.gz"), key=asset_order)
    if not assets:
        sys.exit(f"no tarballs found in {dist}")
    sboms = sorted(dist.glob("*.cdx.json"), key=asset_order)

    body = build_body(tag, section, assets, sboms, git_contributors(tag))
    output = dist / "release-body.md"
    output.write_text(body, encoding="utf-8")
    print(body)


if __name__ == "__main__":
    main()
