#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Validate stable GUI translation IDs, placeholders, and 64 pinned Synapse locales."""

from __future__ import annotations

import re
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

EXPECTED_LOCALES = (
    "ar", "as", "ast", "az", "az_AZ", "be", "bg", "bn", "ca",
    "ca@valencia", "cs_CZ", "da", "de", "el", "en_US", "en_GB", "eo",
    "es", "es_AR", "es_MX", "et", "eu", "fa", "fi_FI", "fr", "fur",
    "gl", "he", "hi", "hr", "hu", "ia", "id", "is", "it_IT", "ja",
    "ka", "ko", "lt", "ml", "mr", "nb", "nl", "oc", "pl", "pt_BR",
    "pt_PT", "ro", "ru", "si", "sk", "sl", "sq", "sr", "sr@latin",
    "sv", "tg", "th", "tr_TR", "uk", "uz", "vi", "zh_CN", "zh_TW",
)
COMPLETE_LOCALES = ("en_US", "it_IT")
PLACEHOLDER_RE = re.compile(r"%[1-9][0-9]*")
TR_ID_RE = re.compile(r'(?:qsTrId|qtTrId)\(\s*"(continuity\.[A-Za-z0-9._-]+)"\s*\)')


def load_catalog(path: Path, expected_lang: str) -> dict[str, tuple[str, str]]:
    root = ET.parse(path).getroot()
    if root.tag != "TS" or root.get("language") != expected_lang:
        raise SystemExit(f"{path.name}: invalid TS root or language attribute")
    entries: dict[str, tuple[str, str]] = {}
    for message in root.findall("./context/message"):
        mid = message.get("id")
        if not mid or not mid.startswith("continuity."):
            raise SystemExit(f"{path.name}: missing or invalid message id {mid!r}")
        if mid in entries:
            raise SystemExit(f"{path.name}: duplicate message id {mid!r}")
        source = message.findtext("source", "")
        tr_el = message.find("translation")
        if tr_el is None:
            raise SystemExit(f"{path.name}: missing <translation> for {mid}")
        if tr_el.get("type") in {"unfinished", "vanished", "obsolete"}:
            raise SystemExit(f"{path.name}: non-finished message {mid}")
        translated = "".join(tr_el.itertext())
        if not source or not translated:
            raise SystemExit(f"{path.name}: empty source/translation for {mid}")
        if sorted(PLACEHOLDER_RE.findall(source)) != sorted(PLACEHOLDER_RE.findall(translated)):
            raise SystemExit(f"{path.name}: placeholder mismatch for {mid}")
        entries[mid] = (source, translated)
    return entries


def main() -> int:
    root = Path(__file__).resolve().parent.parent
    locales_file = root / "gui" / "i18n" / "locales.txt"
    locales = tuple(
        line.strip()
        for line in locales_file.read_text(encoding="utf-8").splitlines()
        if line.strip()
    )
    if locales != EXPECTED_LOCALES or len(locales) != 64:
        raise SystemExit("locales.txt does not match the 64 pinned Synapse release locales")

    makefile_text = (root / "Makefile").read_text(encoding="utf-8")
    m = re.search(
        r"^GUI_LOCALES\s*:=\s*(.*?)^GUI_COMPLETE_LOCALES\s*:=",
        makefile_text,
        flags=re.MULTILINE | re.DOTALL,
    )
    if not m:
        raise SystemExit("Makefile missing GUI_LOCALES declaration")
    makefile_locales = tuple(m.group(1).replace("\\\n", " ").split())
    if makefile_locales != EXPECTED_LOCALES:
        raise SystemExit("Makefile GUI_LOCALES does not match pinned 64 locales")

    used_ids: set[str] = set()
    for path in sorted((root / "gui").glob("*.qml")) + sorted((root / "gui").glob("*.cpp")):
        text = path.read_text(encoding="utf-8")
        if "qsTr(" in text:
            raise SystemExit(f"{path.name}: raw qsTr() forbidden; use typed qsTrId()")
        used_ids.update(TR_ID_RE.findall(text))

    en_entries = load_catalog(root / "gui" / "i18n" / "synapse-continuity_en_US.ts", "en_US")
    it_entries = load_catalog(root / "gui" / "i18n" / "synapse-continuity_it_IT.ts", "it_IT")

    if set(en_entries) != used_ids:
        missing = sorted(used_ids - set(en_entries))
        unused = sorted(set(en_entries) - used_ids)
        raise SystemExit(f"en_US catalog ID mismatch: missing={missing} unused={unused}")

    if set(it_entries) != set(en_entries):
        missing = sorted(set(en_entries) - set(it_entries))
        extra = sorted(set(it_entries) - set(en_entries))
        raise SystemExit(f"it_IT catalog ID mismatch: missing={missing} extra={extra}")

    for mid, (en_src, _) in en_entries.items():
        it_src, _ = it_entries[mid]
        if it_src != en_src:
            raise SystemExit(f"it_IT source mismatch for {mid}: {it_src!r} != {en_src!r}")

    print(
        f"GUI i18n contract: PASS ({len(en_entries)} typed IDs, "
        f"{len(COMPLETE_LOCALES)} complete catalogs, {len(locales)} pinned locales)"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
