#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# The web site's build on Cloudflare Pages (docs/dev/website.md, Hosting): the Pages project runs this from the
# repository root on each push to main and writes the site to build/site.
#   site/cloudflare-build.sh
set -eu
cd "$(dirname "$0")/.."
python3 -m pip install -q -r site/requirements.txt
# the flasher's channels (docs/dev/website.md, Channels), from the public API: the newest release's images and when its
# branch left main, a newer pre-release's name (a bN tag) and the commit of the nightly tag. None of them yet is fine:
# the flasher then builds main. Any other failure stops the build, so a deployment never loses the images by accident
mkdir -p build/dist
# Without a token the API allows 60 requests an hour per address, and the Pages builders share theirs, so a build can
# get 403 "rate limit exceeded". GITHUB_TOKEN (a read-only token in the Pages project's variables) raises that to 5000;
# without one, a rate limit is retried for about a minute before the build fails
python3 - build/dist build/channels.json <<'EOF'
import calendar, importlib.util, json, os, sys, time, urllib.error, urllib.request
spec = importlib.util.spec_from_file_location("release_version", "tools/release_version.py")
rv = importlib.util.module_from_spec(spec)
spec.loader.exec_module(rv)
api = "https://api.github.com/repos/RadioFoundry/RadioFoundry/"
headers = {"Accept": "application/vnd.github+json"}
if os.environ.get("GITHUB_TOKEN"):
	headers["Authorization"] = "Bearer " + os.environ["GITHUB_TOKEN"]
def get(path, missing=()):
	for attempt in range(4):
		try:
			return json.load(urllib.request.urlopen(urllib.request.Request(api + path, headers=headers), timeout=60))
		except urllib.error.HTTPError as e:
			if e.code in missing:
				return None
			if e.code not in (403, 429) or attempt == 3:
				if e.code in (403, 429):
					print("GitHub API rate limit: set GITHUB_TOKEN in the Pages project (site/cloudflare-build.sh)")
				raise
			print("GitHub API %d, retrying" % e.code)
			time.sleep(10 * (attempt + 1))
rels = get("releases?per_page=30")
# by release name (tools/release_version.py), never drafts; a tag that isn't a release name is not offered
named = {r["tag_name"]: r for r in rels if not r.get("draft") and rv.parse(r["tag_name"]) is not None}
stable = rv.newest([t for t, r in named.items() if not r.get("prerelease")])
beta = rv.newest([t for t, r in named.items() if r.get("prerelease")])
if beta and stable and rv.parse(beta) < rv.parse(stable):
	beta = None
commit = get("commits/tags/nightly", missing=(404, 422))	# 422: no such tag
nightly = {"sha": commit["sha"], "date": commit["commit"]["committer"]["date"]} if commit else None
cut = None
if stable:
	base = get("compare/main...%s?per_page=1" % stable)["merge_base_commit"]["commit"]["committer"]["date"]
	cut = calendar.timegm(time.strptime(base, "%Y-%m-%dT%H:%M:%SZ"))
with open(sys.argv[2], "w") as f:
	json.dump({"beta": beta or "", "nightly": nightly, "cut": cut}, f)
print("beta", beta or "none")
print("nightly", nightly["sha"][:8] if nightly else "none")
if not stable:
	print("no release yet")
	sys.exit(0)
print("release", stable)
for a in named[stable]["assets"]:
	if a["name"].startswith("rfoundry-"):
		urllib.request.urlretrieve(a["browser_download_url"], os.path.join(sys.argv[1], a["name"]))
		print("release asset", a["name"])
EOF
python3 site/build.py --strict --out build/site --firmware build/dist --channels build/channels.json \
	--ref "${CF_PAGES_COMMIT_SHA:-main}"
