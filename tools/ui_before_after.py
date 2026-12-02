#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
#
# Annotated before/after figures for a UI pull request (docs/ux/refining.md 7). Each panel runs one uiSim script twice,
# with the base's uiSim (before) and the working tree's (after), and draws the two screens side by side with numbered
# magenta boxes on what changed. The numbered notes under the figure say what changed and why. Writes one PNG per
# figure and pr.md, the "## UI before/after" section of the pull request's description, which
# tools/check_pr_ui_evidence.py checks in CI.
#
#   tools/ui_before_after.py SPEC.json [--out DIR] [--base REF | --before-bin PATH] [--after-bin PATH]
#                            [--publish REMOTE [--branch NAME]]
#   tools/ui_before_after.py --self-test       spec checks, box placement, Markdown, remote URLs and the publish
#                                              plumbing against a scratch repository (tools/ci.sh; needs no Pillow
#                                              and builds nothing)
#
#   --out DIR         where the figures and pr.md go (build/ui-before-after when not given); DIR/raw keeps each
#                     screen as uiSim drew it, at scale 1
#   --base REF        build the before uiSim at REF, in a temporary `git worktree add --detach` under the system temp
#                     directory, removed afterwards (rm and `git worktree prune`: `git worktree remove` refuses a tree
#                     with submodules). The host build needs no submodule, so none is checked out. A built binary is
#                     kept in build/ui-before-after/bin/ by commit. Default: the merge base of HEAD with origin/main
#                     when that ref exists, else with origin/main
#   --before-bin PATH a uiSim to use as before instead (it must take --texts)
#   --after-bin PATH  default tests/host/uiSim, made first with `make -C tests/host uiSim` (which rebuilds a stale one)
#   --publish REMOTE  push the figures to the branch ui-annotations of REMOTE, as <branch>/<figure>.png, without
#                     checking it out (a commit made with git plumbing on top of the remote's branch: other branches'
#                     directories stay; a rejected push fetches and tries again, never forces). pr.md then links them
#                     as https://github.com/<owner>/<repo>/blob/ui-annotations/<path>?raw=true, which renders for
#                     signed-in viewers of a private repository (the UI gallery comment does the same). Without it,
#                     pr.md names the local files: publish or attach them before pasting it
#   --branch NAME     the directory on ui-annotations (the current branch when not given)
#
# On macOS the host build needs an SDK the compiler finds: SDKROOT is used when set, else
# /Library/Developer/CommandLineTools/SDKs/MacOSX26.5.sdk when it exists.
#
# The spec, JSON:
#
#   {
#     "geom": "240x320i10x5",   display class (uiSim --geom) for every figure; default 240x320i10x5
#     "map": "K",               key map (uiSim --map); default K
#     "scale": 3,               each screen drawn at this scale in the figure; default 3
#     "columns": 2,             panels (before | after pairs) side by side before the next row; default 2
#     "readability": true,      also run uiSim --readability on each figure's display class, before and after
#     "pitch": 0.127,           with it: --pitch MM (arc minutes, the `small` flag)
#     "figures": [{
#       "name": "ux018",                          file name: ux018.png (letters, digits, - and _)
#       "title": "UX-018: Home numbers the channel by its place in the zone",
#       "summary": "One line under the title: the screens, the conditions.",
#       "geom", "map", "scale", "columns":       optional, this figure only
#       "panels": [{
#         "caption": "Home",                      drawn as "BEFORE  Home" and "AFTER  Home"
#         "script": "ok 4 down ok wait:3000",     uiSim script from Home after a reset, the same on both sides
#         "glare": 0.5,                           optional, uiSim --glare
#         "map": "K",                             optional, this panel only
#         "annotations": [{
#           "n": 1,                               the box's number; the notes are numbered 1..N with no gap
#           "on": "before" | "after" | "both",    which screen gets the box; default both
#           "text": "17",                         box the on-screen text (uiSim --texts) ...
#           "match": "exact" | "contains",        ... equal to it (default) or containing it
#           "index": 0,                           which match, top to bottom, when several (else an error)
#           "span": "text" | "row",               the text's cells (default) or its whole row, edge to edge
#           "region": "strip" | "hint" | [x0, y0, x1, y1],   ... or a region instead of a text: the status strip,
#                                                 the hint row, or safe-area pixels at scale 1 (x1, y1 exclusive)
#           "hatch": true,                        optional: hatch the box (something taken away)
#           "note": "Before: the codeplug number, 17."   what changed and why; once per number
#         }]
#       }]
#     }]
#   }
#
# A text that matches nothing on its screen is an error naming it, so a figure never silently loses a box.
import argparse
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.parse

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_OUT = os.path.join("build", "ui-before-after")
DEFAULT_GEOM = "240x320i10x5"
MAC_SDK = "/Library/Developer/CommandLineTools/SDKs/MacOSX26.5.sdk"
PUBLISH_BRANCH = "ui-annotations"
SECTION = "## UI before/after"
NAME_RE = re.compile(r"^[A-Za-z0-9_-]+$")

# Drawing, as the owner's review figures: numbered magenta boxes and markers, notes wrapped under the screens
MAG = (226, 0, 122)
INK = (24, 24, 24)
SUB = (90, 90, 90)
FRAME = (160, 160, 160)
BG = (255, 255, 255)
PAD = 4             # a box stands this far (figure pixels) outside the text's cells
GAP = 36            # margins, and between the two screens of a pair
PAIR_GAP = 72       # between pairs
MARKER_R = 15
NOTE_STEP = 30
MIN_WIDTH = 1500

# A uiSim from before --texts: renamed main, and a main that strips --texts and prints the texts after it (appended
# to the temporary worktree's uiSim.c only)
TEXTS_SHIM = r'''
#undef main
static void rf_shim_texts(void)
{
	static sim_text_t t[160];
	int n = sim_live_texts(t, 160);
	for (int i = 0; i < n; i++) {
		printf("{\"x0\":%d,\"y0\":%d,\"x1\":%d,\"y1\":%d,\"text\":\"", t[i].x0, t[i].y0, t[i].x1, t[i].y1);
		const unsigned char *p = (const unsigned char *)t[i].s, *end = p + sizeof t[i].s;
		for (; p < end && *p; p++) {
			if (*p == '"' || *p == '\\')
				printf("\\%c", *p);
			else if (*p < 0x20)
				printf("\\u%04x", *p);
			else
				putchar(*p);
		}
		printf("\"}\n");
	}
}

int main(int argc, char **argv)
{
	int texts = 0, k = 0;
	for (int i = 0; i < argc; i++) {
		if (strcmp(argv[i], "--texts") == 0)
			texts = 1;
		else
			argv[k++] = argv[i];
	}
	argv[k] = NULL;
	int rc = rf_shim_main(k, argv);
	if (texts)
		rf_shim_texts();
	return rc;
}
'''


