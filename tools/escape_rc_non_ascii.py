#!/usr/bin/env python3
r"""Rewrite the non-ASCII characters of a .rc file's VERSIONINFO values as UTF-16 escapes.

windres (GNU binutils) converts the .rc bytes with the system ANSI code page and ignores
-c/--codepage for that conversion, so a non-ASCII version suffix in a UTF-8 .rc is stored as the
characters of the build machine's locale misreading the bytes ("杂鱼" became "鏉傞奔" on a GBK
machine). windres reads \xNNNN inside L"..." strings as one UTF-16 unit, so escaping every
non-ASCII character keeps the compiled resource identical on every machine.

Only the value of a VALUE statement is rewritten. A file name (ICON and the like) must stay a
plain string: windres does not accept an L-prefixed string where it expects a file name.
"""

import re
import sys
from pathlib import Path

# The value of a VERSIONINFO VALUE statement; the key before the comma stays a plain string.
VALUE_RE = re.compile(r'^(\s*VALUE\s+"[^"\n]*"\s*,\s*)"((?:[^"\\\n]|\\.)*)"', re.MULTILINE)


def utf16_escapes(char):
    codepoint = ord(char)
    if codepoint <= 0xFFFF:
        return '\\x%04x' % codepoint
    # Beyond the BMP a character is two UTF-16 units (a surrogate pair), and \x takes four digits each.
    codepoint -= 0x10000
    return '\\x%04x\\x%04x' % (0xD800 + (codepoint >> 10), 0xDC00 + (codepoint & 0x3FF))


def escape_non_ascii_strings(text):
    def replace(match):
        body = match.group(2)
        escaped = re.sub(r'[^\x00-\x7f]', lambda char: utf16_escapes(char.group()), body)
        if escaped == body:
            return match.group()
        # L"..." makes windres read \xNNNN as one UTF-16 unit; in plain strings it caps the digits.
        return match.group(1) + 'L"' + escaped + '"'

    return VALUE_RE.sub(replace, text)


def main():
    path = Path(sys.argv[1])
    escaped = escape_non_ascii_strings(path.read_bytes().decode('utf-8'))
    path.write_bytes(escaped.encode('utf-8'))


if __name__ == '__main__':
    main()
