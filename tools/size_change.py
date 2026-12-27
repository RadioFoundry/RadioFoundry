#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""A pull request's flash and RAM change per radio, from the size reports of its builds and main's (docs/dev/ci.md).

  tools/size_change.py --repo OWNER/NAME --run ID --base SHA [--summary FILE]
                                              what CI runs: the reports of workflow run ID against those CI made for
                                              main at SHA, downloaded with gh
  tools/size_change.py BEFORE.md AFTER.md     two of tools/ci.sh's size reports (build/ci/size-report.md)
  tools/size_change.py --self-test

A report compares the default builds; the other configurations that changed are folded below. A radio over a limit gets
a warning, not a failure: the pull request's description explains the growth (docs/dev/contributing.md "Size impact").
"""
import argparse
import collections
import glob
import io
import json
import os
import re
import subprocess
import sys
import zipfile

FLASH_LIMIT = 1024	# growth of a radio's default build a pull request explains, bytes
RAM_LIMIT = 256
MAX_COMMITS = 30	# how far back on main to look for a build

# one build: bytes of the image, free bytes of the app region, static RAM {memory region: bytes}; None when unknown
Size = collections.namedtuple("Size", "flash free ram")
FAILED = "build failed"
# main's build for one of the run's artifacts: its commit, the artifact's id, and the later commits CI has no sizes for
Base = collections.namedtuple("Base", "sha artifact missing")

RE_NAME = re.compile(r"^[A-Za-z0-9][A-Za-z0-9_-]*$")


def number(text):
	return int(text) if re.fullmatch(r"\d+", text) else None


def regions(text):
	"""{memory region: bytes} from "RAM 1200, CCMRAM 300"; None when it isn't that."""
	parts = [p.split() for p in text.split(",")]
	if not all(len(p) == 2 and RE_NAME.match(p[0]) and p[1].isdecimal() for p in parts):
		return None
	return {name: int(size) for name, size in parts}


def parse(text):
	"""{(board, configuration): Size or FAILED} from a size report. A report without the RAM column has ram None."""
	sizes = {}
	columns = None
	for line in text.splitlines():
		if not line.startswith("|"):
			continue
		cells = [c.strip() for c in line.strip().strip("|").split("|")]
		if cells[0] == "Board":
			columns = cells
			continue
		if columns is None or len(cells) < 3 or not (RE_NAME.match(cells[0]) and RE_NAME.match(cells[1])):
			continue
		row = dict(zip(columns, cells))
		flash = number(row.get("Image bytes", ""))
		sizes[(cells[0], cells[1])] = FAILED if flash is None else Size(
			flash, number(row.get("Free", "")), regions(row.get("RAM", "")))
	return sizes


def ram_change(before, after):
	"""(change of the total, {region: change}) of the static RAM; (None, {}) when a figure is missing."""
	if before is None or after is None:
		return None, {}
	change = {r: after.get(r, 0) - before.get(r, 0) for r in list(after) + [r for r in before if r not in after]}
	return sum(change.values()), {r: n for r, n in change.items() if n}


def ram_growth(before, after):
	"""The growth of the total or of the region that grows most, whichever is more: a buffer moved into the main RAM
	leaves the total as it was."""
	total, change = ram_change(before, after)
	return max([total or 0] + list(change.values()))


def ram_cells(before, after):
	total, change = ram_change(before, after)
	text = signed(total, RAM_LIMIT)
	if change and (len(change) > 1 or len(after) > 1):
		text += " (%s)" % ", ".join("%s %s" % (r, signed(n, RAM_LIMIT)) for r, n in change.items())
	return "%s | %s" % ("?" if after is None else sum(after.values()), text)


def signed(n, limit=None):
	if n is None:
		return "?"
	text = "%+d" % n if n else "0"
	return "**%s**" % text if limit is not None and n > limit else text


def shown(n):
	return "?" if n is None else str(n)


def row(name, before, after):
	if after == FAILED:
		return "| %s | build failed | | | | |" % name
	if before is None or before == FAILED:
		return "| %s | %d | new | %s | %s | new |" % (
			name, after.flash, shown(after.free), "?" if after.ram is None else sum(after.ram.values()))
	return "| %s | %d | %s | %s | %s |" % (
		name, after.flash, signed(after.flash - before.flash, FLASH_LIMIT), shown(after.free),
		ram_cells(before.ram, after.ram))


