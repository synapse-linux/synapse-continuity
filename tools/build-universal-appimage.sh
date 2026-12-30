#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Package a Universal Linux AppDir / AppImage bundling:
#   - synapse-continuity (portable C17 CLI & JSON host)
#   - synapse-continuityd (portable C17 SYC4 encrypted peer daemon)
#   - synapse-continuity-touch (Qt6 QML graphical surface with 64 locales & live theme)
set -euo pipefail

SRC_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT_DIR="${1:-/tmp/synapse-continuity-dist}"
CMAKE_BUILD="${OUT_DIR}/build-linux-universal"
APPDIR="${OUT_DIR}/SynapseContinuity.AppDir"

rm -rf "${APPDIR}"
mkdir -p "${OUT_DIR}" "${CMAKE_BUILD}"

cmake -S "${SRC_DIR}" -B "${CMAKE_BUILD}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DSYNAPSE_USE_OPENSSL=OFF \
    -DSYNAPSE_BUILD_QT_GUI=ON

cmake --build "${CMAKE_BUILD}" -j4
ctest --test-dir "${CMAKE_BUILD}" --output-on-failure

cmake --install "${CMAKE_BUILD}" --prefix "${APPDIR}/usr"

mkdir -p "${APPDIR}/usr/share/applications" "${APPDIR}/usr/share/icons/hicolor/scalable/apps"

cat > "${APPDIR}/synapse-continuity.desktop" <<'EOF'
[Desktop Entry]
Type=Application
Name=Synapse Continuity
Comment=Encrypted Cross-Platform Clipboard, File, Link, Media and Input Continuity
Exec=synapse-continuity-touch
Icon=synapse-continuity
Categories=Utility;Network;
Terminal=false
EOF
cp "${APPDIR}/synapse-continuity.desktop" "${APPDIR}/usr/share/applications/"

cat > "${APPDIR}/synapse-continuity.svg" <<'EOF'
<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64">
  <rect width="64" height="64" rx="14" fill="#1a1b26"/>
  <rect x="10" y="14" width="26" height="18" rx="3" fill="none" stroke="#7aa2f7" stroke-width="3.5"/>
  <line x1="8" y1="36" x2="38" y2="36" stroke="#7aa2f7" stroke-width="3.5" stroke-linecap="round"/>
  <rect x="34" y="24" width="20" height="26" rx="3" fill="#13141c" stroke="#a9b1d6" stroke-width="3.2"/>
</svg>
EOF
cp "${APPDIR}/synapse-continuity.svg" "${APPDIR}/usr/share/icons/hicolor/scalable/apps/"

cat > "${APPDIR}/AppRun" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
export PATH="${HERE}/usr/bin:${PATH}"
export SYNAPSE_CONTINUITY_BIN="${HERE}/usr/bin/synapse-continuity"
exec "${HERE}/usr/bin/synapse-continuity-touch" --backend "${HERE}/usr/bin/synapse-continuity" "$@"
EOF
chmod 0755 "${APPDIR}/AppRun"

if command -v appimagetool >/dev/null 2>&1 || [ -x "${HOME}/.local/bin/appimagetool" ]; then
    APPIMAGETOOL_BIN="$(command -v appimagetool || echo "${HOME}/.local/bin/appimagetool")"
    APPIMAGE_EXTRACT_AND_RUN=1 ARCH=x86_64 "${APPIMAGETOOL_BIN}" -n "${APPDIR}" \
        "${OUT_DIR}/SynapseContinuity-0.1.0-alpha.2-x86_64.AppImage"
fi
