#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail

binary=${1:?binary path required}
fixture=${2:?fixture path required}
test_script=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)/media-inventory.py
exec dbus-run-session -- python3 -I -B "$test_script" "$binary" "$fixture"