def compare(before, after):
	"""(markdown lines, {board: what grew over a limit}) for two parsed reports."""
	head = ["| Radio | Flash | Change | Free | RAM | Change |", "|---|---|---|---|---|---|"]
	rows, others, same, over = [], [], [], {}
	for (board, config), size in sorted(after.items()):
		old = before.get((board, config))
		if old == size and size != FAILED:
			if config == "default":
				same.append(board)
			continue
		if config != "default":
			others.append(row("%s %s" % (board, config), old, size))
			continue
		rows.append(row(board, old, size))
		if FAILED in (old, size) or old is None:
			continue
		grown = []
		if size.flash - old.flash > FLASH_LIMIT:
			grown.append("%d bytes of flash" % (size.flash - old.flash))
		if ram_growth(old.ram, size.ram) > RAM_LIMIT:
			grown.append("%d bytes of RAM" % ram_growth(old.ram, size.ram))
		if grown:
			over[board] = " and ".join(grown)
	lines = head + rows if rows else ["No radio's default build changes size."]
	if rows and same:
		lines += ["", "No change: %s." % ", ".join(same)]
	if others:
		lines += ["", "<details><summary>Other configurations that change</summary>", ""] + head + others + [
			"", "</details>"]
	gone = sorted({b for b, _ in before} - {b for b, _ in after})
	if gone:
		lines += ["", "Not built here: %s." % ", ".join(gone)]
	if any(s != FAILED and before.get(k) not in (None, FAILED) and ram_change(before[k].ram, s.ram)[0] is None
	       for k, s in after.items()):
		lines += ["", "`?`: a figure missing from one of the two reports."]
	lines += ["", "Bytes, default builds. Flash is the image, free is what is left of its flash region, RAM is static "
		  "RAM, with the change in each memory region (docs/dev/ram.md)."]
	if over:
		lines += ["", "**Over 1 KB of flash or 256 bytes of RAM: %s.** Explain the growth in the description "
			  "(docs/dev/contributing.md, \"Size impact\")." % ", ".join(sorted(over))]
	return lines, over


def gh_json(path):
	return json.loads(subprocess.run(["gh", "api", path], check=True, stdout=subprocess.PIPE).stdout)


def artifacts(api, repo, run):
	"""{name: id} of a run's firmware artifacts. A job that ran again leaves one of each attempt: the newest counts."""
	found = {}
	for a in api("repos/%s/actions/runs/%d/artifacts?per_page=100" % (repo, run))["artifacts"]:
		if a["name"].startswith("firmware-") and not a["expired"] and a["id"] > found.get(a["name"], 0):
			found[a["name"]] = a["id"]
	return found


def find_bases(api, repo, sha, names):
	"""{artifact name: Base}: the newest build of main at or before SHA that has each artifact. Main's own run of a
	commit is canceled when the next one lands, so the merge queue's run of the same commit counts too. Only runs of
	this repository's main and queue are read: a pull request's run is never a base."""
	bases, missing = {}, []
	for commit in api("repos/%s/commits?sha=%s&per_page=%d" % (repo, sha, MAX_COMMITS)):
		c = commit["sha"]
		pushed = api("repos/%s/actions/workflows/ci.yml/runs?head_sha=%s&event=push" % (repo, c))["workflow_runs"]
		queued = api("repos/%s/actions/workflows/pr-tests.yml/runs?head_sha=%s&event=merge_group" % (repo, c))[
			"workflow_runs"]
		for run in pushed + queued:
			if run["conclusion"] != "success":
				continue
			for name, i in artifacts(api, repo, run["id"]).items():
				if name in names and name not in bases:
					bases[name] = Base(c, i, list(missing))
		if len(bases) == len(names):
			break
		if pushed:	# ci.yml runs only for a commit that changes the firmware's sources
			missing.append(c)
	return bases


def fetch(repo, artifact):
	"""The parsed size report in an artifact; None when it has none (a job that failed before its first build)."""
	data = subprocess.run(["gh", "api", "repos/%s/actions/artifacts/%d/zip" % (repo, artifact)], check=True,
			      stdout=subprocess.PIPE).stdout
	with zipfile.ZipFile(io.BytesIO(data)) as z:
		return parse(z.read("size-report.md").decode()) if "size-report.md" in z.namelist() else None