class SpecError(Exception):
    pass


# ---------------------------------------------------------------------------------------------------------- the spec

def _check(cond, msg):
    if not cond:
        raise SpecError(msg)


def load_spec(spec):
    """Checks a spec (a dict) and fills in the defaults. Returns the figures, each with its notes {n: text}."""
    _check(isinstance(spec, dict), "the spec is a JSON object")
    known = {"geom", "map", "scale", "columns", "readability", "pitch", "figures"}
    extra = set(spec) - known
    _check(not extra, f"unknown key(s) in the spec: {', '.join(sorted(extra))}")
    figs = spec.get("figures")
    _check(isinstance(figs, list) and figs, "the spec needs \"figures\": a list of at least one figure")
    pitch = spec.get("pitch")
    _check(pitch is None or (isinstance(pitch, (int, float)) and pitch > 0), "\"pitch\" is a number above 0 (mm)")
    out, names = [], set()
    for fi, f in enumerate(figs):
        where = f"figure {fi + 1}"
        _check(isinstance(f, dict), f"{where} is an object")
        extra = set(f) - {"name", "title", "summary", "geom", "map", "scale", "columns", "panels"}
        _check(not extra, f"{where}: unknown key(s) {', '.join(sorted(extra))}")
        name = f.get("name")
        _check(isinstance(name, str) and NAME_RE.match(name), f"{where}: \"name\" is letters, digits, - and _")
        where = f"figure {name}"
        _check(name not in names, f"{where}: the name is used twice")
        names.add(name)
        for k in ("title", "summary"):
            _check(isinstance(f.get(k), str) and f[k].strip(), f"{where}: \"{k}\" is a non-empty string")
        fig = {
            "name": name, "title": f["title"].strip(), "summary": f["summary"].strip(),
            "geom": f.get("geom", spec.get("geom", DEFAULT_GEOM)),
            "map": f.get("map", spec.get("map", "K")),
            "scale": f.get("scale", spec.get("scale", 3)),
            "columns": f.get("columns", spec.get("columns", 2)),
            "panels": [], "notes": {},
        }
        _check(isinstance(fig["geom"], str) and fig["geom"], f"{where}: \"geom\" is a uiSim geometry")
        _check(fig["map"] in ("K", "M", "V", "F", "P"), f"{where}: \"map\" is one of K M V F P")
        _check(isinstance(fig["scale"], int) and 1 <= fig["scale"] <= 6, f"{where}: \"scale\" is 1 to 6")
        _check(isinstance(fig["columns"], int) and fig["columns"] >= 1, f"{where}: \"columns\" is 1 or more")
        panels = f.get("panels")
        _check(isinstance(panels, list) and panels, f"{where}: \"panels\" is a list of at least one panel")
        for pi, p in enumerate(panels):
            pw = f"{where}, panel {pi + 1}"
            _check(isinstance(p, dict), f"{pw} is an object")
            extra = set(p) - {"caption", "script", "glare", "map", "annotations"}
            _check(not extra, f"{pw}: unknown key(s) {', '.join(sorted(extra))}")
            _check(isinstance(p.get("caption"), str) and p["caption"].strip(), f"{pw}: \"caption\" is a string")
            _check(isinstance(p.get("script"), str), f"{pw}: \"script\" is a string (\"\" for Home)")
            glare = p.get("glare")
            _check(glare is None or (isinstance(glare, (int, float)) and glare >= 0), f"{pw}: \"glare\" is 0 or more")
            pmap = p.get("map", fig["map"])
            _check(pmap in ("K", "M", "V", "F", "P"), f"{pw}: \"map\" is one of K M V F P")
            anns = []
            for ai, a in enumerate(p.get("annotations", [])):
                aw = f"{pw}, annotation {ai + 1}"
                anns.append(_load_annotation(a, aw, fig["notes"]))
            fig["panels"].append({"caption": p["caption"].strip(), "script": p["script"], "glare": glare,
                                  "map": pmap, "annotations": anns})
        nums = sorted({a["n"] for p in fig["panels"] for a in p["annotations"]})
        _check(nums, f"{where}: no annotation; box at least one change")
        _check(nums == list(range(1, len(nums) + 1)),
               f"{where}: box numbers must run 1..{len(nums)} with no gap, got {nums}")
        missing = [n for n in nums if n not in fig["notes"]]
        _check(not missing, f"{where}: no \"note\" for box(es) {missing}")
        out.append(fig)
    return out


def _load_annotation(a, where, notes):
    _check(isinstance(a, dict), f"{where} is an object")
    extra = set(a) - {"n", "on", "text", "match", "index", "span", "region", "hatch", "note"}
    _check(not extra, f"{where}: unknown key(s) {', '.join(sorted(extra))}")
    n = a.get("n")
    _check(isinstance(n, int) and not isinstance(n, bool) and n >= 1, f"{where}: \"n\" is a number from 1")
    on = a.get("on", "both")
    _check(on in ("before", "after", "both"), f"{where}: \"on\" is before, after or both")
    has_text, has_region = "text" in a, "region" in a
    _check(has_text != has_region, f"{where}: give \"text\" or \"region\", one of them")
    if has_text:
        _check(isinstance(a["text"], str) and a["text"] != "", f"{where}: \"text\" is a non-empty string")
    else:
        r = a["region"]
        ok = r in ("strip", "hint") or (isinstance(r, list) and len(r) == 4 and
                                        all(isinstance(v, int) and v >= 0 for v in r) and r[0] < r[2] and r[1] < r[3])
        _check(ok, f"{where}: \"region\" is strip, hint or [x0, y0, x1, y1] with x0 < x1 and y0 < y1")
    match = a.get("match", "exact")
    _check(match in ("exact", "contains"), f"{where}: \"match\" is exact or contains")
    span = a.get("span", "text")
    _check(span in ("text", "row"), f"{where}: \"span\" is text or row")
    index = a.get("index")
    _check(index is None or (isinstance(index, int) and index >= 0), f"{where}: \"index\" is 0 or more")
    _check(not (has_region and ("match" in a or "index" in a or "span" in a)),
           f"{where}: \"match\", \"index\" and \"span\" go with \"text\"")
    note = a.get("note")
    if note is not None:
        _check(isinstance(note, str) and note.strip(), f"{where}: \"note\" is a non-empty string")
        note = " ".join(note.split())
        _check(notes.get(n, note) == note, f"{where}: box {n} has two different notes; give it once")
        notes[n] = note
    return {"n": n, "on": on, "text": a.get("text"), "region": a.get("region"), "match": match, "index": index,
            "span": span, "hatch": bool(a.get("hatch", False))}


