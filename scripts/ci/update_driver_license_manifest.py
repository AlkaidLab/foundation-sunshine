#!/usr/bin/env python3
# Sync third-party license manifest and NOTICE with updated driver version pins.
# Called by .github/workflows/update-driver-versions.yml after the CMake pins are rewritten.

import json
import pathlib
import sys


def main() -> int:
    pins_path, manifest_path, notice_path = sys.argv[1:]
    with open(pins_path, encoding="utf-8", newline="") as handle:
        pins_text = handle.read()
    pins = []
    for line in pins_text.splitlines():
        name, _, value = line.partition("=")
        name = name.strip()
        value = value.strip()
        if not value:
            continue
        if name.endswith("_DRIVER_VERSION") or name == "NEFCON_VERSION":
            pins.append((name, value))
    if not pins:
        return 0
    manifest_file = pathlib.Path(manifest_path)
    notice_file = pathlib.Path(notice_path)
    with open(manifest_path, encoding="utf-8", newline="") as handle:
        manifest_text = handle.read()
    with open(notice_path, encoding="utf-8", newline="") as handle:
        notice_lines = handle.read().splitlines(keepends=True)
    manifest = json.loads(manifest_text)
    entries = {}
    for entry in manifest.get("components", []):
        for variable in entry.get("cmake_variables", {}):
            entries[variable] = entry
    notice_edits = set()
    for name, new_value in pins:
        entry = entries.get(name)
        if entry is None:
            continue
        old_value = entry["cmake_variables"].get(name, "")
        if old_value == new_value:
            continue
        entry["cmake_variables"][name] = new_value
        old_bare = old_value.lstrip("v")
        new_bare = new_value.lstrip("v")
        manifest_text = manifest_text.replace(old_value, new_value)
        manifest_text = manifest_text.replace(old_bare, new_bare)
        notice_edits.add((entry["name"], old_value, new_value))
        notice_edits.add((entry["name"], old_bare, new_bare))
    json.loads(manifest_text)
    manifest_file.write_text(manifest_text, encoding="utf-8", newline="")
    for entry_name, old, new in notice_edits:
        notice_lines = [
            line.replace(old, new) if entry_name in line else line
            for line in notice_lines
        ]
    notice_file.write_text("".join(notice_lines), encoding="utf-8", newline="")
    return 0


if __name__ == "__main__":
    sys.exit(main())