def read(path):
	with open(path, encoding="utf-8") as f:
		return parse(f.read())


def toolchains():
	"""The ids the firmware jobs are named after, from platform/*/platform.toml."""
	import tomllib	# Python 3.11, which only CI's comparison needs
	found = set()
	root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
	for path in glob.glob(os.path.join(root, "platform", "*", "platform.toml")):
		with open(path, "rb") as f:
			found.add(tomllib.load(f)["toolchain"]["id"])
	return sorted(found)


def from_ci(api, get, repo, run, sha, toolchains):
	"""(markdown lines, over) for a pull request's run. get(repo, artifact id) returns a parsed report."""
	mine = artifacts(api, repo, run)
	names = ["firmware-" + t for t in toolchains]
	bases = find_bases(api, repo, sha, set(names))
	before, after, notes = {}, {}, []
	for name in names:
		report = get(repo, mine[name]) if name in mine else None
		if not report:
			notes.append("**%s: this run has no sizes, so its radios aren't compared.**" % name)
			continue
		base = bases.get(name)
		if base is None:
			notes.append("**%s: no build of main to compare with in its last %d commits.**" % (name, MAX_COMMITS))
			continue
		before.update(get(repo, base.artifact) or {})
		after.update(report)
		notes.append("%s: against main at %s." % (name, base.sha[:8]))
		if base.missing:
			notes.append("%s: CI has no sizes for %s, so their change is counted here too." % (
				name, ", ".join(c[:8] for c in base.missing)))
	lines, over = compare(before, after) if after else ([], {})
	return lines + [""] + ["- " + n for n in notes], over


REPORT = """# Image sizes (12345678, today)

| Board | Config | Image bytes | Delta | Free | Used | RAM |
|---|---|---|---|---|---|---|
| a | default | 1000 |  | 5000 | 16.7 % | RAM 500, CCMRAM 200 |
| a | maximal | 2000 | 1000 | 4000 | 33.3 % | RAM 600, CCMRAM 200 |
| b | default | 3000 |  | ? | ? % | RAM 900 |
"""


