#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Deterministic Linux (x86_64) release packager for Synapse Continuity.

Produces and verifies:
1. SynapseContinuity-<version>-linux-x86_64-portable.tar.zst (Zero-dep C17 CLI + SYC4 daemon + systemd user unit)
2. SynapseContinuity-<version>-linux-x86_64-portable.tar.gz  (Universal gzip mirror for systems without zstd)
3. SynapseContinuity-<version>-x86_64.AppImage               (Self-contained Qt6/QML 64-locale Desktop GUI + CLI + daemon)
4. synapse-continuity-<pkgver>-1-x86_64.pkg.tar.zst          (Native Arch / Synapse Linux Pacman package)
"""

from __future__ import annotations

import argparse
import gzip
import hashlib
import io
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tarfile

REPO_ROOT = Path(__file__).resolve().parents[1]
WS_ROOT = REPO_ROOT.parents[1] if REPO_ROOT.parent.name == ".worktrees" else REPO_ROOT.parent

SYSTEMD_USER_UNIT = """# SPDX-License-Identifier: MIT
[Unit]
Description=Synapse Continuity Encrypted Peer Daemon (SYC4)
Documentation=https://synapse-linux.github.io/continuity/
After=network-online.target

[Service]
Type=simple
ExecStart=%h/.local/bin/synapse-continuityd --bind 0.0.0.0 --tcp-port 52419 --crypto required
Restart=on-failure
RestartSec=2
NoNewPrivileges=yes
PrivateTmp=yes

[Install]
WantedBy=default.target
"""

INSTALL_USER_SH = """#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PREFIX_BIN="${SYNAPSE_USER_BIN_DIR:-${HOME}/.local/bin}"
UNIT_DIR="${SYNAPSE_USER_UNIT_DIR:-${HOME}/.config/systemd/user}"

mkdir -p "${PREFIX_BIN}" "${UNIT_DIR}"
install -m 0755 "${HERE}/bin/synapse-continuity" "${PREFIX_BIN}/synapse-continuity"
install -m 0755 "${HERE}/bin/synapse-continuityd" "${PREFIX_BIN}/synapse-continuityd"
install -m 0644 "${HERE}/systemd/synapse-continuityd.service" "${UNIT_DIR}/synapse-continuityd.service"

echo "Installed synapse-continuity and synapse-continuityd into ${PREFIX_BIN}"
echo "To enable background peer listener: systemctl --user daemon-reload && systemctl --user enable --now synapse-continuityd.service"
"""

UNINSTALL_USER_SH = """#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail
PREFIX_BIN="${SYNAPSE_USER_BIN_DIR:-${HOME}/.local/bin}"
UNIT_DIR="${SYNAPSE_USER_UNIT_DIR:-${HOME}/.config/systemd/user}"

if command -v systemctl >/dev/null 2>&1; then
    systemctl --user disable --now synapse-continuityd.service >/dev/null 2>&1 || true
fi
rm -f "${PREFIX_BIN}/synapse-continuity" "${PREFIX_BIN}/synapse-continuityd" "${UNIT_DIR}/synapse-continuityd.service"
echo "Removed user-scope synapse-continuity binaries and systemd unit."
"""

README_LINUX = """Synapse Continuity for Linux (x86_64)
=====================================
Version: {version}
License: MIT (First-Party Synapse Source)

Contents of Portable Bundle (Zero non-glibc runtime dependencies, x86-64-baseline):
  - bin/synapse-continuity              Deterministic en_US CLI & Versioned JSON Contract Tool
  - bin/synapse-continuityd             SYC4 Encrypted Peer Daemon (Ed25519 / X25519 / ChaCha20-Poly1305, TCP 52419)
  - systemd/synapse-continuityd.service User-scope systemd unit
  - install-user.sh / uninstall-user.sh Zero-root ~/.local/bin installer & uninstaller

Quick Start:
  ./install-user.sh
  ~/.local/bin/synapse-continuity identity --format json
  ~/.local/bin/synapse-continuityd --bind 0.0.0.0 --tcp-port 52419 --crypto required

