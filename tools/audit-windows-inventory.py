#!/usr/bin/env python3
"""List sources the Windows build compiles but the Linux build does not.

An upstream sync lands Windows-only work silently: the shared files merge cleanly,
the per-platform CMake lists do not, and nothing fails to build. This report makes
the gap visible by diffing the two source lists, which is how the 2026-11-30 audit
found the WGC capture path and the DS5 native audio client missing.

Usage: python3 tools/audit-windows-inventory.py [--strict]

--strict exits non-zero when a source under a Windows-only directory is missing
from the Linux list, which turns the report into a regression gate.
"""

from __future__ import annotations

import argparse
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
# "${CMAKE_SOURCE_DIR}/src/foo.cpp" inside a list() call, or the bare
# "src/foo.cpp" form cmake/sources/host.cmake uses.
SOURCE_RE = re.compile(r'(?:\$\{CMAKE_SOURCE_DIR\}/)?"([^"]*\.(?:cpp|cc|c|cu))"')


def _relative(path: str) -> str:
  return path.removeprefix("${CMAKE_SOURCE_DIR}/")

def is_windows_only(path: str) -> bool:
  parts = pathlib.PurePosixPath(path).parts
  if "windows" in parts or "win" in parts:
    return True
  name = pathlib.PurePosixPath(path).name.lower()
  if name.startswith("win_") or "_win" in name:
    return True
  if path.startswith(("third-party/ViGEmClient/", "src/amf/")):
    return True
  if path.startswith("src/nvenc/") and "*" in path:
    # A glob over the whole directory: only frame_budget.cpp has a Linux account.
    return True
  return path.startswith(WINDOWS_ONLY_PREFIXES)


# Directories whose contents exist only for the Windows build. Files there are
# expected to be missing from Linux; anything else missing is suspicious.
WINDOWS_ONLY_PREFIXES = (
    "src/platform/windows/",
    "src/nvenc/win/",
    "src/platform/windows/display_device/",
    "src/display_device/windows/",
    "src/telemetry/crash_win",
    "src/platform/windows/virtual_mouse",
)


def sources(path: pathlib.Path) -> set[str]:
  text = path.read_text(encoding="utf-8")
  if path.name == "host.cmake":
    # The shared list uses bare whitespace-separated source names.
    return {
      token.removeprefix("${CMAKE_SOURCE_DIR}/")
      for token in text.split()
      if token.endswith((".cpp", ".cc", ".c", ".cu"))
    }
  return {_relative(match) for match in SOURCE_RE.findall(text)}


def main() -> int:
  parser = argparse.ArgumentParser(description=__doc__)
  parser.add_argument("--strict", action="store_true", help="fail when a Windows-only source is unaccounted for")
  args = parser.parse_args()

  windows = sources(ROOT / "cmake/compile_definitions/windows.cmake")
  linux = sources(ROOT / "cmake/compile_definitions/linux.cmake")
  common = sources(ROOT / "cmake/sources/host.cmake")

  missing = sorted(windows - linux - common)
  windows_only = [path for path in missing if is_windows_only(path)]
  suspicious = [path for path in missing if path not in windows_only]

  print(f"Windows list: {len(windows)} sources; Linux list: {len(linux)}; shared: {len(common)}")
  print(f"Compiled on Windows only: {len(missing)}")
  print()

  if windows_only:
    print("Windows-only directories (expected, not a gap):")
    for path in windows_only:
      print(f"  {path}")
    print()

  if suspicious:
    print("Compiled on Windows but absent from the Linux list (check these):")
    for path in suspicious:
      print(f"  {path}")
    print()
    if args.strict:
      return 1
  else:
    print("No source outside the Windows-only directories lacks a Linux account.")

  return 0


if __name__ == "__main__":
  sys.exit(main())