# ------------------------------------------------------------------------------------------------- placing the boxes

def parse_texts(stdout):
    """The JSON lines uiSim --texts prints, as dicts (other lines skipped)."""
    out = []
    for line in stdout.splitlines():
        line = line.strip()
        if line.startswith("{"):
            t = json.loads(line)
            out.append(t)
    return out


def resolve(ann, texts, size, where):
    """An annotation's box on one screen, (x0, y0, x1, y1) in scale-1 pixels, x1 and y1 exclusive."""
    w, h = size
    region = ann["region"]
    if region == "strip":
        top = [t for t in texts if t["y0"] == 0]
        if not top:
            raise SpecError(f"{where}: box {ann['n']}: no status strip on this screen (no text at the top)")
        return (0, 0, w, max(t["y1"] for t in top))
    if region == "hint":
        bottom = max((t["y1"] for t in texts), default=0)
        row = [t for t in texts if t["y1"] == bottom]
        if not row or bottom < h - 2:
            raise SpecError(f"{where}: box {ann['n']}: no hint row on this screen (no text at the bottom)")
        return (0, min(t["y0"] for t in row), w, h)
    if region is not None:
        x0, y0, x1, y1 = region
        if x1 > w or y1 > h:
            raise SpecError(f"{where}: box {ann['n']}: region {region} is outside the {w}x{h} screen")
        return tuple(region)
    want = ann["text"]
    if ann["match"] == "exact":
        hits = [t for t in texts if t["text"] == want]
    else:
        hits = [t for t in texts if want in t["text"]]
    hits.sort(key=lambda t: (t["y0"], t["x0"]))
    if not hits:
        shown = ", ".join(json.dumps(t["text"]) for t in sorted(texts, key=lambda t: (t["y0"], t["x0"])))
        how = "equal to" if ann["match"] == "exact" else "containing"
        raise SpecError(f"{where}: box {ann['n']}: no text {how} {json.dumps(want)} on the screen. "
                        f"Texts: {shown or 'none'}")
    if ann["index"] is not None:
        if ann["index"] >= len(hits):
            raise SpecError(f"{where}: box {ann['n']}: \"index\" {ann['index']}, but {json.dumps(want)} matches "
                            f"{len(hits)} text(s)")
        t = hits[ann["index"]]
    elif len(hits) > 1:
        places = "; ".join(f"{json.dumps(t['text'])} at {t['x0']},{t['y0']}" for t in hits)
        raise SpecError(f"{where}: box {ann['n']}: {json.dumps(want)} matches {len(hits)} texts ({places}); "
                        f"give \"index\" (0 is the top one)")
    else:
        t = hits[0]
    if ann["span"] == "row":
        return (0, t["y0"], w, t["y1"])
    return (t["x0"], t["y0"], t["x1"], t["y1"])


def boxes_for(panel, side, texts, size, where):
    """[(x0, y0, x1, y1, n, hatch)] of a panel's annotations on one side."""
    out = []
    for a in panel["annotations"]:
        if a["on"] in (side, "both"):
            out.append(resolve(a, texts, size, f"{where}, {side}") + (a["n"], a["hatch"]))
    return out


# --------------------------------------------------------------------------------------------------------- Markdown

def make_markdown(figures, images, provenance, commands, readability, published):
    """The pull request's "UI before/after" section. images: {name: link}; commands: {name: [line]};
    readability: [(geom, pitch, before_lines, after_lines)]."""
    out = [SECTION, ""]
    out.append(f"Made with `tools/ui_before_after.py`. Before: {provenance['before']}. After: {provenance['after']}. "
               "Each figure runs the same uiSim script on both; the numbered boxes mark what changed and the list "
               "under it says what and why.")
    out.append("")
    if not published:
        out += ["> The images are local files. Publish them (`tools/ui_before_after.py SPEC --publish REMOTE`) or "
                "attach them to the pull request in place of these links before you paste this section.", ""]
    for fig in figures:
        out += [f"### {fig['title']}", "", fig["summary"], "",
                f"![{fig['title']}: before and after]({images[fig['name']]})", ""]
        for n in sorted(fig["notes"]):
            out.append(f"{n}. {fig['notes'][n]}")
        out += ["", "<details>", f"<summary>uiSim commands for {fig['name']}</summary>", "", "```sh"]
        out += commands[fig["name"]]
        out += ["```", "", "</details>", ""]
    for geom, pitch, before, after in readability:
        cmd = f"uiSim --readability {geom}" + (f" --pitch {pitch}" if pitch else "")
        out += [f"Readability, `{cmd}`:", "", "| Theme | Before | After |", "|---|---|---|"]
        b, a = _read_rows(before), _read_rows(after)
        for key in list(dict.fromkeys(list(b) + list(a))):
            out.append(f"| {key} | {b.get(key, '-')} | {a.get(key, '-')} |")
        out.append("")
    return "\n".join(out).rstrip() + "\n"


def _read_rows(lines):
    """uiSim --readability summary lines by theme ("all" for the total)."""
    rows = {}
    for ln in lines:
        m = re.match(r"^# readability (\S+) (\S+): (.*)$", ln)
        if m:
            rows[m.group(2)] = m.group(3)
            continue
        m = re.match(r"^# readability: (.*)$", ln)
        if m:
            rows["all"] = m.group(1)
    return rows


# ------------------------------------------------------------------------------------------------------- publishing

