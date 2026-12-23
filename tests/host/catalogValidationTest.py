# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Run with python3 tests/host/catalogValidationTest.py. No site build needed."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

SITE = Path(__file__).resolve().parents[2] / "site"
sys.path.insert(0, str(SITE))
from rfoundrysite import i18n  # noqa: E402

EN = {"code": "en", "name": "English"}
ES = {"code": "es", "name": "Español"}


class CatalogValidationTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)

    def write(self, name, value):
        (self.root / (name + ".json")).write_text(json.dumps(value), encoding="utf-8")

    def test_cli(self):
        for languages, catalog, problem in (
            ([EN], [], "en.json: not an object"),
            ([EN], {"label": 7}, "en.json label: not a string"),
            (None, {}, "languages.json: languages must be an array"),
            ([EN], {"label": "Hello"}, None),
        ):
            with self.subTest(languages=languages, catalog=catalog):
                self.write("languages", {"default": "en", "languages": languages})
                self.write("en", catalog)
                result = subprocess.run([sys.executable, "-m", "rfoundrysite.i18n", str(self.root)],
                                        cwd=SITE, capture_output=True, text=True, timeout=10)
                self.assertEqual(result.stderr, "")
                self.assertEqual(result.returncode, int(problem is not None))
                errors = i18n.check(self.root)
                self.assertEqual(i18n.missing(self.root), [])
                if problem:
                    self.assertEqual(len(errors), 1)
                    self.assertIn(problem, errors[0])
                else:
                    self.assertEqual(errors, [])
                summary = "i18n: 1 problem(s)" if problem else "i18n: catalogs ok"
                self.assertEqual(result.stdout.splitlines(), errors + [summary])

    def test_invalid_source_does_not_hide_other_problems(self):
        self.write("languages", {"default": "en", "languages": [EN, ES]})
        self.write("en", {"bad": 7, "good": "{n}", "title": "Hello", "x.one": "one", "x.other": None})
        self.write("es", {"good": "sin número"})
        errors = i18n.check(self.root)
        self.assertEqual(len(errors), 3)
        self.assertIn("en.json bad: not a string", errors[0])
        self.assertIn("en.json x.other: not a string", errors[1])
        self.assertIn("es.json good: placeholders", errors[2])
        self.assertEqual(i18n.missing(self.root), ["site/i18n/es.json: 1 key(s) not translated: title"])

    def test_bad_json_is_reported_only_by_check(self):
        self.write("languages", {"default": "en", "languages": [EN, ES]})
        self.write("en", {"title": "Hello"})
        for text in ("{", '{"x":"a","x":"b"}'):
            with self.subTest(text=text):
                (self.root / "es.json").write_text(text, encoding="utf-8")
                errors = i18n.check(self.root)
                self.assertEqual(len(errors), 1)
                self.assertIn("es.json", errors[0])
                self.assertEqual(i18n.missing(self.root), [])


if __name__ == "__main__":
    unittest.main()
