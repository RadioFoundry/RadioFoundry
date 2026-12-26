# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The release the site's flasher installs, the beta it offers (site/rfoundrysite/build.py release_and_beta) and the
footer's firmware line. Needs site/requirements.txt (tools/ci.sh runs it with the site build's Python).

    python3 site/tests/release_test.py
"""
import json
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

	def test_channels(self):
		self.assertEqual(build.load_channels(None), {})
		sha = "0123456789abcdef0123456789abcdef01234567"
		with tempfile.TemporaryDirectory() as out:
			path = os.path.join(out, "channels.json")
			for nightly, ok in (({"sha": sha, "date": "2026-12-20T12:00:00Z"}, True), (None, True), ({"sha": "short"}, False)):
				with open(path, "w") as f:
					json.dump({"beta": "v26.12b1", "nightly": nightly, "cut": 5}, f)
				if not ok:
					self.assertRaises(repo.SourceError, build.load_channels, path)
					continue
				site = build.Site(out, "https://github.com/o/r", "main", log=lambda *a: None, channels=build.load_channels(path))
				self.assertEqual((site.beta, site.nightly, site.cut), ("v26.12b1", nightly, 5))
				site.releases = [({"board": "b", "version": "v26.11", "git_time": 9, "image": {"file": "i.bin", "size": 1, "sha256": "x"}}, "i.bin")]
				self.assertEqual([(r["git_time"], r["cut"]) for r in site.release_list()], [(9, 5)])

	def test_nightly_the_release_has_is_dropped(self):
		nightly = {"sha": "0" * 40, "date": "2026-12-20T12:00:00Z"}	# 1797768000
		self.assertEqual(build.newer_nightly(nightly, None), nightly)
		self.assertEqual(build.newer_nightly(nightly, 1797768000 - 1), nightly)
		self.assertIsNone(build.newer_nightly(nightly, 1797768000))
		self.assertIsNone(build.newer_nightly(None, 5))

	def test_footer_line(self):
		with tempfile.TemporaryDirectory() as out:
			site = build.Site(out, "https://github.com/o/r", "main", log=lambda *a: None)
			site.release = ""
			self.assertEqual(site.firmware_line("en"), '<a href="https://github.com/o/r/commits/main">Changelog</a>')
			site.release = "v26.11"
			self.assertEqual(site.firmware_line("en"), '<a href="https://github.com/o/r/releases/tag/v26.11">Firmware v26.11</a>'
					 ' · <a href="https://github.com/o/r/releases">Changelog</a>')


if __name__ == "__main__":
	unittest.main()