def parse_remote(url):
    """(host, owner, repo) of a git remote URL: git@host:o/r.git, ssh://git@host[:port]/o/r.git, https://host/o/r."""
    url = url.strip()
    m = re.match(r"^(?:[\w.-]+@)?([\w.-]+):(?!//)/?([^/]+)/([^/]+?)(?:\.git)?/?$", url)
    if m and "://" not in url:
        return m.group(1), m.group(2), m.group(3)
    p = urllib.parse.urlparse(url)
    if p.scheme in ("ssh", "git", "http", "https") and p.hostname:
        parts = [x for x in p.path.split("/") if x]
        if len(parts) >= 2:
            repo = parts[-1][:-4] if parts[-1].endswith(".git") else parts[-1]
            return p.hostname, parts[-2], repo
    raise ValueError(f"can't read owner and repository from the remote URL {url!r}")


def image_url(host, owner, repo, path):
    """A link to a file on the ui-annotations branch that renders in a pull request description. GitHub: the blob URL
    with ?raw=true (renders for signed-in viewers of a private repository); Gitea: its raw URL."""
    quoted = "/".join(urllib.parse.quote(part) for part in path.split("/"))
    if host == "github.com":
        return f"https://github.com/{owner}/{repo}/blob/{PUBLISH_BRANCH}/{quoted}?raw=true"
    return f"https://{host}/{owner}/{repo}/raw/branch/{PUBLISH_BRANCH}/{quoted}"


def git(args, cwd, env=None, check=True, inp=None):
    r = subprocess.run(["git"] + args, cwd=cwd, env=env, input=inp, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                       universal_newlines=True)
    if check and r.returncode != 0:
        raise RuntimeError(f"git {' '.join(args)} failed: {r.stderr.strip()}")
    return r


def publish(repo_dir, remote, prefix, files, tries=5):
    """Pushes files ({name: local path}) to REMOTE's ui-annotations branch as <prefix>/<name>, on top of what is there,
    with plumbing on a temporary index (the checkout is never touched). Returns the commit pushed (or the branch's
    commit when nothing changed)."""
    for attempt in range(tries):
        have = git(["ls-remote", "--heads", remote, PUBLISH_BRANCH], repo_dir).stdout.strip()
        parent = None
        if have:
            git(["fetch", "-q", "--no-tags", remote, f"refs/heads/{PUBLISH_BRANCH}"], repo_dir)
            parent = git(["rev-parse", "FETCH_HEAD"], repo_dir).stdout.strip()
        fd, index = tempfile.mkstemp(prefix="ui-annotations-index-")
        os.close(fd)
        os.unlink(index)    # git makes it; an empty file isn't a valid index
        env = dict(os.environ, GIT_INDEX_FILE=index)
        try:
            if parent:
                git(["read-tree", parent + "^{tree}"], repo_dir, env)
            info = []
            for name in sorted(files):
                sha = git(["hash-object", "-w", "--", files[name]], repo_dir).stdout.strip()
                info.append(f"100644 {sha}\t{prefix}/{name}\n")
            git(["update-index", "--add", "--index-info"], repo_dir, env, inp="".join(info))
            tree = git(["write-tree"], repo_dir, env).stdout.strip()
        finally:
            if os.path.exists(index):
                os.unlink(index)
        if parent and git(["rev-parse", parent + "^{tree}"], repo_dir).stdout.strip() == tree:
            return parent
        msg = f"{prefix}: {len(files)} figure(s) from tools/ui_before_after.py"
        commit = git(["commit-tree", tree] + (["-p", parent] if parent else []) + ["-m", msg],
                     repo_dir).stdout.strip()
        r = git(["push", "-q", remote, f"{commit}:refs/heads/{PUBLISH_BRANCH}"], repo_dir, check=False)
        if r.returncode == 0:
            return commit
        if "non-fast-forward" not in r.stderr and "fetch first" not in r.stderr and "rejected" not in r.stderr:
            raise RuntimeError(f"push to {remote} {PUBLISH_BRANCH} failed: {r.stderr.strip()}")
        print(f"{PUBLISH_BRANCH} moved on {remote}; fetching and trying again", file=sys.stderr)
        time.sleep(1 + attempt)
    raise RuntimeError(f"couldn't push to {remote} {PUBLISH_BRANCH} after {tries} tries")


# ---------------------------------------------------------------------------------------------------- the binaries

def build_env():
    env = dict(os.environ)
    if sys.platform == "darwin" and not env.get("SDKROOT") and os.path.isdir(MAC_SDK):
        env["SDKROOT"] = MAC_SDK
    return env


def make_uisim(host_dir):
    r = subprocess.run(["make", "-s", "-C", host_dir, "uiSim"], env=build_env(), stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, universal_newlines=True)
    if r.returncode != 0:
        raise RuntimeError(f"make -C {host_dir} uiSim failed (on macOS set SDKROOT if linking fails):\n"
                           f"{r.stdout[-3000:]}")


def default_base():
    for ref in ("origin/main",):
        if git(["rev-parse", "--verify", "-q", ref + "^{commit}"], ROOT, check=False).returncode == 0:
            return git(["merge-base", "HEAD", ref], ROOT).stdout.strip(), ref
    raise RuntimeError("no origin/main to take the base from: give --base REF or --before-bin PATH")


def build_at(ref):
    """uiSim built at REF in a temporary worktree; returns the binary's path (cached in build/ by commit)."""
    sha = git(["rev-parse", "--verify", ref + "^{commit}"], ROOT).stdout.strip()
    cache = os.path.join(ROOT, DEFAULT_OUT, "bin", f"uiSim-{sha}")
    if os.path.isfile(cache):
        return cache, sha
    wt = tempfile.mkdtemp(prefix="rf-ui-before-")
    print(f"building the before uiSim at {sha[:10]} in {wt}", file=sys.stderr)
    try:
        git(["worktree", "add", "-q", "--detach", wt, sha], ROOT)
        src = os.path.join(wt, "tests", "host", "uiSim.c")
        with open(src) as f:
            code = f.read()
        if '"--texts"' not in code:
            with open(os.path.join(wt, "tests", "host", "sim", "ui_sim.h")) as f:
                if "sim_live_texts" not in f.read():
                    raise RuntimeError(f"{sha[:10]}'s simulator has no sim_live_texts: too old for this tool")
            with open(src, "w") as f:
                f.write("#define main rf_shim_main\n" + code + TEXTS_SHIM)
        make_uisim(os.path.join(wt, "tests", "host"))
        os.makedirs(os.path.dirname(cache), exist_ok=True)
        shutil.copy2(os.path.join(wt, "tests", "host", "uiSim"), cache + ".tmp")
        os.replace(cache + ".tmp", cache)
    finally:
        shutil.rmtree(wt, ignore_errors=True)
        git(["worktree", "prune"], ROOT, check=False)
    return cache, sha


