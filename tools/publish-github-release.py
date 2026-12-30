#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Publish a verified Synapse Continuity release bundle to GitHub Releases via gh CLI."""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import subprocess
import sys


def main() -> int:
    ap = argparse.ArgumentParser(description="Publish Synapse Continuity release artifacts via gh release create")
    ap.add_argument("--bundle-dir", required=True, help="Directory produced by tools/build-release-bundle.py")
    ap.add_argument("--repo", default="synapse-linux/synapse-continuity")
    ap.add_argument("--target", default="develop")
    args = ap.parse_args()

    bdir = Path(args.bundle_dir).resolve()
    man = json.loads((bdir / "continuity-releases.json").read_text(encoding="utf-8"))
    tag = man["tag"]
    notes = bdir / "RELEASE-NOTES.md"
    files = [bdir / a["fileName"] for a in man["artifacts"]] + [
        bdir / "SHA256SUMS",
        bdir / "SHA256SUMS.ed25519.sig",
        bdir / "release-signing-ed25519.pub",
        bdir / "THIRD-PARTY-NOTICES.txt",
    ]
    for f in files:
        if not f.is_file():
            print(f"ERROR: missing artifact {f}", file=sys.stderr)
            return 1

    cmd = [
        "gh",
        "release",
        "create",
        tag,
        "--repo",
        args.repo,
        "--target",
        args.target,
        "--prerelease",
        "--title",
        f"Synapse Continuity {tag} — Windows 10/11 & Linux Clients",
    ]
    if notes.is_file():
        cmd.extend(["--notes-file", str(notes)])
    else:
        cmd.extend(["--notes", f"Synapse Continuity {tag} pre-release packages."])
    cmd.extend(str(f) for f in files)
    subprocess.run(cmd, check=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
