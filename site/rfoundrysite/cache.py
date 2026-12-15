# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Slow results kept between the builds of one editing session (docs/dev/website.md "Serving while editing").

Off unless RFOUNDRY_SITE_CACHE names a directory, which build.py --serve sets for its builds: a plain build, CI's and
the deployed one included, computes everything.

An entry's name is a hash of all its inputs, so a changed input is a new entry and nothing is ever invalidated in
place.
"""
import functools
import hashlib
import os

from . import repo

# not the make queries' inputs. Of docs/, they read which files there are and the radio survey.
NOT_BUILD_INPUTS = {".git", ".claude", "build", "codecs", "third_party", "node_modules", "__pycache__", "site", "docs"}
SURVEY = "docs/spec/radios.md"


def directory():
	return os.environ.get("RFOUNDRY_SITE_CACHE")


def memo(kind, inputs, compute):
	"""compute()'s bytes, from the cache when an earlier build computed them from the same inputs. inputs: everything
	the result depends on, each bytes or something with a repr that says it all. Nothing is kept when compute raises."""
	if not directory():
		return compute()
	h = hashlib.sha256()
	for part in inputs:
		part = part if isinstance(part, bytes) else repr(part).encode()
		h.update(b"%d:" % len(part))
		h.update(part)
	path = os.path.join(directory(), kind, h.hexdigest())
	try:
		with open(path, "rb") as f:
			return f.read()
	except FileNotFoundError:
		pass
	data = compute()
	os.makedirs(os.path.dirname(path), exist_ok=True)
	# threads and a second build may write the same entry: each its own file, then one rename
	partial = "%s.%d-%d" % (path, os.getpid(), id(data))
	with open(partial, "wb") as f:
		f.write(data)
	os.replace(partial, path)
	return data


@functools.lru_cache(maxsize=None)
def code(module_file):
	"""A module's source, as an input of what it computes."""
	with open(module_file, "rb") as f:
		return hashlib.sha256(f.read()).hexdigest()


@functools.lru_cache(maxsize=None)
def tree_state():
	"""What the make queries and the board registry read, as an input: every file's size and time outside
	NOT_BUILD_INPUTS, the names under docs/, the survey, and the environment make takes switches from."""
	seen = []
	for dirpath, dirs, files in os.walk(repo.ROOT):
		dirs[:] = sorted(d for d in dirs if d not in NOT_BUILD_INPUTS)
		for f in sorted(files):
			p = os.path.join(dirpath, f)
			try:
				st = os.stat(p)
			except OSError:
				continue	# a dangling link
			seen.append((os.path.relpath(p, repo.ROOT), st.st_size, st.st_mtime_ns))
	for dirpath, dirs, files in os.walk(repo.path("docs")):
		dirs.sort()
		seen += [(os.path.relpath(os.path.join(dirpath, f), repo.ROOT),) for f in sorted(files)]
	env = sorted((k, v) for k, v in os.environ.items()
		     if k.startswith(("CONFIG_", "RFOUNDRY_", "MAKE")) and k != "RFOUNDRY_SITE_CACHE")
	return repr((seen, repo.read(SURVEY), env))