For the 6-section Qt6/QML Desktop Graphical Panel on any Linux distribution, run:
  chmod +x SynapseContinuity-{version}-x86_64.AppImage
  ./SynapseContinuity-{version}-x86_64.AppImage

Documentation:
  https://synapse-linux.github.io/continuity/
"""

PORTABLE_NOTICES = """Third-Party Notices — Synapse Continuity Portable Linux Bundle
==============================================================

1. First-Party Source Code (synapse-continuity, synapse-continuityd):
   Copyright (c) 2026 Synapse Project — MIT License (see LICENSE).

2. Runtime Dependencies:
   Links dynamically ONLY to standard system C library (glibc libc.so.6).
   Uses built-in first-party RFC 8032 / RFC 7748 / RFC 8439 C17 cryptography.
"""


def verify_x86_64_baseline_and_glibc_only(bin_path: Path) -> None:
    ldd_out = subprocess.check_output(["ldd", str(bin_path)], text=True)
    for line in ldd_out.splitlines():
        m = re.search(r"^\s*([^\s]+)\s+=>", line)
        if m:
            soname = Path(m.group(1)).name
            if not soname.startswith(("libc.so", "libm.so", "libpthread.so", "libdl.so", "librt.so", "ld-linux")):
                raise RuntimeError(f"{bin_path.name} links unexpected non-glibc library: {soname}\n{ldd_out}")

    dis = subprocess.check_output(["objdump", "-d", str(bin_path)], text=True)
    if re.search(r"\bv(pxor|movdqu|movaps|addps|fmadd|perm2|zeroupper)\b", dis):
        raise RuntimeError(f"{bin_path.name} violates x86-64-baseline ISA (contains AVX/VEX instructions)")


def write_deterministic_tar(root_dir: Path, prefix: str) -> bytes:
    buf = io.BytesIO()
    entries = sorted(p for p in root_dir.rglob("*") if p.is_file())
    with tarfile.open(fileobj=buf, mode="w", format=tarfile.PAX_FORMAT) as tf:
        for p in entries:
            rel = p.relative_to(root_dir).as_posix()
            raw = p.read_bytes()
            ti = tarfile.TarInfo(name=f"{prefix}/{rel}")
            ti.size = len(raw)
            ti.mtime = 1798653780
            ti.uid = 0
            ti.gid = 0
            ti.uname = ""
            ti.gname = ""
            ti.mode = 0o755 if (rel.startswith("bin/") or rel.endswith(".sh")) else 0o644
            tf.addfile(ti, io.BytesIO(raw))
    return buf.getvalue()


def build_native_arch_package(out_dir: Path, version: str, env: dict[str, str]) -> Path:
    sdk_dir = out_dir / "arch-sdk"
    core_wt = WS_ROOT / ".worktrees/libsynapse-core-develop"
    if not core_wt.is_dir():
        core_wt = WS_ROOT / "libsynapse-core"
    mdns_wt = WS_ROOT / ".worktrees/libsynapse-mdns-develop"
    if not mdns_wt.is_dir():
        mdns_wt = WS_ROOT / "libsynapse-mdns"

    subprocess.run(["make", "-C", str(core_wt), "clean", "all"], env=env, check=True, capture_output=True)
    subprocess.run(
        ["make", "-C", str(core_wt), f"DESTDIR={sdk_dir}", "PREFIX=/usr", "install"],
        env=env,
        check=True,
        capture_output=True,
    )
    subprocess.run(["make", "-C", str(mdns_wt), "clean", "all"], env=env, check=True, capture_output=True)
    subprocess.run(
        ["make", "-C", str(mdns_wt), f"DESTDIR={sdk_dir}", "PREFIX=/usr", "install"],
        env=env,
        check=True,
        capture_output=True,
    )

    pkgver = version.replace("-", ".")
    pkg_work = out_dir / "makepkg-work"
    shutil.rmtree(pkg_work, ignore_errors=True)
    pkg_work.mkdir(parents=True)

    # Create clean source tarball from working tree
    src_prefix = f"synapse-continuity-{pkgver}"
    src_tar_gz = pkg_work / f"{src_prefix}.tar.gz"
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w") as tf:
        for rel in subprocess.check_output(
            ["git", "-C", str(REPO_ROOT), "ls-files"], text=True
        ).splitlines():
            fp = REPO_ROOT / rel
            if not fp.is_file():
                continue
            raw = fp.read_bytes()
            ti = tarfile.TarInfo(name=f"{src_prefix}/{rel}")
            ti.size = len(raw)
            ti.mtime = 1798653780
            ti.mode = 0o755 if os.access(fp, os.X_OK) else 0o644
            tf.addfile(ti, io.BytesIO(raw))
    src_tar_gz.write_bytes(gzip.compress(buf.getvalue(), compresslevel=6, mtime=0))
    src_sha = hashlib.sha256(src_tar_gz.read_bytes()).hexdigest()

    pkgbuild_txt = f"""# SPDX-License-Identifier: MIT
