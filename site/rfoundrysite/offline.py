# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The Codeplug Editor's offline copy (docs/dev/website.md, Offline editor): the list of what the editor's pages load,
the version that names their cache, the service worker that keeps them and the web app manifest that lets a browser
install the editor.

The list is read from the built site, never written by hand: what a page's markup names under static/, every module
those scripts import, and the data files the modules fetch. A file the list misses fails only offline, so the build
warns about a listed file it didn't write and site/tests/offline_test.py checks the list is closed.
"""
import hashlib
import json
import os
import posixpath
import re

# the worker and the icons a browser asks of an installed app
WORKER = "sw.js"
MANIFEST = "manifest.webmanifest"
ICON_SIZES = (192, 512)

# a page's scripts, styles and images
REF = re.compile(r'\b(?:src|href)="([^"]*)"')
# a module's imports, as the build leaves them: from "./x.js?v=..", import "./x.js?v=..", import("./x.js")
IMPORT = re.compile(r'(?:\bfrom\s*|\bimport\s*\(?\s*)"(\.{1,2}/[^"]+)"')
# a data file a module fetches: always `${ROOT}data/<name>.json`, or `${root}` in a module the page passes ROOT to
# (codeplug/registry.js), so the list can follow the code
DATA = re.compile(r'\$\{(?:ROOT|root)\}(data/[\w.-]+\.json)')


def resolve(base, ref):
	"""ref as base (a file of the site) names it, from the site's root and with its query; None for another site,
	a place in the same page or anything outside the site."""
	ref = ref.partition("#")[0]
	if not ref or ref.startswith("/") or re.match(r"[a-z][a-z0-9+.-]*:", ref, re.I):
		return None
	path, sep, query = ref.partition("?")
	path = posixpath.normpath(posixpath.join(posixpath.dirname(base), path))
	return None if path.startswith("..") else path + sep + query


def file_of(url):
	"""The built file a listed URL is: without its query; a directory is its index.html."""
	path = url.partition("?")[0]
	return path + "index.html" if path.endswith("/") or not path else path


def _read(out, rel):
	try:
		with open(os.path.join(out, rel), encoding="utf-8") as f:
			return f.read()
	except OSError:
		return ""	# missing() reports it


def assets(out, pages):
	"""Every URL the pages (files of the built site in out) need to run with no network, from the site's root, sorted:
	each page as its directory, what its markup loads from static/, the modules those import and the data they fetch."""
	urls, todo = set(), []

	def add(url):
		if url is not None and url not in urls:
			urls.add(url)
			todo.append(url)

	for page in pages:
		# a page is listed as its directory: the host redirects .../index.html there, and a redirected response can't
		# answer a page load
		add(page[:-len("index.html")] if page.endswith("index.html") else page)
		for ref in REF.findall(_read(out, page)):
			url = resolve(page, ref)
			if url is not None and url.startswith("static/"):
				add(url)
	while todo:
		path = todo.pop().partition("?")[0]
		if not path.endswith(".js"):
			continue
		text = _read(out, path)
		for ref in IMPORT.findall(text):
			add(resolve(path, ref))
		for data in DATA.findall(text):
			add(data)
	return sorted(urls)


def missing(out, urls):
	"""The listed URLs whose file the build didn't write."""
	return [u for u in urls if not os.path.isfile(os.path.join(out, file_of(u)))]


def version(out, urls):
	"""Names the cache: a hash of every listed URL and its file, so any change to what the editor loads is a new
	cache and two builds' files are never kept together."""
	h = hashlib.sha256()
	for url in urls:
		h.update(url.encode() + b"\0")
		try:
			with open(os.path.join(out, file_of(url)), "rb") as f:
				h.update(hashlib.sha256(f.read()).digest())
		except OSError:
			h.update(b"missing")
	return h.hexdigest()[:16]


def worker(source, out, urls, stamp):
	"""sw.js: the worker's source (site/templates/sw.js) behind the build's list. A URL carrying the build's stamp
	(?v=<stamp>) names one content for good, so the worker never asks the network for it again ("fixed"); the pages and
	data files ("fresh") it asks for first."""
	fixed = [u for u in urls if u.endswith("?v=" + stamp)]
	build = {"version": version(out, urls), "fixed": fixed, "fresh": [u for u in urls if u not in fixed]}
	return "const BUILD = %s;\n%s" % (json.dumps(build, indent=1), source)


def manifest(name, short_name, description, lang, direction, root, stamp, colors):
	"""The web app manifest of one language's editor page, which it sits beside. root: the way from there to the
	site's root ("../")."""
	icons = [{"src": "%sstatic/img/icon-%d.png?v=%s" % (root, size, stamp), "sizes": "%dx%d" % (size, size), "type": "image/png"}
		 for size in ICON_SIZES]
	icons.append({"src": "%sstatic/img/icon.svg?v=%s" % (root, stamp), "sizes": "any", "type": "image/svg+xml"})
	return {"name": name, "short_name": short_name, "description": description, "lang": lang, "dir": direction,
		"start_url": "./", "scope": "./", "display": "standalone",
		"background_color": colors["background"], "theme_color": colors["theme"], "icons": icons}