def self_test():
	failures = []

	def expect(what, got, want):
		if got == want:
			print("ok %s" % what)
		else:
			failures.append(what)
			print("FAIL %s: %r, expected %r" % (what, got, want))

	old = parse(REPORT)
	expect("a report's rows", old[("a", "default")], Size(1000, 5000, {"RAM": 500, "CCMRAM": 200}))
	expect("an unknown figure", old[("b", "default")], Size(3000, None, {"RAM": 900}))
	expect("a report without the RAM column",
	       parse(re.sub(r"[^|]*\|$", "", REPORT, flags=re.M))[("a", "default")], Size(1000, 5000, None))
	expect("a failed build", parse(REPORT + "| c | default | build failed | | | | |\n")[("c", "default")], FAILED)
	lines, over = compare(old, old)
	expect("no change", (lines[0], over), ("No radio's default build changes size.", {}))

	def grown(flash, ram, ccm=0):
		return {**old, ("a", "default"): Size(1000 + flash, 5000 - flash, {"RAM": 500 + ram, "CCMRAM": 200 + ccm})}

	expect("growth at the limits", compare(old, grown(1024, 256))[1], {})
	expect("flash over the limit", compare(old, grown(1025, 0))[1], {"a": "1025 bytes of flash"})
	expect("both over", compare(old, grown(2000, 257))[1], {"a": "2000 bytes of flash and 257 bytes of RAM"})
	expect("a saving", compare(old, grown(-3000, -500))[1], {})
	expect("the row", compare(old, grown(1025, -4))[0][2], "| a | 2025 | **+1025** | 3975 | 696 | -4 (RAM -4) |")
	lines, over = compare(old, grown(0, 4096, -4096))
	expect("a buffer moved between regions", (lines[2], over), (
		"| a | 1000 | 0 | 5000 | 700 | 0 (RAM **+4096**, CCMRAM -4096) |", {"a": "4096 bytes of RAM"}))
	expect("a region's growth beside a saving", compare(old, grown(0, -100, 200))[1], {})
	no_ram = {k: v._replace(ram=None) for k, v in old.items()}
	lines, over = compare(no_ram, grown(10, 9000))
	expect("no RAM figure to compare", (lines[2], over), ("| a | 1010 | +10 | 4990 | 9700 | ? |", {}))
	lines, over = compare(old, {("a", "default"): FAILED, ("c", "default"): Size(9000, 1, {"RAM": 900})})
	expect("a failed build and a new radio", (lines[2:4], over),
	       (["| a | build failed | | | | |", "| c | 9000 | new | 1 | 900 | new |"], {}))
	expect("a radio not built", "Not built here: b." in lines, True)

	# main: c4 (its run canceled, the queue's passed for arm only), c3 (docs), c2 (failed), c1 (passed)
	def run(i, conclusion):
		return {"id": i, "conclusion": conclusion}

	runs = {("ci", "c4"): [run(41, "cancelled")], ("pr", "c4"): [run(42, "success")], ("pr", "c3"): [run(32, "success")],
		("ci", "c2"): [run(21, "failure")], ("ci", "c1"): [run(11, "success")]}
	arm, csky = "firmware-arm", "firmware-csky"
	# run 7 is the pull request's: its Arm job ran twice; run 8's C-SKY job left nothing
	left = {42: [(1, arm)], 21: [(2, csky)], 11: [(3, arm), (4, csky)],
		7: [(6, arm), (5, arm), (7, csky), (8, "host-logs")], 8: [(6, arm)]}

	def api(path):
		if "/commits?" in path:
			return [{"sha": c} for c in ("c4", "c3", "c2", "c1", "c0")]
		m = re.search(r"/runs/(\d+)/artifacts", path)
		if m:
			return {"artifacts": [{"id": i, "name": n, "expired": False} for i, n in left.get(int(m.group(1)), [])]}
		m = re.search(r"workflows/(ci|pr)\S*head_sha=(\w+)", path)
		return {"workflow_runs": runs.get(m.groups(), [])}

	bases = find_bases(api, "o/r", "c4", {arm, csky})
	expect("the merge queue's run when main's was canceled", bases[arm], Base("c4", 1, []))
	expect("an older build, and the commits it lacks", bases[csky], Base("c1", 4, ["c4", "c2"]))
	expect("no build", find_bases(api, "o/r", "c4", {"firmware-new"}), {})
	expect("the newest attempt's artifact", artifacts(api, "o/r", 7), {arm: 6, csky: 7})

	def get(_repo, artifact):
		return {("a", "default"): Size(artifact * 1000, 1, {"RAM": 1})}

	lines, over = from_ci(api, get, "o/r", 8, "c4", ["arm", "csky"])
	expect("a toolchain without sizes is named", (over, any("firmware-csky: this run has no sizes" in x for x in lines)),
	       ({"a": "5000 bytes of flash"}, True))
	expect("no sizes at all", from_ci(api, get, "o/r", 9, "c4", ["arm"])[1], {})
	return 1 if failures else 0


def main():
	p = argparse.ArgumentParser(description="A pull request's flash and RAM change per radio (docs/dev/ci.md).")
	p.add_argument("reports", nargs="*", metavar="REPORT", help="two size reports, before and after")
	p.add_argument("--repo", help="the GitHub repository, OWNER/NAME")
	p.add_argument("--run", type=int, help="the pull request's workflow run")
	p.add_argument("--base", help="the commit of main it is built on")
	p.add_argument("--summary", help="append the result to this file, not stdout")
	p.add_argument("--self-test", action="store_true")
	args = p.parse_args()
	if args.self_test:
		return self_test()
	if args.repo and args.run and args.base and not args.reports:
		lines, over = from_ci(gh_json, fetch, args.repo, args.run, args.base, toolchains())
	elif len(args.reports) == 2 and not (args.repo or args.run or args.base):
		lines, over = compare(*(read(r) for r in args.reports))
	else:
		p.error("two reports, or --repo, --run and --base")
	text = "\n".join(["# Flash and RAM change", ""] + lines) + "\n"
	if args.summary:
		with open(args.summary, "a", encoding="utf-8") as f:
			f.write(text)
	else:
		print(text)
	if os.environ.get("GITHUB_ACTIONS") == "true":
		for board in sorted(over):
			print("::warning title=Size of %s::Grows by %s: explain why in the description (docs/dev/contributing.md, "
			      "Size impact)" % (board, over[board]))
	return 0


if __name__ == "__main__":
	sys.exit(main())