pkgname=synapse-continuity
pkgver={pkgver}
pkgrel=1
pkgdesc='Synapse Continuity encrypted peer broker, CLI, and 64-locale Qt6 graphical plugin (v1)'
arch=('x86_64')
url='https://synapse-linux.github.io/continuity/'
license=('MIT')
depends=('glibc' 'gcc-libs' 'libsynapse-core' 'libsynapse-mdns' 'systemd-libs' 'wayland' 'libei' 'json-c' 'openssl' 'qt6-base' 'qt6-declarative' 'qt6-quickcontrols2')
options=('!lto' '!debug')
source=('{src_tar_gz.name}')
sha256sums=('{src_sha}')

build() {{
  cd "synapse-continuity-$pkgver"
  make clean CORE_ROOT="{sdk_dir}" MDNS_ROOT="{sdk_dir}"
  SOURCE_DATE_EPOCH=1798653780 make all gui-all CORE_ROOT="{sdk_dir}" MDNS_ROOT="{sdk_dir}" \\
    CPPFLAGS='-D_FORTIFY_SOURCE=3' \\
    CFLAGS='-O2 -g -std=c17 -Wall -Wextra -Wpedantic -Werror -fstack-protector-strong -fPIE -march=x86-64 -mtune=generic' \\
    LDFLAGS='-Wl,-z,relro,-z,now -pie'
}}

