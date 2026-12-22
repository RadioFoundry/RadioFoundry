# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""build.py --serve: serves the site and builds it again when a source changes (docs/dev/website.md "Serving while
editing").

Each build is a process of its own, so an edit to the builder's own code counts too, and goes into a directory beside
the served one, which it replaces when it succeeds: the pages stay up meanwhile, and after a failed build.
"""
import functools
import http.server
import os
import shutil
import subprocess
import threading
import time
import urllib.request

from . import repo

# directories no build reads; the builds' own output is left out by path
IGNORED = {".git", ".claude", "build", "codecs", "third_party", "node_modules", "__pycache__"}
POLL_S = 0.5


# A page loads dozens of modules at once: the default backlog of 5 resets some of those connections on macOS
class Server(http.server.ThreadingHTTPServer):
	request_queue_size = 128


def snapshot(roots, skip=()):
	"""{file: (size, time)} of everything under roots, without IGNORED and the directories in skip."""
	skip = {os.path.abspath(p) for p in skip}
	seen = {}
	for root in roots:
		for dirpath, dirs, files in os.walk(root):
			dirs[:] = [d for d in dirs if d not in IGNORED and os.path.join(dirpath, d) not in skip]
			for f in files:
				if f.startswith(".") or f.endswith("~"):
					continue	# an editor's swap and backup files
				p = os.path.join(dirpath, f)
				try:
					st = os.stat(p)
				except OSError:
					continue	# gone between the listing and here
				seen[p] = (st.st_size, st.st_mtime_ns)
	return seen


def build(command, out, env):
	"""Runs command --out <out>.new and puts the result at out. False when the build failed: out stays as it was."""
	new, old = out + ".new", out + ".old"
	if subprocess.run(command + ["--out", new], env=env).returncode:
		shutil.rmtree(new, ignore_errors=True)
		return False
	shutil.rmtree(old, ignore_errors=True)
	if os.path.isdir(out):
		os.rename(out, old)
	os.rename(new, out)
	shutil.rmtree(old, ignore_errors=True)
	return True


class Handler(http.server.SimpleHTTPRequestHandler):
	def end_headers(self):
		# a reload shows the last build: the browser asks the server before using its copy
		if getattr(self, "path", "").partition("?")[0] != "/api/amsat-tle":
			self.send_header("Cache-Control", "no-cache")
		super().end_headers()

	def do_GET(self):
		if self.path.partition("?")[0] != "/api/amsat-tle":
			return super().do_GET()
		try:
			request = urllib.request.Request("https://www.amsat.org/tle/daily-bulletin.txt",
							 headers={"Accept": "text/plain", "User-Agent": "RadioFoundry site TLE updater"})
			with urllib.request.urlopen(request, timeout=20) as response:
				body = response.read(1000001)
				if len(body) > 1000000:
					self.send_error(502, "AMSAT bulletin exceeds the size limit")
					return
		except Exception:
			self.send_error(502, "AMSAT bulletin is temporarily unavailable")
			return
		self.send_response(200)
		self.send_header("Content-Type", "text/plain; charset=utf-8")
		self.send_header("Cache-Control", "public, max-age=3600")
		self.send_header("Content-Length", str(len(body)))
		self.end_headers()
		self.wfile.write(body)


def serve(command, out, host, port, watch=()):
	"""Builds with command, serves out and rebuilds on every change in the repository or in watch (more directories)
	until Ctrl-C. Returns the exit code: 1 when the first build fails."""
	out = os.path.abspath(out)
	env = dict(os.environ, RFOUNDRY_SITE_CACHE=repo.path("build", "site-cache"))
	roots = [repo.ROOT] + [os.path.abspath(p) for p in watch]
	skip = [out, out + ".new", out + ".old"]
	# taken before each build, so an edit made while it runs starts the next one
	built = snapshot(roots, skip)
	if not build(command, out, env):
		return 1
	server = Server((host, port), functools.partial(Handler, directory=out))
	threading.Thread(target=server.serve_forever, daemon=True).start()
	print("serving http://%s:%d/ and rebuilding on changes (Ctrl-C stops)" % (host, port), flush=True)
	try:
		while True:
			time.sleep(POLL_S)
			now = snapshot(roots, skip)
			if now == built:
				continue
			# let a save of several files, or a checkout, finish
			while True:
				time.sleep(POLL_S)
				settled, now = now, snapshot(roots, skip)
				if settled == now:
					break
			changed = sorted(p for p in set(built) | set(now) if built.get(p) != now.get(p))
			more = " and %d more" % (len(changed) - 1) if len(changed) > 1 else ""
			print("changed: %s%s; building" % (os.path.relpath(changed[0], repo.ROOT), more), flush=True)
			built, start = now, time.monotonic()
			if build(command, out, env):
				print("built in %.1f s: reload the page" % (time.monotonic() - start), flush=True)
			else:
				print("build failed: still serving the last good one", flush=True)
	except KeyboardInterrupt:
		return 0
	finally:
		server.shutdown()
		server.server_close()
