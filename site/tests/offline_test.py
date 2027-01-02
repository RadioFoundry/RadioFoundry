# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The Codeplug Editor's offline copy (site/rfoundrysite/offline.py): the list holds every file the editor loads, the
cache's name changes with any of them, and the worker and the manifest carry what the build gave them. A module the
list misses breaks the editor only with no network, where nobody looks, so the list is checked here against the
editor's real scripts.

    python3 site/tests/offline_test.py
"""
import json
import os
import posixpath
import shutil
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
from rfoundrysite import offline, repo  # noqa: E402

STAMP = "abc123"


def put(out, rel, text):
	p = os.path.join(out, rel)
	os.makedirs(os.path.dirname(p), exist_ok=True)
	with open(p, "w", encoding="utf-8") as f:
		f.write(text)


class Small(unittest.TestCase):
	"""A site of a few files, as the build leaves them: imports stamped, a page per language."""

	def setUp(self):
		self.tmp = tempfile.TemporaryDirectory()
		self.out = self.tmp.name
		page = ('<link rel="alternate" href="https://example.org/codeplug/"><link rel="manifest" href="manifest.webmanifest">'
			'<link rel="stylesheet" href="%(root)sstatic/css/site.css?v=abc123"><a href="%(root)sdocs/index.html">docs</a>'
			'<a href="#main">skip</a><a href="/elsewhere">out</a><img src="%(root)sstatic/img/icon.svg?v=abc123">'
			'<script type="module" src="%(root)sstatic/js/editor/app.js?v=abc123"></script>')
		put(self.out, "codeplug/index.html", page % {"root": "../"})
		put(self.out, "es/codeplug/index.html", page % {"root": "../../"})
		put(self.out, "static/css/site.css", "body{}")
		put(self.out, "static/img/icon.svg", "<svg/>")
		put(self.out, "static/js/editor/app.js", 'import { a } from "./a.js?v=abc123";\nimport "../b.js?v=abc123";\n'
		    'const r = await fetch(`${ROOT}data/radios.json`);\nexport { c } from "../c.js?v=abc123";\n')
		put(self.out, "static/js/editor/a.js", 'const late = await import("./late.js");\n')
		put(self.out, "static/js/editor/late.js", "")
		put(self.out, "static/js/b.js", 'import {\n\tx,\n} from "./editor/a.js?v=abc123";\n')
		put(self.out, "static/js/c.js", "")
		put(self.out, "static/js/unused.js", "")
		put(self.out, "data/radios.json", "{}")
		self.pages = ["codeplug/index.html", "es/codeplug/index.html"]
		self.urls = offline.assets(self.out, self.pages)

	def tearDown(self):
		self.tmp.cleanup()

	def test_list(self):
		self.assertEqual(self.urls, [
			"codeplug/", "data/radios.json", "es/codeplug/", "static/css/site.css?v=abc123", "static/img/icon.svg?v=abc123",
			"static/js/b.js?v=abc123", "static/js/c.js?v=abc123", "static/js/editor/a.js?v=abc123",
			"static/js/editor/app.js?v=abc123", "static/js/editor/late.js"])
		self.assertEqual(offline.missing(self.out, self.urls), [])

	def test_a_file_the_build_did_not_write_is_reported(self):
		os.remove(os.path.join(self.out, "static/js/c.js"))
		self.assertEqual(offline.missing(self.out, self.urls), ["static/js/c.js?v=abc123"])

	def test_version_follows_every_listed_file(self):
		first = offline.version(self.out, self.urls)
		self.assertEqual(offline.version(self.out, self.urls), first)
		for rel in ("codeplug/index.html", "data/radios.json", "static/js/c.js"):
			put(self.out, rel, "changed " + rel)
			again = offline.version(self.out, self.urls)
			self.assertNotEqual(again, first, rel)
			first = again
		# not one of the editor's files
		put(self.out, "static/js/unused.js", "changed")
		self.assertEqual(offline.version(self.out, self.urls), first)
		# one more file is another cache too
		self.assertNotEqual(offline.version(self.out, self.urls + ["static/js/unused.js"]), first)

	def test_worker_carries_the_list(self):
		text = offline.worker("// the worker\n", self.out, self.urls, STAMP)
		head, _, rest = text.partition(";\n")
		self.assertEqual(rest, "// the worker\n")
		build = json.loads(head[len("const BUILD = "):])
		self.assertEqual(build["version"], offline.version(self.out, self.urls))
		# only a URL with the build's stamp names one content: the pages, the data and a late import are asked for
		self.assertEqual(build["fresh"], ["codeplug/", "data/radios.json", "es/codeplug/", "static/js/editor/late.js"])
		self.assertEqual(sorted(build["fixed"] + build["fresh"]), self.urls)
		self.assertTrue(all(u.endswith("?v=" + STAMP) for u in build["fixed"]))

	def test_manifest(self):
		m = offline.manifest("Editor · RadioFoundry", "Editor", "Edits.", "es", "ltr", "../../", STAMP, {"background": "#ffffff", "theme": "#000000"})
		self.assertEqual((m["start_url"], m["scope"], m["display"], m["lang"]), ("./", "./", "standalone", "es"))
		self.assertEqual([i["sizes"] for i in m["icons"]], ["192x192", "512x512", "any"])
		for icon in m["icons"]:
			# beside es/codeplug/: the icons are the site's, two directories up
			self.assertEqual(posixpath.normpath(posixpath.join("es/codeplug", icon["src"].partition("?")[0])).split("/")[:2], ["static", "img"])


class Editor(unittest.TestCase):
	"""The editor's real scripts: the list is closed over their imports."""

	@classmethod
	def setUpClass(cls):
		cls.tmp = tempfile.TemporaryDirectory()
		cls.out = cls.tmp.name
		shutil.copytree(repo.path("site", "static"), os.path.join(cls.out, "static"))
		put(cls.out, "codeplug/index.html", '<script type="module" src="../static/js/editor/app.js"></script>')
		cls.urls = offline.assets(cls.out, ["codeplug/index.html"])

	@classmethod
	def tearDownClass(cls):
		cls.tmp.cleanup()

	def test_every_import_is_listed(self):
		# read here line by line, not with the list's own pattern: any quoted relative .js path on a line that imports
		scripts = [u for u in self.urls if u.endswith(".js")]
		self.assertGreater(len(scripts), 30)
		for url in scripts:
			with open(os.path.join(self.out, url), encoding="utf-8") as f:
				for n, line in enumerate(f, 1):
					code = line.split("//")[0]
					if "import" not in code and "from" not in code:
						continue
					for part in code.split('"')[1::2]:
						if part.startswith(("./", "../")) and part.endswith(".js"):
							want = posixpath.normpath(posixpath.join(posixpath.dirname(url), part))
							self.assertIn(want, self.urls, "%s:%d imports %s" % (url, n, part))

	def test_what_the_editor_needs(self):
		for url in ("codeplug/", "static/js/editor/app.js", "static/js/offline.js", "static/js/i18n.js", "static/js/codeplug/model.js",
			    "static/js/codeplug/sources/regions.js", "static/js/flasher/link.js", "data/radios.json", "data/releases.json", "data/site.json"):
			self.assertIn(url, self.urls)
		# every listed script is one of the site's
		self.assertEqual([u for u in offline.missing(self.out, self.urls) if not u.startswith("data/")], [])

	def test_the_flasher_is_not_kept(self):
		self.assertNotIn("static/js/flasher/app.js", self.urls)


if __name__ == "__main__":
	unittest.main()
