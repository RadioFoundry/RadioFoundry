# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The search index and its check (site/rfoundrysite/search.py), on a small site. Needs site/requirements.txt
(tools/ci.sh runs it with the site build's Python). The searches themselves: search.test.mjs.

    python3 site/tests/search_test.py
"""
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
from rfoundrysite import repo, search  # noqa: E402

PAGE = ('<!doctype html><html lang="%s"><head><title>x</title></head><body><nav>Menu words</nav>'
	'<article><div %s><h1 id="top">%s</h1><p>%s</p><h2 id="more">More</h2><p>Second part.</p></div></article></body></html>')


class Index(unittest.TestCase):
	def setUp(self):
		tmp = tempfile.TemporaryDirectory()
		self.addCleanup(tmp.cleanup)
		self.out = tmp.name
		self.pages = {"docs/user/index.html": "The manual", "docs/user/a.html": "Keys & knobs", "zh/docs/user/a.html": "按键"}
		self.put("docs/user/index.html", "en", "The manual", "Start here.")
		self.put("docs/user/a.html", "en", "Keys &amp; knobs", "Press a key.")
		self.put("zh/docs/user/a.html", "zh", "按键", "请在电台上编辑扫描列表。")
		self.put("radios/x.html", "en", "A radio", "Not in the manual.", body="")

	def put(self, path, lang, title, text, body=search.attributes("user")):
		path = os.path.join(self.out, path)
		os.makedirs(os.path.dirname(path), exist_ok=True)
		with open(path, "w", encoding="utf-8") as f:
			f.write(PAGE % (lang, body, title, text))

	def refused(self, *texts):
		with self.assertRaises(repo.SourceError) as e:
			search.write(self.out, self.pages)
		for text in texts:
			self.assertIn(text, str(e.exception))

	def test_holds_the_marked_pages_only(self):
		search.write(self.out, self.pages)
		found = search.fragments(self.out)
		self.assertEqual(set(found), set(self.pages))
		self.assertNotIn("Menu words", found["docs/user/a.html"]["content"])
		self.assertEqual([a["id"] for a in found["docs/user/a.html"]["anchors"]], ["top", "more"])
		self.assertTrue(os.path.isfile(os.path.join(self.out, "pagefind", "pagefind.js")))
		self.assertEqual(glob.glob(os.path.join(self.out, "pagefind", "*ui*")), [])

	def test_no_page_marked(self):
		# Pagefind then indexes every page and still succeeds
		for path in self.pages:
			full = os.path.join(self.out, path)
			with open(full, encoding="utf-8") as f:
				text = f.read()
			with open(full, "w", encoding="utf-8") as f:
				f.write(text.replace(search.attributes("user"), ""))
		self.refused("in the index that should not be, such as radios/x.html")

	def test_page_missing(self):
		self.pages["docs/user/b.html"] = "Another"
		self.refused("docs/user/b.html is not in the index")

	def test_page_without_a_section(self):
		self.put("docs/user/a.html", "en", "Keys &amp; knobs", "Press a key.", body=search.BODY)
		self.refused("docs/user/a.html has no section in the index")

	def test_sections(self):
		self.assertEqual([re.search(r"section:(\w+)", search.attributes(s))[1] for s in ("user", "spec", "site", "dev", "ux", "general")],
			["user", "spec", "site", "dev", "dev", "dev"])

	def test_wrong_title(self):
		self.pages["docs/user/a.html"] = "Something else"
		self.refused("docs/user/a.html has the title 'Keys & knobs' in the index, not 'Something else'")

	def test_page_with_only_its_title(self):
		path = os.path.join(self.out, "docs/user/a.html")
		with open(path, encoding="utf-8") as f:
			text = f.read()
		with open(path, "w", encoding="utf-8") as f:
			f.write(text[:text.index("<p>")] + "</div></article></body></html>")
		self.refused("docs/user/a.html has no text in the index")

	def test_every_file_a_search_reads(self):
		for name in ("pagefind.js", "pagefind-worker.js", "wasm.unknown.pagefind", "*.zh_*.pf_meta", "index/zh_*", "filter/zh_*"):
			with self.subTest(name=name):
				search.write(self.out, self.pages)
				for path in glob.glob(os.path.join(self.out, "pagefind", name)):
					os.remove(path)
				self.assertEqual(len(search.check(self.out, self.pages)), 1)
				shutil.rmtree(os.path.join(self.out, "pagefind"))

	def test_every_language(self):
		search.write(self.out, self.pages)
		self.assertEqual(search.engine(self.out, {"en": 2, "zh": 1}), [])
		self.assertIn("'zh': 1}, not {'en': 3}", search.engine(self.out, {"en": 3})[0])

	def test_links_must_lead_somewhere(self):
		search.write(self.out, self.pages)
		path = os.path.join(self.out, "docs/user/a.html")
		with open(path, encoding="utf-8") as f:
			text = f.read()
		with open(path, "w", encoding="utf-8") as f:
			f.write(text.replace('id="more"', 'id="moved"'))
		self.assertEqual(search.check(self.out, self.pages), ["docs/user/a.html has no heading #more"])
		os.remove(path)
		self.assertIn("docs/user/a.html is in the index but not in the site", search.check(self.out, self.pages))

	def test_failed_run_stops_the_build(self):
		failed = subprocess.CompletedProcess([], 3, "", "no such thing")
		with mock.patch.object(search.subprocess, "run", return_value=failed):
			self.refused("pagefind exit 3", "no such thing")

	def test_unreadable_index_stops_the_build(self):
		search.write(self.out, self.pages)
		with open(glob.glob(os.path.join(self.out, "pagefind", "fragment", "*"))[0], "wb") as f:
			f.write(b"not an index")
		with self.assertRaises(repo.SourceError):
			search.fragments(self.out)


if __name__ == "__main__":
	unittest.main()
