# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The search index of the docs pages (docs/dev/website.md, Search): Pagefind reads the finished pages and writes
pagefind/ beside them, which static/js/search.js searches in the visitor's browser.

A page is in the index when its section is in SECTIONS: its body then has data-pagefind-body, and Pagefind leaves out
every page and every part of a page without it.
"""
import glob
import gzip
import html
import json
import os
import re
import subprocess

from . import repo

# the docs sections (docs.py SECTIONS) the search covers
SECTIONS = ("user",)

DIR = "pagefind"
BODY = "data-pagefind-body"
# Pagefind's own search boxes, which the site doesn't use
UNUSED = ("pagefind-ui.*", "pagefind-modular-ui.*", "pagefind-component-ui.*", "pagefind-highlight.js")
MAGIC = b"pagefind_dcd"		# starts each decompressed file of the index


def write(out, pages):
	"""Index the site in out and check the result. pages: {path in the site: title} of every page that must be in it."""
	try:
		from pagefind_bin_extended import get_executable
	except ImportError:
		raise repo.SourceError("pagefind-bin-extended is missing (site/requirements.txt)")
	run = subprocess.run([str(get_executable()), "--site", out, "--output-subdir", DIR, "--keep-index-url", "--quiet"],
			     capture_output=True, text=True, encoding="utf-8", errors="replace")
	if run.returncode:
		raise repo.SourceError("the search index failed (pagefind exit %d):\n%s" % (run.returncode, (run.stdout + run.stderr).strip()))
	for name in UNUSED:
		for path in glob.glob(os.path.join(glob.escape(os.path.join(out, DIR)), name)):
			os.remove(path)
	problems = check(out, pages)
	if problems:
		raise repo.SourceError("the search index has problems:\n" + "\n".join(problems))


def fragments(out):
	"""What the index holds of each page: {path in the site: Pagefind's record (content, meta, anchors)}."""
	found = {}
	for path in glob.glob(os.path.join(glob.escape(os.path.join(out, DIR)), "fragment", "*.pf_fragment")):
		try:
			with gzip.open(path) as f:
				data = f.read()
			if not data.startswith(MAGIC):
				raise ValueError("unknown format")
			record = json.loads(data[len(MAGIC):])
			found[record["url"].lstrip("/")] = record
		except (OSError, EOFError, ValueError, KeyError) as e:
			raise repo.SourceError("can't read the search index, %s: %s" % (os.path.basename(path), e))
	return found


def check(out, pages):
	"""What is wrong with the index: it must hold exactly these pages, each with its title and text, and every link a
	result can show must lead to a heading the page has."""
	found = fragments(out)
	problems = ["%s is not in the index" % p for p in sorted(set(pages) - set(found))]
	# without data-pagefind-body on any page, Pagefind indexes all of them
	extra = sorted(set(found) - set(pages))
	if extra:
		problems.append("%d page(s) in the index that should not be, such as %s" % (len(extra), extra[0]))
	for path in sorted(set(pages) & set(found)):
		record = found[path]
		if not record["content"].strip():
			problems.append("%s has no text in the index" % path)
		if record["meta"].get("title") != " ".join(pages[path].split()):
			problems.append("%s has the title %r in the index, not %r" % (path, record["meta"].get("title"), pages[path]))
		target = os.path.join(out, path)
		if not os.path.isfile(target):
			problems.append("%s is in the index but not in the site" % path)
			continue
		with open(target, encoding="utf-8") as f:
			ids = {html.unescape(i) for i in re.findall(r'\sid="([^"]*)"', f.read())}
		problems += ["%s has no heading #%s" % (path, a["id"]) for a in record["anchors"] if a["id"] not in ids]
	return problems
