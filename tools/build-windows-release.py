#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Deterministic Windows 10/11 (x86_64) release packager for Synapse Continuity.

Produces:
1. SynapseContinuity-<version>-windows-x86_64-portable.zip (Zero-DLL portable bundle)
2. SynapseContinuity-<version>-windows-x86_64-setup.exe (Zero-UAC graphical user-scope installer
   embedding SHA-256-verified RT_RCDATA payloads + COM shortcuts + HKCU Uninstall)
3. Strict PE DLL import audit verifying zero non-OS runtime DLL dependencies.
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
import zipfile

REPO_ROOT = Path(__file__).resolve().parents[1]
ALLOWED_WINDOWS_SYSTEM_DLLS = {
    "ADVAPI32.DLL",
    "BCRYPT.DLL",
    "COMDLG32.DLL",
    "DWMAPI.DLL",
    "DXVA2.DLL",
    "GDI32.DLL",
    "KERNEL32.DLL",
    "MSVCRT.DLL",
    "OLE32.DLL",
    "SHELL32.DLL",
    "USER32.DLL",
    "WS2_32.DLL",
}

FIREWALL_PS1 = """# SPDX-License-Identifier: MIT
# Optional Private-LAN Windows Defender Firewall helper for Synapse Continuity (TCP 52419)
# Run in an elevated PowerShell prompt ONLY if you want other LAN nodes to initiate connections to this PC.
$ErrorActionPreference = 'Stop'
$ExePath = Join-Path $PSScriptRoot 'synapse-continuityd.exe'
New-NetFirewallRule -DisplayName 'Synapse Continuity Encrypted Peer Channel (TCP 52419)' `
    -Direction Inbound -Action Allow -Protocol TCP -LocalPort 52419 `
    -Profile Private -Program $ExePath -Description 'Authenticated Ed25519 / ChaCha20-Poly1305 Continuity transport'
Write-Host 'Added Private-LAN inbound rule for Synapse Continuity (TCP 52419).'
"""

README_WINDOWS = """Synapse Continuity for Windows 10 / 11 (x86_64)
================================================
Version: {version}
License: MIT (First-Party Synapse Source)

Included Executables (Zero external DLL dependencies):
  - synapse-continuity-gui.exe        Native Win32 Dark-Mode Desktop Client (EN / IT)
  - synapse-continuityd.exe           SYC4 Encrypted Peer Daemon (Ed25519 / X25519 / ChaCha20-Poly1305, TCP 52419)
  - synapse-continuity.exe            Deterministic en_US CLI & Versioned JSON Contract Tool
  - synapse-continuity-uninstall.exe  User-Scope Uninstaller (when installed via Setup)
  - allow-private-lan-firewall.ps1    Optional Private-LAN Windows Firewall rule helper

Quick Start (2 Minutes):
  1. Launch synapse-continuity-gui.exe (starts synapse-continuityd.exe automatically on TCP 52419).
  2. Click "Copy My ID + Key" and run the copied `synapse-continuity trust add ...` command on your
     Linux, macOS, or second Windows machine (and pair its Ed25519 public key here).
  3. Enter your peer's LAN IP address and exchange encrypted clipboard text, SHA-256-verified files,
     URLs/activities, or verified locator alerts.

Documentation & Checksums:
  https://synapse-linux.github.io/continuity/
"""

THIRD_PARTY_NOTICES = """Third-Party Notices — Synapse Continuity Windows Distribution
=============================================================

1. First-Party Source Code (synapse-continuity, synapse-continuityd, synapse-continuity-gui,
   synapse-continuity-setup, synapse-continuity-uninstall):
   Copyright (c) 2026 Synapse Project — Licensed under the MIT License (see LICENSE).

2. MinGW-w64 Runtime Startup & CRT Headers/Libraries (statically linked):
   Public Domain / Zope Public License 2.1 / MIT-compatible permissive runtime exception.
   No GPL/LGPL or OpenSSL/Qt dynamic libraries are bundled in the Windows zero-DLL packages.
"""


def sha256_bytes(data: bytes) -> bytes:
    return hashlib.sha256(data).digest()