def run_uisim(binary, geom, kmap, script, glare, png, where):
    args = [binary, "--geom", geom, "--map", kmap, "--script", script, "--out", png, "--scale", "1", "--texts"]
    if glare is not None:
        args += ["--glare", str(glare)]
    r = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE, universal_newlines=True, errors="replace", timeout=120)
    if r.returncode == 2 and "usage" in r.stderr:
        raise RuntimeError(f"{binary} doesn't take --texts: build the before side with --base REF instead")
    if r.returncode != 0:
        fail = [ln for ln in r.stdout.splitlines() if ln.startswith("FAIL")]
        raise RuntimeError(f"{where}: uiSim failed ({r.returncode}): {' '.join(fail) or r.stderr.strip()}")
    return parse_texts(r.stdout)


def command_line(binary_label, fig, panel, out_name):
    parts = [binary_label, "--geom", fig["geom"], "--map", panel["map"], "--script", panel["script"]]
    if panel["glare"] is not None:
        parts += ["--glare", str(panel["glare"])]
    parts += ["--out", out_name, "--scale", "1"]
    return " ".join(shlex.quote(p) if i else p for i, p in enumerate(parts))


# --------------------------------------------------------------------------------------------------------- drawing

def _font(size, bold=False):
    from PIL import ImageFont
    for path, index in (("/System/Library/Fonts/Helvetica.ttc", 1 if bold else 0),
                        ("/usr/share/fonts/truetype/dejavu/DejaVuSans%s.ttf" % ("-Bold" if bold else ""), 0),
                        ("/usr/share/fonts/dejavu/DejaVuSans%s.ttf" % ("-Bold" if bold else ""), 0),
                        ("/usr/share/fonts/truetype/liberation/LiberationSans-%s.ttf"
                         % ("Bold" if bold else "Regular"), 0)):
        if os.path.exists(path):
            return ImageFont.truetype(path, size, index=index)
    try:
        return ImageFont.load_default(size=size)
    except TypeError:   # Pillow before 10.1
        return ImageFont.load_default()


def _wrap(draw, text, font, width):
    lines, cur = [], ""
    for word in text.split():
        t = (cur + " " + word).strip()
        if not cur or draw.textlength(t, font=font) <= width:
            cur = t
        else:
            lines.append(cur)
            cur = word
    if cur:
        lines.append(cur)
    return lines


def _marker(d, x, y, n, font):
    d.ellipse((x - MARKER_R, y - MARKER_R, x + MARKER_R, y + MARKER_R), fill=MAG)
    d.text((x, y), str(n), font=font, fill=(255, 255, 255), anchor="mm")


def _hatch(img, box):
    from PIL import Image, ImageDraw
    x0, y0, x1, y1 = box
    ov = Image.new("RGBA", (x1 - x0, y1 - y0), (0, 0, 0, 0))
    od = ImageDraw.Draw(ov)
    h = y1 - y0
    for k in range(-h, x1 - x0, 18):
        od.line((k, 0, k + h, h), fill=MAG + (90,), width=3)
    region = img.crop(box).convert("RGBA")
    img.paste(Image.alpha_composite(region, ov).convert("RGB"), (x0, y0))


def draw_figure(path, fig, pairs, footer):
    """pairs: [(caption, before PNG, after PNG, before boxes, after boxes)]; boxes as boxes_for."""
    from PIL import Image, ImageDraw
    f_title, f_sub, f_cap = _font(34, True), _font(22), _font(22, True)
    f_note, f_num, f_foot = _font(21), _font(20, True), _font(17)
    s = fig["scale"]
    shots = [(Image.open(b).convert("RGB"), Image.open(a).convert("RGB")) for _, b, a, _, _ in pairs]
    sw = max(im.size[0] for pair in shots for im in pair) * s
    sh = max(im.size[1] for pair in shots for im in pair) * s
    cols = min(fig["columns"], len(pairs))
    rows = (len(pairs) + cols - 1) // cols
    pair_w = 2 * sw + GAP
    tmp = ImageDraw.Draw(Image.new("RGB", (10, 10)))
    width = max(GAP * 2 + cols * pair_w + (cols - 1) * PAIR_GAP, MIN_WIDTH,
                int(tmp.textlength(fig["title"], font=f_title)) + 2 * GAP)
    notes = []
    for n in sorted(fig["notes"]):
        for j, ln in enumerate(_wrap(tmp, fig["notes"][n], f_note, width - 2 * GAP - 50)):
            notes.append((n if j == 0 else None, ln))
    sub = _wrap(tmp, fig["summary"], f_sub, width - 2 * GAP)
    head = 30 + 46 + 30 * len(sub) + 20
    cap_h = 34          # the caption, then room for a marker on a box at the top of the screen
    row_h = cap_h + MARKER_R + 4 + sh + PAD + 24
    height = head + rows * row_h + 10 + NOTE_STEP * len(notes) + 30 + 26 + 20
    img = Image.new("RGB", (width, height), BG)
    d = ImageDraw.Draw(img)
    d.text((GAP, 30), fig["title"], font=f_title, fill=INK)
    for i, ln in enumerate(sub):
        d.text((GAP, 30 + 46 + 30 * i), ln, font=f_sub, fill=SUB)
    for i, ((cap, _, _, bb, ab), (bim, aim)) in enumerate(zip(pairs, shots)):
        r, c = divmod(i, cols)
        x = GAP + c * (pair_w + PAIR_GAP)
        cap_y = head + r * row_h
        top = cap_y + cap_h + MARKER_R + 4
        for label, im, boxes in (("BEFORE", bim, bb), ("AFTER", aim, ab)):
            w, h = im.size[0] * s, im.size[1] * s
            d.text((x, cap_y), f"{label}  {cap}", font=f_cap, fill=INK)
            big = im.resize((w, h), Image.NEAREST)
            img.paste(big, (x, top))
            for (x0, y0, x1, y1, n, hatch) in boxes:
                if hatch:
                    _hatch(img, (x + x0 * s, top + y0 * s, x + x1 * s, top + y1 * s))
            d.rectangle((x - 1, top - 1, x + w, top + h), outline=FRAME)
            for (x0, y0, x1, y1, n, hatch) in boxes:
                bx0, by0 = x + x0 * s - PAD, top + y0 * s - PAD
                bx1, by1 = x + x1 * s + PAD - 1, top + y1 * s + PAD - 1
                d.rectangle((bx0, by0, bx1, by1), outline=MAG, width=4)
                # the marker on the box's top right corner, or its top left when that is off the screen
                mx = bx1 if bx1 + MARKER_R <= x + w + PAD else bx0
                mx = max(x + MARKER_R - PAD, min(mx, x + w - MARKER_R + PAD))
                _marker(d, mx, by0, n, f_num)
            x += sw + GAP
    y = head + rows * row_h
    for n, ln in notes:
        if n is not None:
            _marker(d, GAP + MARKER_R, y + 12, n, f_num)
        d.text((GAP + 45, y), ln, font=f_note, fill=INK)
        y += NOTE_STEP
    d.text((GAP, y + 20), footer, font=f_foot, fill=SUB)
    img.save(path)