package() {{
  cd "synapse-continuity-$pkgver"
  SOURCE_DATE_EPOCH=1798653780 make DESTDIR="$pkgdir" PREFIX=/usr BUILD_GUI=1 install \\
    CORE_ROOT="{sdk_dir}" MDNS_ROOT="{sdk_dir}"
}}
"""
    (pkg_work / "PKGBUILD").write_text(pkgbuild_txt, encoding="utf-8")
    mk_env = {
        **env,
        "PKGDEST": str(out_dir),
        "PKGEXT": ".pkg.tar.zst",
        "HOME": str(pkg_work),
    }
    subprocess.run(["makepkg", "-cfd", "--noconfirm"], cwd=pkg_work, env=mk_env, check=True)
    return next(out_dir.glob(f"synapse-continuity-{pkgver}-1-x86_64.pkg.tar.zst"))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--version", default="0.1.0-alpha.2")
    ap.add_argument("--out-dir", type=Path, required=True)
    args = ap.parse_args()

    out_dir = args.out_dir.resolve()
    p_build = out_dir / "build-linux-portable"
    p_stage = out_dir / "stage-linux-portable"
    shutil.rmtree(p_stage, ignore_errors=True)
    for d in (out_dir, p_build, p_stage / "bin", p_stage / "systemd"):
        d.mkdir(parents=True, exist_ok=True)

    env = {**os.environ, "LC_ALL": "C.UTF-8", "SOURCE_DATE_EPOCH": "1798653780"}

    # 1. Build zero-dependency x86-64-baseline portable CLI + SYC4 daemon
    subprocess.run(
        [
            "cmake",
            "-S",
            str(REPO_ROOT),
            "-B",
            str(p_build),
            "-DCMAKE_BUILD_TYPE=Release",
            "-DCMAKE_C_FLAGS=-march=x86-64 -mtune=generic",
            "-DSYNAPSE_USE_OPENSSL=OFF",
            "-DSYNAPSE_BUILD_QT_GUI=OFF",
            "-DSYNAPSE_BUILD_TESTS=ON",
        ],
        env=env,
        check=True,
    )
    subprocess.run(["cmake", "--build", str(p_build), "-j4"], env=env, check=True)
    subprocess.run(["ctest", "--test-dir", str(p_build), "--output-on-failure"], env=env, check=True)

    for bname in ("synapse-continuity", "synapse-continuityd"):
        dst = p_stage / "bin" / bname
        shutil.copy2(p_build / bname, dst)
        subprocess.run(["strip", "--strip-unneeded", str(dst)], env=env, check=True)
        verify_x86_64_baseline_and_glibc_only(dst)

    (p_stage / "systemd/synapse-continuityd.service").write_text(SYSTEMD_USER_UNIT, encoding="utf-8")
    (p_stage / "install-user.sh").write_text(INSTALL_USER_SH, encoding="utf-8")
    (p_stage / "uninstall-user.sh").write_text(UNINSTALL_USER_SH, encoding="utf-8")
    (p_stage / "README-LINUX.txt").write_text(README_LINUX.format(version=args.version), encoding="utf-8")
    shutil.copy2(REPO_ROOT / "LICENSE", p_stage / "LICENSE")
    (p_stage / "THIRD-PARTY-NOTICES.txt").write_text(PORTABLE_NOTICES, encoding="utf-8")

    raw_tar = write_deterministic_tar(p_stage, f"SynapseContinuity-{args.version}-linux-x86_64")
    tar_zst_name = f"SynapseContinuity-{args.version}-linux-x86_64-portable.tar.zst"
    tar_gz_name = f"SynapseContinuity-{args.version}-linux-x86_64-portable.tar.gz"
    tar_zst_path = out_dir / tar_zst_name
    tar_gz_path = out_dir / tar_gz_name

    zstd_bytes = subprocess.check_output(["zstd", "-19", "-c"], input=raw_tar)
    tar_zst_path.write_bytes(zstd_bytes)
    tar_gz_path.write_bytes(gzip.compress(raw_tar, compresslevel=9, mtime=0))

    # 2. Build Self-Contained Universal Desktop GUI AppImage
    subprocess.run(
        ["bash", str(REPO_ROOT / "tools/build-universal-appimage.sh"), str(out_dir), args.version],
        env=env,
        check=True,
    )
    appimage_name = f"SynapseContinuity-{args.version}-x86_64.AppImage"
    appimage_path = out_dir / appimage_name
    if not appimage_path.is_file():
        raise RuntimeError(f"Expected AppImage was not created: {appimage_path}")

    # 3. Build Native Arch / Synapse Linux .pkg.tar.zst
    arch_pkg_path = build_native_arch_package(out_dir, args.version, env)

    artifacts = []
    for kind, p in (
        ("linux-appimage", appimage_path),
        ("linux-portable-tar-zst", tar_zst_path),
        ("linux-portable-tar-gz", tar_gz_path),
        ("linux-arch-pkg", arch_pkg_path),
    ):
        artifacts.append(
            {
                "kind": kind,
                "fileName": p.name,
                "sizeBytes": p.stat().st_size,
                "sha256": hashlib.sha256(p.read_bytes()).hexdigest(),
            }
        )

    summary = {
        "schema": "synapse.continuity.linux-build/v1",
        "version": args.version,
        "artifacts": artifacts,
    }
    (out_dir / "linux-release-manifest.json").write_text(
        json.dumps(summary, indent=2) + "\n", encoding="utf-8"
    )
    print(json.dumps(summary, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
