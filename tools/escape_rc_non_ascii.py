#!/usr/bin/env python3
r"""Rewrite the non-ASCII characters of a .rc file as wide-char escapes.

windres (GNU binutils) converts the .rc bytes with the system ANSI code page and ignores
-c/--codepage for that conversion, so a non-ASCII version suffix in a UTF-8 .rc is stored as the
characters of the build machine's locale misreading the bytes ("杂鱼" became "鏉傞奔" on a GBK
machine). windres parses \xNNNN inside L"..." strings as single wide chars, so escaping every
non-ASCII character keeps the compiled resource identical on every machine.
"""

import re
import sys
from pathlib import Path

STRING_RE = re.compile(r'(L?)"((?:[^"\\\n]|\\.)*)"')


def escape_non_ascii_strings(text):
    def replace(match):
        body = match.group(2)
        escaped = re.sub(r'[^\x00-\x7f]', lambda char: '\\x%04x' % ord(char.group()), body)
        if escaped == body:
            return match.group()
        # L"..." makes windres read \xNNNN as one wide char; in plain strings it caps the digits.
        return 'L"' + escaped + '"'

    return STRING_RE.sub(replace, text)


def main():
    path = Path(sys.argv[1])
    escaped = escape_non_ascii_strings(path.read_bytes().decode('utf-8'))
    path.write_bytes(escaped.encode('utf-8'))


if __name__ == '__main__':
    main()