# ------------------------------------------------------------------------------------------------------------ main

def head_label():
    sha = git(["rev-parse", "--short=10", "HEAD"], ROOT).stdout.strip()
    dirty = git(["status", "--porcelain", "--untracked-files=no"], ROOT).stdout.strip()
    return f"`{sha}`" + (" with uncommitted changes" if dirty else ""), sha + ("+" if dirty else "")


def run(args):
    with open(args.spec) as f:
        try:
            spec = json.load(f)
        except ValueError as e:
            raise SpecError(f"{args.spec}: not JSON: {e}")
    figures = load_spec(spec)
    out = os.path.abspath(args.out)
    raw = os.path.join(out, "raw")
    os.makedirs(raw, exist_ok=True)

    if args.after_bin:
        after_bin = os.path.abspath(args.after_bin)
    else:
        make_uisim(os.path.join(ROOT, "tests", "host"))
        after_bin = os.path.join(ROOT, "tests", "host", "uiSim")
    after_text, after_short = head_label()
    if args.before_bin:
        before_bin = os.path.abspath(args.before_bin)
        before_text, before_short = f"`{args.before_bin}`", os.path.basename(args.before_bin)
        before_cmd = ["# before: " + args.before_bin]
        before_label = args.before_bin
    else:
        if args.base:
            ref, why = args.base, "--base"
        else:
            ref, why = default_base()
            why = f"merge base with {why}"
        before_bin, sha = build_at(ref)
        before_text, before_short = f"`{sha[:10]}` ({why})", sha[:10]
        before_cmd = [f"# before: uiSim built at {sha[:10]}",
                      f"git worktree add --detach /tmp/rf-before {sha[:10]} && make -C /tmp/rf-before/tests/host uiSim"]
        before_label = "/tmp/rf-before/tests/host/uiSim"
    after_cmd = [f"# after: uiSim built at {after_short}", "make -C tests/host uiSim"]
    footer = (f"Before: uiSim at {before_short}. After: uiSim at {after_short}. Same script both sides. "
              "Made by tools/ui_before_after.py.")

    images, commands, files = {}, {}, {}
    for fig in figures:
        pairs, bl, al = [], list(before_cmd), list(after_cmd)
        for pi, panel in enumerate(fig["panels"]):
            where = f"figure {fig['name']}, panel {pi + 1} ({panel['caption']})"
            shots = {}
            for side, binary in (("before", before_bin), ("after", after_bin)):
                png = os.path.join(raw, f"{fig['name']}_{pi + 1}_{side}.png")
                texts = run_uisim(binary, fig["geom"], panel["map"], panel["script"], panel["glare"], png, where)
                from PIL import Image
                with Image.open(png) as im:
                    size = im.size
                shots[side] = (png, boxes_for(panel, side, texts, size, where))
            bl.append(command_line(before_label, fig, panel, f"{fig['name']}_{pi + 1}_before.png"))
            al.append(command_line("tests/host/uiSim", fig, panel, f"{fig['name']}_{pi + 1}_after.png"))
            pairs.append((panel["caption"], shots["before"][0], shots["after"][0], shots["before"][1],
                          shots["after"][1]))
        path = os.path.join(out, fig["name"] + ".png")
        draw_figure(path, fig, pairs, footer)
        files[fig["name"] + ".png"] = path
        images[fig["name"]] = fig["name"] + ".png"
        commands[fig["name"]] = bl + al
        print(path)

    readability = []
    if spec.get("readability"):
        for geom in dict.fromkeys(f["geom"] for f in figures):
            lines = {}
            for side, binary in (("before", before_bin), ("after", after_bin)):
                a = [binary, "--readability", geom] + (["--pitch", str(spec["pitch"])] if spec.get("pitch") else [])
                r = subprocess.run(a, stdout=subprocess.PIPE, universal_newlines=True, errors="replace", timeout=600)
                lines[side] = [ln for ln in r.stdout.splitlines() if ln.startswith("# readability")]
                for ln in lines[side]:
                    print(f"{side}: {ln}")
            readability.append((geom, spec.get("pitch"), lines["before"], lines["after"]))

    published = False
    if args.publish:
        branch = args.branch or git(["rev-parse", "--abbrev-ref", "HEAD"], ROOT).stdout.strip()
        if not branch or branch == "HEAD":
            raise RuntimeError("HEAD is detached: give --branch NAME for the directory on ui-annotations")
        url = git(["remote", "get-url", args.publish], ROOT).stdout.strip()
        host, owner, repo = parse_remote(url)
        commit = publish(ROOT, args.publish, branch, files)
        print(f"published to {args.publish} {PUBLISH_BRANCH} at {commit[:10]}")
        for fig in figures:
            images[fig["name"]] = image_url(host, owner, repo, f"{branch}/{fig['name']}.png")
        published = True

    md = make_markdown(figures, images, {"before": before_text, "after": after_text}, commands, readability,
                       published)
    with open(os.path.join(out, "pr.md"), "w") as f:
        f.write(md)
    print(os.path.join(out, "pr.md"))
    return 0


