#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Validate Synapse Continuity graphical plugin manifest against strict v1 contract."""

from __future__ import annotations

import copy
import json
from pathlib import Path
import re
import sys

REPO = Path(__file__).resolve().parent.parent
MANIFEST_PATH = REPO / "gui" / "plugin.json"

FORBIDDEN_EXEC_RE = re.compile(
    r"(?:^|\s)(?:sh|bash|zsh|/bin/|sudo|pkexec|xdg-open|nm-connection-editor)\b"
)
ALLOWED_SURFACES = {"shell-panel", "settings-section", "window", "widget"}
ALLOWED_TOP_KEYS = {
    "schema",
    "id",
    "version",
    "hostApi",
    "dependencies",
    "surfaces",
    "entryPoints",
    "labels",
    "accessibility",
    "statePolicy",
}


def check_no_shell(node, path: str = "$") -> None:
    if isinstance(node, str):
        if (
            FORBIDDEN_EXEC_RE.search(node)
            or ";" in node
            or "&&" in node
            or "$(" in node
            or "`" in node
        ):
            raise AssertionError(f"forbidden executable/shell string at {path}: {node!r}")
    elif isinstance(node, list):
        for idx, item in enumerate(node):
            check_no_shell(item, f"{path}[{idx}]")
    elif isinstance(node, dict):
        for k, v in node.items():
            check_no_shell(v, f"{path}.{k}")


def validate_manifest_dict(data: dict, check_qml_files: bool = True) -> None:
    if not isinstance(data, dict):
        raise AssertionError("manifest must be a JSON object")
    if set(data.keys()) != ALLOWED_TOP_KEYS:
        extra = set(data.keys()) - ALLOWED_TOP_KEYS
        missing = ALLOWED_TOP_KEYS - set(data.keys())
        raise AssertionError(f"top-level key mismatch: extra={extra} missing={missing}")

    if data["schema"] != "synapse.graphical-plugin-manifest/v1":
        raise AssertionError(f"unexpected schema: {data['schema']!r}")
    if not re.fullmatch(r"org\.synapse\.[a-z0-9]+(?:[.-][a-z0-9]+)*", data["id"]) or len(data["id"]) > 96:
        raise AssertionError(f"invalid plugin id: {data['id']!r}")
    if not re.fullmatch(
        r"(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(?:-[0-9A-Za-z.-]+)?",
        data["version"],
    ):
        raise AssertionError(f"invalid semver: {data['version']!r}")

    host_api = data["hostApi"]
    if (
        not isinstance(host_api, dict)
        or set(host_api.keys()) != {"id", "minimumVersion", "maximumVersion"}
        or host_api["id"] != "synapse.shell.graphical-plugin"
        or not isinstance(host_api["minimumVersion"], int)
        or isinstance(host_api["minimumVersion"], bool)
        or not isinstance(host_api["maximumVersion"], int)
        or isinstance(host_api["maximumVersion"], bool)
        or not (1 <= host_api["minimumVersion"] <= host_api["maximumVersion"] <= 16)
    ):
        raise AssertionError("invalid hostApi block")

    deps = data["dependencies"]
    if not isinstance(deps, list) or not (1 <= len(deps) <= 16):
        raise AssertionError("invalid dependencies array")
    seen_deps = set()
    for dep in deps:
        if not isinstance(dep, dict) or set(dep.keys()) != {"id", "api", "required"}:
            raise AssertionError("invalid dependency entry")
        if not re.fullmatch(r"[a-z][a-z0-9.-]{2,95}", dep["id"]):
            raise AssertionError(f"invalid dependency id: {dep['id']!r}")
        if not re.fullmatch(r"[a-z][a-z0-9.-]*/v[1-9][0-9]*", dep["api"]):
            raise AssertionError(f"invalid dependency api: {dep['api']!r}")
        if not isinstance(dep["required"], bool):
            raise AssertionError("dependency required must be bool")
        key = (dep["id"], dep["api"], dep["required"])
        if key in seen_deps:
            raise AssertionError("duplicate dependency")
        seen_deps.add(key)

    surfaces = data["surfaces"]
    if (
        not isinstance(surfaces, list)
        or not (1 <= len(surfaces) <= 8)
        or len(set(surfaces)) != len(surfaces)
        or any(s not in ALLOWED_SURFACES for s in surfaces)
    ):
        raise AssertionError("invalid surfaces list")

    eps = data["entryPoints"]
    if not isinstance(eps, list) or not (1 <= len(eps) <= 8):
        raise AssertionError("invalid entryPoints list")
    seen_eps = set()
    for ep in eps:
        if not isinstance(ep, dict) or set(ep.keys()) != {"surface", "component"}:
            raise AssertionError("invalid entryPoint object")
        if ep["surface"] not in surfaces:
            raise AssertionError(f"entryPoint surface {ep['surface']!r} not declared in surfaces")
        if not re.fullmatch(r"[A-Z][A-Za-z0-9]*", ep["component"]) or len(ep["component"]) > 64:
            raise AssertionError(f"invalid component identifier: {ep['component']!r}")
        pair = (ep["surface"], ep["component"])
        if pair in seen_eps:
            raise AssertionError("duplicate entryPoint")
        seen_eps.add(pair)
        if check_qml_files and not (REPO / "gui" / f"{ep['component']}.qml").is_file():
            raise AssertionError(f"missing QML component file: gui/{ep['component']}.qml")

    labels = data["labels"]
    if not isinstance(labels, dict) or "title" not in labels or not set(labels.keys()) <= {"title", "description"}:
        raise AssertionError("invalid labels block")
    for lv in labels.values():
        if not isinstance(lv, str) or not re.fullmatch(r"[a-z][A-Za-z0-9_]*", lv) or len(lv) > 64:
            raise AssertionError(f"invalid label translation ID: {lv!r}")

    acc = data["accessibility"]
    if (
        not isinstance(acc, dict)
        or set(acc.keys()) != {"keyboardNavigation", "screenReaderNames", "rightToLeftLayout", "focusPolicy"}
        or acc["keyboardNavigation"] is not True
        or acc["screenReaderNames"] is not True
        or acc["rightToLeftLayout"] is not True
        or acc["focusPolicy"] not in {"host-managed", "non-activating"}
    ):
        raise AssertionError("invalid accessibility block")

    sp = data["statePolicy"]
    if (
        not isinstance(sp, dict)
        or set(sp.keys()) != {"hidden", "reload", "backendOwner"}
        or sp["hidden"] not in {"retain", "suspend-rendering"}
        or sp["reload"] not in {"defer-while-interaction-owner", "preserve-session-state"}
        or not re.fullmatch(r"[a-z][a-z0-9.-]{2,95}", sp["backendOwner"])
    ):
        raise AssertionError("invalid statePolicy block")

    check_no_shell(data)


