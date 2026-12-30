#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Package a Self-Contained Universal Linux AppDir / AppImage bundling:
#   - synapse-continuity (portable C17 CLI & JSON host, x86-64-baseline)
#   - synapse-continuityd (portable C17 SYC4 encrypted peer daemon, x86-64-baseline)
#   - synapse-continuity-touch (Qt6 QML graphical surface with 64 locales & live theme)
#   - Self-contained Qt6 runtime libraries, Wayland/X11/offscreen plugins, and QML modules
set -euo pipefail

SRC_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT_DIR="${1:-/tmp/synapse-continuity-dist}"
VERSION="${2:-0.1.0-alpha.2}"
CMAKE_BUILD="${OUT_DIR}/build-linux-appimage"
APPDIR="${OUT_DIR}/SynapseContinuity.AppDir"

rm -rf "${APPDIR}"
mkdir -p "${OUT_DIR}" "${CMAKE_BUILD}"

cmake -S "${SRC_DIR}" -B "${CMAKE_BUILD}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_FLAGS="-march=x86-64 -mtune=generic" \
    -DCMAKE_CXX_FLAGS="-march=x86-64 -mtune=generic" \
    -DSYNAPSE_USE_OPENSSL=OFF \
    -DSYNAPSE_BUILD_QT_GUI=ON

cmake --build "${CMAKE_BUILD}" -j4
ctest --test-dir "${CMAKE_BUILD}" --output-on-failure

cmake --install "${CMAKE_BUILD}" --prefix "${APPDIR}/usr"

mkdir -p \
    "${APPDIR}/usr/lib" \
    "${APPDIR}/usr/plugins" \
    "${APPDIR}/usr/qml" \
    "${APPDIR}/usr/share/applications" \
    "${APPDIR}/usr/share/icons/hicolor/scalable/apps" \
    "${APPDIR}/usr/share/licenses/synapse-continuity"

# Bundle Qt6 platform plugins & QML modules so the AppImage runs on distros without Qt6 installed
QT_PLUGINS_ROOT="/usr/lib/qt6/plugins"
QT_QML_ROOT="/usr/lib/qt6/qml"
if [ -d "${QT_PLUGINS_ROOT}" ]; then
    for pgroup in platforms wayland-shell-integration wayland-decoration-client wayland-graphics-integration-client xcbglintegrations imageformats tls; do
        if [ -d "${QT_PLUGINS_ROOT}/${pgroup}" ]; then
            cp -a "${QT_PLUGINS_ROOT}/${pgroup}" "${APPDIR}/usr/plugins/"
        fi
    done
fi
if [ -d "${QT_QML_ROOT}" ]; then
    for qmod in QtCore QtQml QtQuick; do
        if [ -d "${QT_QML_ROOT}/${qmod}" ]; then
            cp -a "${QT_QML_ROOT}/${qmod}" "${APPDIR}/usr/qml/"
        fi
    done
fi

# Recursively bundle non-base shared libraries (preserving host glibc/GPU/Wayland/X11 ABI boundary)
python3 - "${APPDIR}" <<'PY'
import os, re, shutil, subprocess, sys
from pathlib import Path

appdir = Path(sys.argv[1])
libdir = appdir / "usr/lib"

HOST_ABI_EXCLUDE_PREFIXES = (
    "linux-vdso.so",
    "ld-linux",
    "libc.so",
    "libm.so",
    "libdl.so",
    "librt.so",
    "libpthread.so",
    "libresolv.so",
    "libgcc_s.so",
    "libstdc++.so",
    "libGL.so",
    "libGLX.so",
    "libOpenGL.so",
    "libGLdispatch.so",
    "libEGL.so",
    "libgbm.so",
    "libdrm.so",
    "libwayland-client.so",
    "libwayland-cursor.so",
    "libwayland-egl.so",
    "libX11.so",
    "libX11-xcb.so",
    "libXext.so",
    "libxcb.so",
    "libfontconfig.so",
    "libfreetype.so",
    "libharfbuzz.so",
    "libz.so",
    "libexpat.so",
    "libdbus-1.so",
    "libsystemd.so",
)

def should_exclude(soname: str) -> bool:
    return any(soname.startswith(p) for p in HOST_ABI_EXCLUDE_PREFIXES)

seeds = [appdir / "usr/bin/synapse-continuity-touch"]
seeds.extend((appdir / "usr/plugins").rglob("*.so"))
seeds.extend((appdir / "usr/qml").rglob("*.so"))

queue = [p for p in seeds if p.is_file()]
seen = set()

while queue:
    target = queue.pop()
    out = subprocess.run(["ldd", str(target)], capture_output=True, text=True, check=False).stdout
    for line in out.splitlines():
        m = re.search(r"^\s*([^\s]+)\s+=>\s+(/[^\s]+)\s+\(", line)
        if not m:
            continue
        soname, resolved = Path(m.group(1)).name, Path(m.group(2))
        if should_exclude(soname) or soname in seen or not resolved.is_file():
            continue
        seen.add(soname)
        dst = libdir / soname
        shutil.copy2(resolved.resolve(), dst)
        queue.append(dst)

print(f"Bundled {len(seen)} self-contained Qt6/runtime shared libraries into AppDir/usr/lib")
PY