# ------------------------------------------------------------------------------------------------------- self-test

def self_test():
    ok = 0

    def expect_error(spec, fragment):
        nonlocal ok
        try:
            load_spec(spec)
        except SpecError as e:
            assert fragment in str(e), (fragment, str(e))
            ok += 1
            return
        raise AssertionError(f"spec accepted, expected an error with {fragment!r}")

    good = {"figures": [{"name": "ux018", "title": "T", "summary": "S", "panels": [
        {"caption": "Home", "script": "ok 4 down ok wait:3000", "annotations": [
            {"n": 1, "on": "before", "text": "17", "note": "Before: the codeplug number."},
            {"n": 2, "on": "after", "text": "1", "note": "After: the position."},
            {"n": 3, "text": "1/12", "note": "Unchanged."}]},
        {"caption": "Find", "script": "1", "annotations": [
            {"n": 4, "text": "Ch 1", "match": "contains", "span": "row", "note": "First row."},
            {"n": 3, "region": "strip"}]}]}]}
    figs = load_spec(json.loads(json.dumps(good)))
    assert figs[0]["geom"] == DEFAULT_GEOM and figs[0]["scale"] == 3 and figs[0]["map"] == "K"
    assert figs[0]["notes"] == {1: "Before: the codeplug number.", 2: "After: the position.", 3: "Unchanged.",
                                4: "First row."}
    ok += 1

    def variant(fn):
        s = json.loads(json.dumps(good))
        fn(s)
        return s

    expect_error({}, "\"figures\"")
    expect_error(variant(lambda s: s["figures"][0].update(name="a b")), "\"name\"")
    expect_error(variant(lambda s: s["figures"].append(s["figures"][0])), "used twice")
    expect_error(variant(lambda s: s["figures"][0]["panels"][0]["annotations"][0].update(n=7)), "no gap")
    expect_error(variant(lambda s: s["figures"][0]["panels"][0]["annotations"][0].pop("note")), "no \"note\"")
    expect_error(variant(lambda s: s["figures"][0]["panels"][1]["annotations"][1].update(note="Other.")),
                 "two different notes")
    expect_error(variant(lambda s: s["figures"][0]["panels"][0]["annotations"][0].update(region="strip")),
                 "one of them")
    expect_error(variant(lambda s: s["figures"][0]["panels"][0]["annotations"][0].update(on="left")), "\"on\"")
    expect_error(variant(lambda s: s["figures"][0]["panels"][0]["annotations"][0].update(match="regex")), "\"match\"")
    expect_error(variant(lambda s: s["figures"][0]["panels"][1]["annotations"][1].update(region=[5, 5, 2, 9])),
                 "\"region\"")
    expect_error(variant(lambda s: s["figures"][0]["panels"][0].update(colour="red")), "unknown key")
    expect_error(variant(lambda s: s["figures"][0]["panels"][0].update(annotations=[]) or
                         s["figures"][0]["panels"][1].update(annotations=[])), "no annotation")

    # boxes against a fake screen (uiSim --texts lines)
    texts = parse_texts("presses 4\n" + "\n".join(json.dumps(t) for t in [
        {"x0": 4, "y0": 0, "x1": 52, "y1": 24, "text": "IDLE"},
        {"x0": 184, "y0": 25, "x1": 220, "y1": 43, "text": "1/12"},
        {"x0": 0, "y0": 50, "x1": 12, "y1": 74, "text": "1"},
        {"x0": 18, "y0": 43, "x1": 178, "y1": 75, "text": "2M CALLING"},
        {"x0": 1, "y0": 120, "x1": 136, "y1": 138, "text": "Ch 1 2M CALLING"},
        {"x0": 1, "y0": 144, "x1": 136, "y1": 162, "text": "Ch 11 RPT"},
        {"x0": 1, "y0": 286, "x1": 193, "y1": 310, "text": "OK Menu  * Quick"}]))
    size = (220, 310)
    ann = figs[0]["panels"][0]["annotations"]
    assert resolve(ann[1], texts, size, "t") == (0, 50, 12, 74)           # exact "1", not "1/12" or "Ch 1 ..."
    assert resolve(ann[2], texts, size, "t") == (184, 25, 220, 43)
    try:
        resolve(ann[0], texts, size, "fig x, panel 1, before")
        raise AssertionError("a missing text was accepted")
    except SpecError as e:
        assert "\"17\"" in str(e) and "panel 1, before" in str(e) and "\"2M CALLING\"" in str(e), str(e)
    row = figs[0]["panels"][1]["annotations"][0]
    try:
        resolve(row, texts, size, "t")      # "Ch 1" is in two texts
        raise AssertionError("an ambiguous text was accepted")
    except SpecError as e:
        assert "index" in str(e), str(e)
    row = dict(row, index=0)
    assert resolve(row, texts, size, "t") == (0, 120, 220, 138)
    assert resolve(dict(row, index=1, span="text"), texts, size, "t") == (1, 144, 136, 162)
    strip = figs[0]["panels"][1]["annotations"][1]
    assert resolve(strip, texts, size, "t") == (0, 0, 220, 24)
    assert resolve(dict(strip, region="hint"), texts, size, "t") == (0, 286, 220, 310)
    try:
        resolve(dict(strip, region="hint"), texts[:3], size, "t")
        raise AssertionError("a hint row was found on a screen without one")
    except SpecError as e:
        assert "hint row" in str(e)
    assert resolve(dict(strip, region=[1, 2, 3, 4]), texts, size, "t") == (1, 2, 3, 4)
    b = boxes_for(figs[0]["panels"][0], "after", texts, size, "t")
    assert [x[4] for x in b] == [2, 3], b                                  # "on": before boxes stay off the after side
    ok += 10

    # Markdown
    cmds = {"ux018": ["# before", "uiSim --geom 240x320i10x5 --script 'ok 4'"]}
    md = make_markdown(figs, {"ux018": "https://example/ux018.png"}, {"before": "`abc`", "after": "`def`"}, cmds,
                       [("240x320i10x5", 0.127,
                         ["# readability 240x320i10x5 dark: 9 texts on 2 screens; 1 low, 2 day",
                          "# readability: 9 texts on 2 screens; 1 low"],
                         ["# readability 240x320i10x5 dark: 9 texts on 2 screens; 0 low, 2 day"])], True)
    assert md.startswith(SECTION + "\n"), md
    assert "![T: before and after](https://example/ux018.png)" in md
    assert "\n1. Before: the codeplug number.\n2. After: the position.\n3. Unchanged.\n4. First row.\n" in md
    assert "<details>" in md and "uiSim --geom 240x320i10x5 --script 'ok 4'" in md
    assert "| dark | 9 texts on 2 screens; 1 low, 2 day | 9 texts on 2 screens; 0 low, 2 day |" in md
    assert "| all | 9 texts on 2 screens; 1 low | - |" in md
    assert "local files" not in md
    assert "local files" in make_markdown(figs, {"ux018": "ux018.png"}, {"before": "a", "after": "b"}, cmds, [],
                                          False)
    fig = figs[0]
    assert command_line("tests/host/uiSim", fig, dict(fig["panels"][0], glare=0.5), "x.png") == \
        ("tests/host/uiSim --geom 240x320i10x5 --map K --script 'ok 4 down ok wait:3000' --glare 0.5 --out x.png "
         "--scale 1")
    ok += 6

    # remote URLs
    for url, want in (("git@github.com:someone/RadioFoundry-fork.git", ("github.com", "someone",
                                                                             "RadioFoundry-fork")),
                      ("git@github.com:o/r", ("github.com", "o", "r")),
                      ("ssh://git@github.com/o/r.git", ("github.com", "o", "r")),
                      ("ssh://git@git.example.org:2222/o/r.git", ("git.example.org", "o", "r")),
                      ("https://github.com/o/r.git", ("github.com", "o", "r")),
                      ("https://user@github.com/o/r/", ("github.com", "o", "r")),
                      ("https://git.example.org/o/r", ("git.example.org", "o", "r"))):
        assert parse_remote(url) == want, (url, parse_remote(url))
        ok += 1
    for bad in ("/srv/git/r.git", "r"):
        try:
            parse_remote(bad)
            raise AssertionError(f"{bad} parsed")
        except ValueError:
            ok += 1
    assert image_url("github.com", "o", "r", "feature/ux x/ux018.png") == \
        "https://github.com/o/r/blob/ui-annotations/feature/ux%20x/ux018.png?raw=true"
    assert image_url("git.example.org", "o", "r", "b/f.png") == \
        "https://git.example.org/o/r/raw/branch/ui-annotations/b/f.png"
    ok += 2

    # the publish plumbing, against a scratch bare repository: two branches' directories side by side, a rerun
    # replaces a figure, a branch that moved on is fetched and built on, the checkout is never touched
    if shutil.which("git"):
        with tempfile.TemporaryDirectory() as d:
            bare, work, other = (os.path.join(d, x) for x in ("remote.git", "work", "other"))
            genv = dict(os.environ, GIT_AUTHOR_NAME="t", GIT_AUTHOR_EMAIL="t@example.org",
                        GIT_COMMITTER_NAME="t", GIT_COMMITTER_EMAIL="t@example.org")
            os.environ.update({k: genv[k] for k in ("GIT_AUTHOR_NAME", "GIT_AUTHOR_EMAIL", "GIT_COMMITTER_NAME",
                                                    "GIT_COMMITTER_EMAIL")})
            try:
                git(["init", "-q", "--bare", bare], d)
                for w in (work, other):
                    git(["init", "-q", w], d)
                    git(["remote", "add", "up", bare], w)
                png = os.path.join(d, "a.png")
                with open(png, "wb") as f:
                    f.write(b"\x89PNG one")
                c1 = publish(work, "up", "feature/a", {"x.png": png})
                c2 = publish(other, "up", "feature/b", {"y.png": png})          # on top of c1
                with open(png, "wb") as f:
                    f.write(b"\x89PNG two")
                c3 = publish(work, "up", "feature/a", {"x.png": png})          # work's last fetch is c1: built on c2
                assert publish(work, "up", "feature/a", {"x.png": png}) == c3  # nothing new: no commit
                files = git(["ls-tree", "-r", "--name-only", c3], work).stdout.split()
                assert files == ["feature/a/x.png", "feature/b/y.png"], files
                assert git(["rev-list", "--count", c3], work).stdout.strip() == "3"
                assert git(["merge-base", "--is-ancestor", c1, c3], work, check=False).returncode == 0
                blob = subprocess.run(["git", "cat-file", "blob", c3 + ":feature/a/x.png"], cwd=work,
                                      stdout=subprocess.PIPE, check=True).stdout
                assert blob == b"\x89PNG two", blob
                assert git(["status", "--porcelain"], work).stdout == ""
                assert c2 != c3
                ok += 1
            finally:
                for k in ("GIT_AUTHOR_NAME", "GIT_AUTHOR_EMAIL", "GIT_COMMITTER_NAME", "GIT_COMMITTER_EMAIL"):
                    os.environ.pop(k, None)
    print(f"ui_before_after self-test passed ({ok} checks)")
    return 0


def main():
    if sys.argv[1:] == ["--self-test"]:
        return self_test()
    ap = argparse.ArgumentParser(description="Annotated before/after figures and pr.md for a UI pull request "
                                             "(docs/ux/refining.md 7)")
    ap.add_argument("spec", help="the figures, JSON (schema in this script's header)")
    ap.add_argument("--out", default=os.path.join(ROOT, DEFAULT_OUT), help="output directory")
    side = ap.add_mutually_exclusive_group()
    side.add_argument("--base", help="build the before uiSim at this commit (default: the merge base with "
                                     "origin/main)")
    side.add_argument("--before-bin", help="a uiSim to use as before")
    ap.add_argument("--after-bin", help="a uiSim to use as after (default: tests/host/uiSim, made first)")
    ap.add_argument("--publish", metavar="REMOTE", help=f"push the figures to REMOTE's {PUBLISH_BRANCH} branch")
    ap.add_argument("--branch", help=f"the directory on {PUBLISH_BRANCH} (default: the current branch)")
    args = ap.parse_args()
    try:
        return run(args)
    except (SpecError, RuntimeError, OSError) as e:
        print(f"ui_before_after: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
