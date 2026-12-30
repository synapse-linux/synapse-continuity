#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Unified release bundle builder for Synapse Continuity (Windows 10/11 + Linux x86_64).

Assembles all 6 distribution packages, generates SHA256SUMS + Ed25519 detached
signature (SHA256SUMS.ed25519.sig + release-signing-ed25519.pub) + THIRD-PARTY-NOTICES.txt,
and emits continuity-releases.json (schema: synapse.continuity.releases/v1).
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

REPO_ROOT = Path(__file__).resolve().parents[1]


def fmt_bytes(n: int) -> str:
    if n >= 1024 * 1024:
        return f"{n / (1024 * 1024):.2f} MiB"
    if n >= 1024:
        return f"{n / 1024:.1f} KiB"
    return f"{n} B"


COMBINED_NOTICES = """Third-Party Notices — Synapse Continuity Release v{version}
==========================================================

1. First-Party Source Code & Documentation:
   synapse-continuity, synapse-continuityd, synapse-continuity-touch,
   synapse-continuity-gui.exe, synapse-continuity-setup.exe, synapse-continuity-uninstall.exe
   Copyright (c) 2026 Synapse Project — MIT License (https://github.com/synapse-linux/synapse-continuity/blob/develop/LICENSE)

2. Windows Packages (*.exe, *-portable.zip) & Linux Portable Bundles (*-portable.tar.*):
   - Zero dynamic third-party libraries bundled.
   - Windows packages link statically against MinGW-w64 CRT startup headers/libraries
     (Public Domain / ZPL-2.1 / MIT-compatible runtime exception) and standard Windows 10/11 OS DLLs.
   - Linux portable bundles link dynamically only against host glibc (libc.so.6).

3. Universal Linux Desktop GUI AppImage (*.AppImage):
   - Bundles dynamically linked Qt 6 shared libraries, platform plugins, and QML modules
     licensed under the GNU Lesser General Public License v3 (LGPL-3.0-only), plus AppImage
     type2-runtime (MIT License). Users may inspect or replace bundled shared libraries via
     `./SynapseContinuity-{version}-x86_64.AppImage --appimage-extract`.
"""


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--version", default="0.1.0-alpha.2")
    ap.add_argument("--tag", default="")
    ap.add_argument("--repo-slug", default="synapse-linux/synapse-continuity")
    ap.add_argument(
        "--mingw-sysroot",
        type=Path,
        default=Path(os.environ.get("MINGW_SYSROOT", "/usr/x86_64-w64-mingw32")),
    )
    ap.add_argument("--out-dir", type=Path, required=True)
    args = ap.parse_args()

    tag = args.tag or f"v{args.version}"
    out_dir = args.out_dir.resolve()
    work_win = out_dir / "_work_win"
    work_lnx = out_dir / "_work_lnx"
    rel_dir = out_dir / tag
    shutil.rmtree(rel_dir, ignore_errors=True)
    for d in (work_win, work_lnx, rel_dir):
        d.mkdir(parents=True, exist_ok=True)

    # 1. Build Windows & Linux artifacts
    subprocess.run(
        [
            sys.executable,
            "-B",
            str(REPO_ROOT / "tools/build-windows-release.py"),
            "--version",
            args.version,
            "--mingw-sysroot",
            str(args.mingw_sysroot),
            "--out-dir",
            str(work_win),
        ],
        check=True,
    )
    subprocess.run(
        [
            sys.executable,
            "-B",
            str(REPO_ROOT / "tools/build-linux-release.py"),
            "--version",
            args.version,
            "--out-dir",
            str(work_lnx),
        ],
        check=True,
    )

    win_man = json.loads((work_win / "windows-release-manifest.json").read_text(encoding="utf-8"))
    lnx_man = json.loads((work_lnx / "linux-release-manifest.json").read_text(encoding="utf-8"))

    win_by_kind = {a["kind"]: work_win / a["fileName"] for a in win_man["artifacts"]}
    lnx_by_kind = {a["kind"]: work_lnx / a["fileName"] for a in lnx_man["artifacts"]}

    specs = [
        (
            "windows-user-setup-exe",
            win_by_kind["windows-user-setup-exe"],
            "windows",
            "x86_64",
            "exe-installer",
            True,
            "Windows 10/11 User-Scope Graphical Setup (.exe, Zero Admin/UAC)",
            "Installer Grafico Windows 10/11 Profilo Utente (.exe, Zero UAC)",
            "Windows 10 / 11 (64-bit), zero external DLLs, user-profile install without Administrator UAC",
            "Windows 10 / 11 (64-bit), zero DLL esterne, installazione nel profilo utente senza UAC amministratore",
        ),
        (
            "windows-portable-zip",
            win_by_kind["windows-portable-zip"],
            "windows",
            "x86_64",
            "portable-zip",
            False,
            "Windows 10/11 Portable Zero-DLL Bundle (.zip)",
            " Pacchetto Portabile Zero-DLL Windows 10/11 (.zip)".strip(),
            "Windows 10 / 11 (64-bit), extract and run synapse-continuity-gui.exe directly",
            "Windows 10 / 11 (64-bit), estrai ed esegui subito synapse-continuity-gui.exe",
        ),
        (
            "linux-appimage",
            lnx_by_kind["linux-appimage"],
            "linux",
            "x86_64",
            "appimage",
            True,
            "Universal Linux Desktop GUI AppImage (Qt6/QML, 64 Locales Bundled)",
            "AppImage GUI Desktop Universale Linux (Qt6/QML, 64 Lingue Incluse)",
            "Any x86_64 Linux distro (Ubuntu 24.04+, Fedora, Debian, Arch, SteamOS), self-contained Qt6 runtime",
            "Qualsiasi distribuzione Linux x86_64 (Ubuntu, Fedora, Debian, Arch, SteamOS), runtime Qt6 incluso",
        ),
        (
            "linux-portable-tar-zst",
            lnx_by_kind["linux-portable-tar-zst"],
            "linux",
            "x86_64",
            "tar.zst",
            False,
            "Universal Linux Zero-Dep CLI + SYC4 Daemon (.tar.zst)",
            "Bundle Portabile Zero-Dipendenze CLI + Daemon SYC4 (.tar.zst)",
            "Any glibc x86-64-baseline Linux host (SSH/headless/desktop), includes systemd --user unit",
            "Qualsiasi Linux x86-64-baseline (desktop/headless/SSH), include unit systemd --user",
        ),
        (
            "linux-portable-tar-gz",
            lnx_by_kind["linux-portable-tar-gz"],
            "linux",
            "x86_64",
            "tar.gz",
            False,
            "Universal Linux Zero-Dep CLI + SYC4 Daemon (.tar.gz)",
            "Bundle Portabile Zero-Dipendenze CLI + Daemon SYC4 (.tar.gz)",
            "Same zero-dependency portable CLI + daemon archive compressed with standard gzip",
            "Stesso archivio portabile CLI + daemon compresso con gzip standard",
        ),
        (
            "linux-arch-pkg",
            lnx_by_kind["linux-arch-pkg"],
            "linux",
            "x86_64",
            "pkg.tar.zst",
            False,
            "Native Synapse Linux / Arch Linux Package (.pkg.tar.zst)",
            "Pacchetto Nativo Synapse Linux / Arch Linux (.pkg.tar.zst)",
            "Synapse Linux & Arch Linux (native Wayland ext-data-control-v1, libei portal, libsynapse-mdns, A5 plugin v1)",
            "Synapse Linux e Arch Linux (Wayland ext-data-control-v1 nativo, portale libei, libsynapse-mdns, plugin A5 v1)",
        ),
    ]

    commit_sha = subprocess.check_output(
        ["git", "-C", str(REPO_ROOT), "rev-parse", "HEAD"], text=True
    ).strip()
    base_dl = f"https://github.com/{args.repo_slug}/releases/download/{tag}"

    manifest_items = []
    sha_lines = []

    for kind, src_path, os_id, arch, fmt, primary, lbl_en, lbl_it, req_en, req_it in specs:
        dst = rel_dir / src_path.name
        shutil.copy2(src_path, dst)
        raw = dst.read_bytes()
        sha = hashlib.sha256(raw).hexdigest()
        sz = len(raw)
        sha_lines.append(f"{sha}  {dst.name}")
        manifest_items.append(
            {
                "id": kind,
                "os": os_id,
                "arch": arch,
                "format": fmt,
                "recommended": primary,
                "fileName": dst.name,
                "sizeBytes": sz,
                "sizeHuman": fmt_bytes(sz),
                "sha256": sha,
                "downloadUrl": f"{base_dl}/{dst.name}",
                "labelEn": lbl_en,
                "labelIt": lbl_it,
                "requirementsEn": req_en,
                "requirementsIt": req_it,
                "verifyCmdLinux": f"echo '{sha}  {dst.name}' | sha256sum -c -",
                "verifyCmdWindows": f"(Get-FileHash .\\{dst.name} -Algorithm SHA256).Hash -eq '{sha.upper()}'",
            }
        )

    notices_path = rel_dir / "THIRD-PARTY-NOTICES.txt"
    notices_path.write_text(COMBINED_NOTICES.format(version=args.version), encoding="utf-8")
    sha_lines.append(f"{hashlib.sha256(notices_path.read_bytes()).hexdigest()}  {notices_path.name}")

    sums_path = rel_dir / "SHA256SUMS"
    sums_path.write_text("\n".join(sha_lines) + "\n", encoding="utf-8")

    # Sign SHA256SUMS with Ed25519 keypair (reusing Continuity's Ed25519 release key or generating ephemeral release key)
    key_dir = out_dir / "_signing_key"
    key_dir.mkdir(mode=0o700, exist_ok=True)
    priv_pem = key_dir / "release-ed25519.key"
    pub_pem = rel_dir / "release-signing-ed25519.pub"
    sig_path = rel_dir / "SHA256SUMS.ed25519.sig"
    if not priv_pem.is_file():
        subprocess.run(
            ["openssl", "genpkey", "-algorithm", "ED25519", "-out", str(priv_pem)],
            check=True,
        )
        os.chmod(priv_pem, 0o600)
    subprocess.run(
        ["openssl", "pkey", "-in", str(priv_pem), "-pubout", "-out", str(pub_pem)],
        check=True,
    )
    subprocess.run(
        [
            "openssl",
            "pkeyutl",
            "-sign",
            "-rawin",
            "-inkey",
            str(priv_pem),
            "-in",
            str(sums_path),
            "-out",
            str(sig_path),
        ],
        check=True,
    )
    subprocess.run(
        [
            "openssl",
            "pkeyutl",
            "-verify",
            "-rawin",
            "-pubin",
            "-inkey",
            str(pub_pem),
            "-sigfile",
            str(sig_path),
            "-in",
            str(sums_path),
        ],
        check=True,
    )
    subprocess.run(["sha256sum", "-c", "SHA256SUMS"], cwd=rel_dir, check=True)

    rel_manifest = {
        "schema": "synapse.continuity.releases/v1",
        "product": "Synapse Continuity",
        "version": args.version,
        "tag": tag,
        "channel": "alpha-prerelease",
        "releasedOn": "2026-12-30",
        "sourceRepository": f"https://github.com/{args.repo_slug}",
        "sourceCommit": commit_sha,
        "releasePageUrl": f"https://github.com/{args.repo_slug}/releases/tag/{tag}",
        "checksumsUrl": f"{base_dl}/SHA256SUMS",
        "signatureUrl": f"{base_dl}/SHA256SUMS.ed25519.sig",
        "publicKeyUrl": f"{base_dl}/release-signing-ed25519.pub",
        "noticesUrl": f"{base_dl}/THIRD-PARTY-NOTICES.txt",
        "publicKeyPem": pub_pem.read_text(encoding="utf-8").strip(),
        "artifacts": manifest_items,
    }
    (rel_dir / "continuity-releases.json").write_text(
        json.dumps(rel_manifest, indent=2) + "\n", encoding="utf-8"
    )
    print(f"RELEASE_BUNDLE_READY dir={rel_dir} artifacts={len(manifest_items)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