cp "${SRC_DIR}/LICENSE" "${APPDIR}/usr/share/licenses/synapse-continuity/LICENSE"
cat > "${APPDIR}/usr/share/licenses/synapse-continuity/THIRD-PARTY-NOTICES.txt" <<'EOF'
Third-Party Notices — Synapse Continuity Universal Linux AppImage
=================================================================

1. First-Party Synapse Continuity Source (synapse-continuity, synapse-continuityd,
   synapse-continuity-touch, QML surfaces, 64-locale catalogs):
   Copyright (c) 2026 Synapse Project — MIT License (see LICENSE).

2. Bundled Qt 6 Runtime Libraries & Plugins (usr/lib/libQt6*, usr/plugins/*, usr/qml/*):
   Copyright (C) The Qt Company Ltd. — Dynamically linked under the GNU Lesser General
   Public License v3 (LGPL-3.0-only). Users may replace the dynamically linked Qt6 shared
   libraries inside the extracted AppDir (--appimage-extract).
EOF

cat > "${APPDIR}/synapse-continuity.desktop" <<'EOF'
[Desktop Entry]
Type=Application
Name=Synapse Continuity
Comment=Encrypted Cross-Platform Clipboard, File, Link, Media and Input Continuity
Exec=synapse-continuity-touch
Icon=synapse-continuity
Categories=Network;
Terminal=false
EOF
cp "${APPDIR}/synapse-continuity.desktop" "${APPDIR}/usr/share/applications/"

cat > "${APPDIR}/synapse-continuity.svg" <<'EOF'
<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64">
  <rect width="64" height="64" rx="14" fill="#1a1b26"/>
  <rect x="10" y="14" width="26" height="18" rx="3" fill="none" stroke="#7aa2f7" stroke-width="3.5"/>
  <line x1="8" y1="36" x2="38" y2="36" stroke="#7aa2f7" stroke-width="3.5" stroke-linecap="round"/>
  <rect x="34" y="24" width="20" height="26" rx="3" fill="#13141c" stroke="#a9b1d6" stroke-width="3.2"/>
  <circle cx="44" cy="37" r="3.6" fill="#9ece6a"/>
</svg>
EOF
cp "${APPDIR}/synapse-continuity.svg" "${APPDIR}/usr/share/icons/hicolor/scalable/apps/"

cat > "${APPDIR}/AppRun" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
export PATH="${HERE}/usr/bin:${PATH}"
export LD_LIBRARY_PATH="${HERE}/usr/lib${LD_LIBRARY_PATH:+:${LD_LIBRARY_PATH}}"
export QT_PLUGIN_PATH="${HERE}/usr/plugins"
export QML2_IMPORT_PATH="${HERE}/usr/qml"
export SYNAPSE_CONTINUITY_BIN="${HERE}/usr/bin/synapse-continuity"

if [[ "${1:-}" == "cli" ]]; then
    shift
    exec "${HERE}/usr/bin/synapse-continuity" "$@"
elif [[ "${1:-}" == "daemon" ]]; then
    shift
    exec "${HERE}/usr/bin/synapse-continuityd" "$@"
fi

exec "${HERE}/usr/bin/synapse-continuity-touch" --backend "${HERE}/usr/bin/synapse-continuity" "$@"
EOF
chmod 0755 "${APPDIR}/AppRun"

APPIMAGETOOL_BIN=""
if command -v appimagetool >/dev/null 2>&1; then
    APPIMAGETOOL_BIN="$(command -v appimagetool)"
elif [ -x "${HOME}/.local/bin/appimagetool" ]; then
    APPIMAGETOOL_BIN="${HOME}/.local/bin/appimagetool"
elif [ -x "/home/paperboy/.local/bin/appimagetool" ]; then
    APPIMAGETOOL_BIN="/home/paperboy/.local/bin/appimagetool"
fi

if [ -n "${APPIMAGETOOL_BIN}" ]; then
    APPIMAGE_OUT="${OUT_DIR}/SynapseContinuity-${VERSION}-x86_64.AppImage"
    RUNTIME_BIN="${APPIMAGE_RUNTIME_FILE:-}"
    if [ -z "${RUNTIME_BIN}" ]; then
        RT_OFFSET="$("${APPIMAGETOOL_BIN}" --appimage-offset 2>/dev/null || true)"
        if [ -n "${RT_OFFSET}" ] && [ "${RT_OFFSET}" -gt 0 ] 2>/dev/null; then
            RUNTIME_BIN="${OUT_DIR}/type2-runtime-x86_64"
            head -c "${RT_OFFSET}" "${APPIMAGETOOL_BIN}" > "${RUNTIME_BIN}"
            chmod 0755 "${RUNTIME_BIN}"
        fi
    fi
    rm -f "${APPIMAGE_OUT}"
    if [ -n "${RUNTIME_BIN}" ] && [ -f "${RUNTIME_BIN}" ]; then
        APPIMAGE_EXTRACT_AND_RUN=1 ARCH=x86_64 "${APPIMAGETOOL_BIN}" -n --runtime-file "${RUNTIME_BIN}" "${APPDIR}" "${APPIMAGE_OUT}"
    else
        APPIMAGE_EXTRACT_AND_RUN=1 ARCH=x86_64 "${APPIMAGETOOL_BIN}" -n "${APPDIR}" "${APPIMAGE_OUT}"
    fi
    chmod 0755 "${APPIMAGE_OUT}"
fi
