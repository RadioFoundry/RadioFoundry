# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The search index of the site (docs/dev/website.md, Search): Pagefind reads the finished pages and writes
pagefind/ beside them, which static/js/search.js searches in the visitor's browser.

build.py puts attributes() on the element that holds a page's text. Pagefind leaves out every page and every part of a
page without it.
"""
import glob
import gzip
import html
import json
import os
import re
import subprocess

from . import repo

DIR = "pagefind"
BODY = "data-pagefind-body"
# what a search can be limited to (templates/partials/search_dialog.html); search.js puts "user" and "site" first
SECTIONS = ("user", "dev", "spec", "site")
# Pagefind's own search boxes, which the site doesn't use
UNUSED = ("pagefind-ui.*", "pagefind-modular-ui.*", "pagefind-component-ui.*", "pagefind-highlight.js")
MAGIC = b"pagefind_dcd"		# starts each decompressed file of the index


def attributes(section):
	"""The attributes of the element that holds a page's text. section: one of docs.py's, or "site" for a page outside
	docs/. The docs written for contributors, other than the specifications, are one section: "dev"."""
	return ' %s data-pagefind-filter="section:%s"' % (BODY, section if section in SECTIONS else "dev")


def write(out, pages):
	"""Index the site in out and check the result. pages: {path in the site: title} of every page that must be in it."""
	try:
		from pagefind_bin_extended import get_executable
	except ImportError:
		raise repo.SourceError("pagefind-bin-extended is missing (site/requirements.txt)")
	run = subprocess.run([str(get_executable()), "--site", out, "--output-subdir", DIR, "--keep-index-url",
			      "--exclude-selectors", "dialog", "--quiet"], capture_output=True, text=True, encoding="utf-8", errors="replace")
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


def engine(out, languages):
	"""What is missing of the files a search reads: languages is {language: pages it must have in the index}."""
	base = os.path.join(out, DIR)
	try:
		with open(os.path.join(base, "pagefind-entry.json"), encoding="utf-8") as f:
			entry = json.load(f)["languages"]
		counts = {code: lang["page_count"] for code, lang in entry.items()}
		needed = ["pagefind.js", "pagefind-worker.js"]
		for code, lang in entry.items():
			needed += ["pagefind.%s.pf_meta" % lang["hash"], "wasm.%s.pagefind" % (lang["wasm"] or "unknown"), "index/%s_*.pf_index" % code,
				   "filter/%s_*.pf_filter" % code]
	except (OSError, ValueError, KeyError, TypeError, AttributeError) as e:
		raise repo.SourceError("can't read the search index, pagefind-entry.json: %r" % e)
	problems = ["%s/%s is missing" % (DIR, n) for n in needed if not glob.glob(os.path.join(glob.escape(base), n))]
	if counts != languages:
		problems.append("the index has these pages per language: %s, not %s" % (counts, languages))
	return problems


def check(out, pages):
	"""What is wrong with the index: it must hold exactly these pages, each with its title and text, and every link a
	result can show must lead to a heading the page has."""
	found = fragments(out)
	problems = ["%s is not in the index" % p for p in sorted(set(pages) - set(found))]
	# without data-pagefind-body on any page, Pagefind indexes all of them
	extra = sorted(set(found) - set(pages))
	if extra:
		problems.append("%d page(s) in the index that should not be, such as %s" % (len(extra), extra[0]))
	languages = {}
	for path in sorted(set(pages) & set(found)):
		record = found[path]
		title = " ".join(pages[path].split())
		if not record["content"].strip().removeprefix(title).strip(" ."):
			problems.append("%s has no text in the index" % path)
		if record["meta"].get("title") != title:
			problems.append("%s has the title %r in the index, not %r" % (path, record["meta"].get("title"), title))
		if record["filters"].get("section", [None])[0] not in SECTIONS:
			problems.append("%s has no section in the index" % path)
		target = os.path.join(out, path)
		if not os.path.isfile(target):
			problems.append("%s is in the index but not in the site" % path)
			continue
		with open(target, encoding="utf-8") as f:
			text = f.read()
		lang = re.search(r'<html lang="([^"]*)"', text).group(1).lower()
		languages[lang] = languages.get(lang, 0) + 1
		ids = {html.unescape(i) for i in re.findall(r'\sid="([^"]*)"', text)}
		problems += ["%s has no heading #%s" % (path, a["id"]) for a in record["anchors"]
			     if re.fullmatch(r"h[1-6]", a["element"]) and a["id"] not in ids]
	return problems + engine(out, languages)
