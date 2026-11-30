# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""build.py --serve's parts (site/rfoundrysite/devserver.py, cache.py): what counts as a change, a failed build leaves
the served directory alone, and the cache is off unless asked for, then keyed on all its inputs.

    python3 site/tests/devserver_test.py
"""
import importlib.util
import os
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
from rfoundrysite import cache, devserver  # noqa: E402

# site/build.py itself: "site" is also Python's own module, so load the file by path
_spec = importlib.util.spec_from_file_location("site_build", os.path.join(os.path.dirname(__file__), "..", "build.py"))
site_build = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(site_build)

# a stand-in for build.py: writes <out>/page, then exits with the given code
FAKE = ("import os, sys; out = sys.argv[sys.argv.index('--out') + 1]; os.makedirs(out); "
	"open(os.path.join(out, 'page'), 'w').write(sys.argv[1]); sys.exit(int(sys.argv[2]))")


def put(path, text):
	os.makedirs(os.path.dirname(path), exist_ok=True)
	with open(path, "w") as f:
		f.write(text)


class Snapshot(unittest.TestCase):
	def test_sources_count_output_does_not(self):
		with tempfile.TemporaryDirectory() as root:
			out = os.path.join(root, "out")
			put(os.path.join(root, "docs", "a.md"), "a")
			before = devserver.snapshot([root], [out])
			for rel in ("out/index.html", "build/x", "docs/.a.md.swp", "docs/a.md~", "site/__pycache__/x.pyc"):
				put(os.path.join(root, rel), "x")
			self.assertEqual(devserver.snapshot([root], [out]), before)
			put(os.path.join(root, "docs", "a.md"), "changed")
			self.assertNotEqual(devserver.snapshot([root], [out]), before)


class Build(unittest.TestCase):
	def test_failure_keeps_the_last_build(self):
		with tempfile.TemporaryDirectory() as tmp:
			out = os.path.join(tmp, "site")
			run = lambda text, code: devserver.build([sys.executable, "-c", FAKE, text, str(code)], out, os.environ)
			page = lambda: open(os.path.join(out, "page")).read()
			self.assertTrue(run("one", 0))
			self.assertTrue(run("two", 0))
			self.assertEqual(page(), "two")
			self.assertFalse(run("broken", 1))
			self.assertEqual(page(), "two")
			self.assertEqual(os.listdir(tmp), ["site"])


class Memo(unittest.TestCase):
	def test_off_by_default(self):
		compute = mock.Mock(return_value=b"x")
		with mock.patch.dict(os.environ):
			os.environ.pop("RFOUNDRY_SITE_CACHE", None)
			cache.memo("k", ["a"], compute)
			cache.memo("k", ["a"], compute)
		self.assertEqual(compute.call_count, 2)

	def test_kept_per_inputs_and_not_on_failure(self):
		with tempfile.TemporaryDirectory() as d, mock.patch.dict(os.environ, RFOUNDRY_SITE_CACHE=d):
			self.assertEqual(cache.memo("k", ["a"], lambda: b"first"), b"first")
			self.assertEqual(cache.memo("k", ["a"], lambda: b"again"), b"first")
			self.assertEqual(cache.memo("k", ["b"], lambda: b"other"), b"other")
			# where one input ends and the next begins counts
			cache.memo("k", [b"ab", b"c"], lambda: b"1")
			self.assertEqual(cache.memo("k", [b"a", b"bc"], lambda: b"2"), b"2")
			with self.assertRaises(ValueError):
				cache.memo("k", ["c"], mock.Mock(side_effect=ValueError))
			self.assertEqual(cache.memo("k", ["c"], lambda: b"later"), b"later")


class ServeBuild(unittest.TestCase):
	def test_channel_options_reach_every_build(self):
		args = site_build.parser().parse_args(["--serve", "--strict", "--firmware", "fw", "--nightly", "a" * 40,
						       "--nightly-date", "2026-11-29T00:00:00Z", "--docs-release", "rel"])
		command, watch = site_build.serve_build(args)
		self.assertNotIn("--serve", command)
		for opt, val in (("--firmware", "fw"), ("--nightly", "a" * 40), ("--nightly-date", "2026-11-29T00:00:00Z"),
				 ("--docs-release", "rel")):
			self.assertEqual(command[command.index(opt) + 1], val)
		self.assertIn("--strict", command)
		self.assertEqual(watch, ["fw", os.path.join("rel", "docs")])

	def test_plain(self):
		command, watch = site_build.serve_build(site_build.parser().parse_args(["--serve"]))
		self.assertFalse({"--firmware", "--nightly", "--docs-release", "--strict"} & set(command))
		self.assertEqual(watch, [])


if __name__ == "__main__":
	unittest.main()
