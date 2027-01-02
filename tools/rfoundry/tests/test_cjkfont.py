#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The CJK tables must cover the catalogs and the reviewed channel-name list."""
import os
import re
import sys
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import cjkfont


def table_cps(path):
    with open(path, encoding="utf-8") as f:
        table = f.read()
    body = re.search(r"\w+_cp\[\]\s*=\s*\{(.*?)\};", table, re.S).group(1)
    return set(int(v, 16) for v in re.findall(r"0x([0-9A-Fa-f]{4})\b", body))


def wanted(chars):
    return set(ord(ch) for ch in chars if cjkfont.codepoint_ok(ord(ch)) and not ch.isspace())


class CjkFontTest(unittest.TestCase):
    def test_chars_file_ignores_comments(self):
        with tempfile.NamedTemporaryFile("w", encoding="utf-8", delete=False) as f:
            # REUSE-IgnoreStart: a header written into the test file, not this file's
            f.write("# SPDX-License-Identifier: MIT\n中文\n\n北京 天津\n")
            # REUSE-IgnoreEnd
            path = f.name
        try:
            self.assertEqual(cjkfont.chars_from_file(path), set("中文北京天津"))
        finally:
            os.unlink(path)

    def test_tables_cover_catalogs_and_names(self):
        catalog = wanted(cjkfont.chars_from_po(os.path.join(ROOT, "core/ui/lang/zh.po")))
        names = wanted(cjkfont.chars_from_file(os.path.join(ROOT, "tools/cjk_names_zh.txt")))
        have = table_cps(os.path.join(ROOT, "core/ui/cjk_font_data.c"))
        self.assertFalse(catalog - have, "missing glyphs: " + "".join(chr(cp) for cp in sorted(catalog - have)))
        # The names table holds what the catalog lacks, and only a build without the data flash face compiles it:
        # between the two, a board without a stored face still has every reviewed name character
        have |= table_cps(os.path.join(ROOT, "core/ui/cjk_font_names.c"))
        self.assertFalse(names - have, "missing name glyphs: " + "".join(chr(cp) for cp in sorted(names - have)))


if __name__ == "__main__":
    unittest.main()