def run_negative_rejections(valid: dict) -> None:
    # 1. Unknown top-level executable field must be rejected
    bad_exec = copy.deepcopy(valid)
    bad_exec["exec"] = "/usr/bin/synapse-continuity"
    try:
        validate_manifest_dict(bad_exec, check_qml_files=False)
    except AssertionError:
        pass
    else:
        raise SystemExit("negative check failed: accepted unknown exec field")

    # 2. Shell injection inside label or component must be rejected
    bad_shell = copy.deepcopy(valid)
    bad_shell["labels"]["title"] = "sh -c id"
    try:
        validate_manifest_dict(bad_shell, check_qml_files=False)
    except AssertionError:
        pass
    else:
        raise SystemExit("negative check failed: accepted shell-like label")

    # 3. Unsupported hostApi range must be rejected
    bad_api = copy.deepcopy(valid)
    bad_api["hostApi"]["minimumVersion"] = 2
    bad_api["hostApi"]["maximumVersion"] = 1
    try:
        validate_manifest_dict(bad_api, check_qml_files=False)
    except AssertionError:
        pass
    else:
        raise SystemExit("negative check failed: accepted inverted hostApi range")

    # 4. Undeclared entryPoint surface must be rejected
    bad_ep = copy.deepcopy(valid)
    bad_ep["entryPoints"].append({"surface": "widget", "component": "ContinuityPopupContent"})
    try:
        validate_manifest_dict(bad_ep, check_qml_files=False)
    except AssertionError:
        pass
    else:
        raise SystemExit("negative check failed: accepted undeclared entryPoint surface")


def main() -> int:
    manifest = json.loads(MANIFEST_PATH.read_text(encoding="utf-8"))
    validate_manifest_dict(manifest, check_qml_files=True)
    run_negative_rejections(manifest)
    print(
        f"graphical-plugin-manifest-v1: PASS id={manifest['id']} "
        f"surfaces={','.join(manifest['surfaces'])} negative-cases=4"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
