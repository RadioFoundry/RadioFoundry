# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The release the site's flasher installs, the beta it offers (site/rfoundrysite/build.py release_and_beta) and the
footer's firmware line. Needs site/requirements.txt (tools/ci.sh runs it with the site build's Python).

    python3 site/tests/release_test.py
"""
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
from rfoundrysite import build, repo  # noqa: E402


class Release(unittest.TestCase):
	def test_newest_release_and_newer_beta(self):
		self.assertEqual(build.release_and_beta(["v26.11", "v26.11"], "v26.12b1"), ("v26.11", "v26.12b1"))

	def test_beta_older_than_release_is_dropped(self):
		self.assertEqual(build.release_and_beta(["v26.12"], "v26.12b2"), ("v26.12", ""))
		self.assertEqual(build.release_and_beta(["v27.1"], "v26.12b1"), ("v27.1", ""))

	def test_no_release(self):
		self.assertEqual(build.release_and_beta([], ""), ("", ""))
		self.assertEqual(build.release_and_beta([], "v26.12b1"), ("", "v26.12b1"))

	def test_bad_beta_refused(self):
		with self.assertRaises(repo.SourceError):
			build.release_and_beta(["v26.11"], "v1.0.0")

	def test_footer_line(self):
		with tempfile.TemporaryDirectory() as out:
			site = build.Site(out, "https://github.com/o/r", "main", log=lambda *a: None)
			site.release = ""
			self.assertEqual(site.firmware_line("en"), '<a href="https://github.com/o/r/commits/main">Changelog</a>')
			site.release = "v26.11"
			self.assertEqual(site.firmware_line("en"), '<a href="https://github.com/o/r/releases/tag/v26.11">Firmware v26.11</a>'
					 ' · <a href="https://github.com/o/r/releases">Changelog</a>')


class MicFiles(unittest.TestCase):
	def test_newest_whole_beta(self):
		"""The BT01 mic's files: the highest beta with all three; Alpha builds and a part of a set don't count."""
		with tempfile.TemporaryDirectory() as d:
			self.assertIsNone(repo.bt01_files(d))
			for name in ("alpha89.spi", "alpha89.CDI", "alpha89.CDD", "beta9.spi", "beta9.CDI", "beta9.CDD",
				     "beta10.spi", "beta10.CDI", "beta10.CDD", "beta11.spi", "beta11.CDD"):
				with open(os.path.join(d, "BT01_RF_" + name), "wb") as f:
					f.write(name.encode())
			mic = repo.bt01_files(d)
			self.assertEqual(mic["build"], "Beta 10")
			self.assertEqual([f["name"] for f in mic["files"]], ["BT01_RF_beta10" + e for e in (".spi", ".CDI", ".CDD")])
			self.assertEqual(mic["files"][0]["size"], len("beta10.spi"))


if __name__ == "__main__":
	unittest.main()