def audit_zero_external_dlls(exe_path: Path, objdump_bin: str) -> list[str]:
    out = subprocess.check_output([objdump_bin, "-p", str(exe_path)], text=True)
    dlls = sorted(
        {ln.split("DLL Name:", 1)[1].strip().upper() for ln in out.splitlines() if "DLL Name:" in ln}
    )
    forbidden = [
        d
        for d in dlls
        if d not in ALLOWED_WINDOWS_SYSTEM_DLLS and not d.startswith("API-MS-WIN-CRT-")
    ]
    if forbidden:
        raise RuntimeError(f"{exe_path.name} imports non-system DLLs: {forbidden} (all={dlls})")
    return dlls


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--version", default="0.1.0-alpha.2")
    ap.add_argument("--mingw-sysroot", type=Path, default=Path(os.environ.get("MINGW_SYSROOT", "/usr/x86_64-w64-mingw32")))
    ap.add_argument("--out-dir", type=Path, required=True)
    args = ap.parse_args()

    out_dir = args.out_dir.resolve()
    build_dir = out_dir / "build-win64"
    stage_dir = out_dir / "stage-win64"
    setup_work = out_dir / "setup-build"
    for d in (out_dir, build_dir, stage_dir, setup_work):
        d.mkdir(parents=True, exist_ok=True)

    env = {**os.environ, "LC_ALL": "C", "SOURCE_DATE_EPOCH": "1798653780"}

    # 1. Cross-compile core CLI, SYC4 daemon, Win32 GUI, and Win32 Uninstaller via CMake
    subprocess.run(
        [
            "cmake",
            "-S",
            str(REPO_ROOT),
            "-B",
            str(build_dir),
            "-DCMAKE_BUILD_TYPE=Release",
            f"-DCMAKE_TOOLCHAIN_FILE={REPO_ROOT / 'cmake/toolchains/mingw-w64-x86_64.cmake'}",
            f"-DMINGW_SYSROOT={args.mingw_sysroot}",
            "-DSYNAPSE_USE_OPENSSL=OFF",
            "-DSYNAPSE_BUILD_QT_GUI=OFF",
            "-DSYNAPSE_BUILD_TESTS=OFF",
        ],
        env=env,
        check=True,
    )
    subprocess.run(["cmake", "--build", str(build_dir), "-j4"], env=env, check=True)

    objdump_bin = shutil.which("x86_64-w64-mingw32-objdump") or shutil.which("llvm-objdump") or "objdump"
    strip_bin = shutil.which("x86_64-w64-mingw32-strip") or shutil.which("llvm-strip")

    core_exes = [
        "synapse-continuity.exe",
        "synapse-continuityd.exe",
        "synapse-continuity-gui.exe",
        "synapse-continuity-uninstall.exe",
    ]
    for name in core_exes:
        src_exe = build_dir / name
        dst_exe = stage_dir / name
        shutil.copy2(src_exe, dst_exe)
        if strip_bin:
            subprocess.run([strip_bin, "--strip-unneeded", str(dst_exe)], env=env, check=True)
        audit_zero_external_dlls(dst_exe, objdump_bin)

    (stage_dir / "allow-private-lan-firewall.ps1").write_text(
        FIREWALL_PS1.replace("\n", "\r\n"), encoding="utf-8"
    )
    (stage_dir / "README-WINDOWS.txt").write_text(
        README_WINDOWS.format(version=args.version).replace("\n", "\r\n"), encoding="utf-8"
    )
    shutil.copy2(REPO_ROOT / "LICENSE", stage_dir / "LICENSE")
    (stage_dir / "THIRD-PARTY-NOTICES.txt").write_text(
        THIRD_PARTY_NOTICES.replace("\n", "\r\n"), encoding="utf-8"
    )

    # 2. Build deterministic Portable .zip (excludes uninstaller since portable needs no registry cleanup)
    portable_files = [
        "synapse-continuity-gui.exe",
        "synapse-continuityd.exe",
        "synapse-continuity.exe",
        "allow-private-lan-firewall.ps1",
        "README-WINDOWS.txt",
        "LICENSE",
        "THIRD-PARTY-NOTICES.txt",
    ]
    zip_name = f"SynapseContinuity-{args.version}-windows-x86_64-portable.zip"
    zip_path = out_dir / zip_name
    fixed_dt = (2026, 12, 30, 0, 0, 0)
    with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
        for fn in portable_files:
            data = (stage_dir / fn).read_bytes()
            zi = zipfile.ZipInfo(filename=f"SynapseContinuity/{fn}", date_time=fixed_dt)
            zi.compress_type = zipfile.ZIP_DEFLATED
            zi.external_attr = (0o755 if fn.endswith(".exe") else 0o644) << 16
            zf.writestr(zi, data)

    # 3. Generate SHA-256-verified RT_RCDATA manifest & compile User-Scope Graphical Setup .exe
    setup_files = [*portable_files, "synapse-continuity-uninstall.exe"]
    hdr_lines = [
        "// SPDX-License-Identifier: MIT",
        "#pragma once",
        "#include <stdint.h>",
        "#include <wchar.h>",
        f'#define SETUP_VERSION_WSTR L"{args.version}"',
        f"#define SETUP_PAYLOAD_COUNT {len(setup_files)}U",
        "typedef struct { int res_id; const wchar_t *rel_name; uint32_t expected_size; uint8_t sha256[32]; } setup_payload_entry;",
        "static const setup_payload_entry g_setup_payloads[SETUP_PAYLOAD_COUNT] = {",
    ]
    rc_lines = [
        "// SPDX-License-Identifier: MIT",
        "#include <windows.h>",
        f'101 ICON "{(REPO_ROOT / "adapters/windows/synapse-continuity.ico").as_posix()}"',
        f'1 RT_MANIFEST "{(REPO_ROOT / "adapters/windows/synapse-continuity.manifest").as_posix()}"',
    ]
    for idx, fn in enumerate(setup_files):
        res_id = 500 + idx
        fp = stage_dir / fn
        raw = fp.read_bytes()
        dig = sha256_bytes(raw)
        hex_init = ",".join(f"0x{b:02x}" for b in dig)
        hdr_lines.append(f'    {{{res_id}, L"{fn}", {len(raw)}U, {{{hex_init}}}}},')
        rc_lines.append(f'{res_id} RCDATA "{fp.as_posix()}"')
    hdr_lines.append("};")

    (setup_work / "setup_payload_manifest.h").write_text("\n".join(hdr_lines) + "\n", encoding="utf-8")
    (setup_work / "continuity_setup.rc").write_text("\n".join(rc_lines) + "\n", encoding="utf-8")

    setup_name = f"SynapseContinuity-{args.version}-windows-x86_64-setup.exe"
    setup_path = out_dir / setup_name
    windres_bin = shutil.which("x86_64-w64-mingw32-windres") or shutil.which("llvm-windres")
    assert windres_bin, "Missing windres / llvm-windres"
    setup_res_o = setup_work / "continuity_setup.res.o"
    subprocess.run(
        [
            windres_bin,
            f"-I{args.mingw_sysroot / 'include'}",
            f"-I{REPO_ROOT / 'adapters/windows'}",
            str(setup_work / "continuity_setup.rc"),
            "-O",
            "coff",
            "-o",
            str(setup_res_o),
        ],
        env=env,
        check=True,
    )

    mingw_gcc = shutil.which("x86_64-w64-mingw32-gcc")
    if mingw_gcc:
        cc_cmd = [mingw_gcc, "-std=c17", "-O2", "-Wall", "-Wextra", "-Werror", "-municode", "-mwindows", "-static", "-static-libgcc"]
    else:
        cc_cmd = [
            "clang",
            "--target=x86_64-w64-mingw32",
            f"--sysroot={args.mingw_sysroot}",
            "-fuse-ld=lld",
            "-std=c17",
            "-O2",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-municode",
            "-Wl,--subsystem,windows",
            "-static",
        ]
    subprocess.run(
        [
            *cc_cmd,
            f"-I{setup_work}",
            f"-I{REPO_ROOT / 'src/cross_platform'}",
            str(REPO_ROOT / "src/cross_platform/sc_crypto.c"),
            str(REPO_ROOT / "adapters/windows/continuity_setup_win32.c"),
            str(setup_res_o),
            "-o",
            str(setup_path),
            "-ladvapi32",
            "-ldwmapi",
            "-lgdi32",
            "-lole32",
            "-lshell32",
            "-luser32",
            "-luuid",
            "-lbcrypt",
        ],
        env=env,
        check=True,
    )
    if strip_bin:
        subprocess.run([strip_bin, "--strip-unneeded", str(setup_path)], env=env, check=True)
    setup_dlls = audit_zero_external_dlls(setup_path, objdump_bin)

    summary = {
        "schema": "synapse.continuity.windows-build/v1",
        "version": args.version,
        "artifacts": [
            {
                "kind": "windows-portable-zip",
                "fileName": zip_name,
                "sizeBytes": zip_path.stat().st_size,
                "sha256": hashlib.sha256(zip_path.read_bytes()).hexdigest(),
            },
            {
                "kind": "windows-user-setup-exe",
                "fileName": setup_name,
                "sizeBytes": setup_path.stat().st_size,
                "sha256": hashlib.sha256(setup_path.read_bytes()).hexdigest(),
                "importedSystemDlls": setup_dlls,
            },
        ],
    }
    (out_dir / "windows-release-manifest.json").write_text(
        json.dumps(summary, indent=2) + "\n", encoding="utf-8"
    )
    print(json.dumps(summary, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
