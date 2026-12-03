#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
#
# Checks that a pull request which changes what the radio draws carries annotated before/after figures in its
# description (docs/ux/refining.md 7, .github/workflows/ui-pr-evidence.yml). A UI change is any changed file under
# UI_PATHS. Its description then needs a "## UI before/after" section with at least one image, at least one numbered
# note (what a numbered box marks: what changed and why) and none of the template's placeholder text.
# tools/ui_before_after.py makes that section. A UI change that draws nothing differently (a refactor, a build
# change) may say so instead: a line "No visible change: <why>" in the section, when no gallery PNG changed.
#
#   tools/check_pr_ui_evidence.py --event EVENT.json --files FILES     CI: the body from the GitHub event, the changed
#                                                                       files one a line (gh api .../pulls/N/files)
#   tools/check_pr_ui_evidence.py --body BODY.md [--base REF]           before `gh pr create`: the changed files from
#                                                                       git diff --name-only REF...HEAD (origin/main)
#   tools/check_pr_ui_evidence.py --self-test                           (tools/ci.sh)
#
# Exit status 0 when the description passes or no figure is needed, 1 when one is missing, 2 on a bad argument.
# The description is read from a file only, never from the command line or the environment.
import argparse
import json
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# The paths a UI change touches. The first block mirrors the pull_request paths of .github/workflows/ui-gallery.yml
# (the self-test fails when they drift apart); the gallery PNGs are added.
UI_PATHS = (
    "core/ui/**",
    "core/radio/tones.c",
    "core/codeplug/codeplug_talk.c",
    "tests/host/Makefile",
    "tests/host/uiSim.c",
    "tests/host/sim/**",
    "tools/ui_gallery_compare.py",
    "tools/gen_about.py",
    "AUTHORS",
    ".github/workflows/ui-gallery.yml",
) + (
    "docs/ux/screens/**",
)
GALLERY = "docs/ux/screens/**"
HEADING = re.compile(r"^#{2,3}\s*UI before\s*/\s*after\s*$", re.I | re.M)
# The template's placeholder lines (.github/PULL_REQUEST_TEMPLATE.md): left in place, the section wasn't filled in
PLACEHOLDERS = (
    "Paste the pr.md that tools/ui_before_after.py wrote here",
)
NO_CHANGE = re.compile(r"^\s*No visible change:\s*(\S.{9,})$", re.I | re.M)
HOW = ("Make it with tools/ui_before_after.py (docs/ux/refining.md 7): write a spec of the screens and the numbered "
       "boxes, run `tools/ui_before_after.py SPEC.json --publish REMOTE` (the pull request's repository; or attach "
       "the PNGs), and paste the pr.md it writes into the description as the \"## UI before/after\" section.")


def glob_re(pattern):
    """A path glob as a regular expression: ** any path, * one path component."""
    out = ""
    i = 0
    while i < len(pattern):
        if pattern.startswith("**", i):
            out += ".*"
            i += 2
        elif pattern[i] == "*":
            out += "[^/]*"
            i += 1
        else:
            out += re.escape(pattern[i])
            i += 1
    return re.compile("^" + out + "$")


def matches(path, patterns):
    return any(glob_re(p).match(path) for p in patterns)


def ui_files(files):
    return [f for f in files if matches(f, UI_PATHS)]


def section(body):
    """The text of the "UI before/after" section (to the next heading of the same or a higher level), with HTML
    comments taken out; None when there is no such heading."""
    body = body.replace("\r\n", "\n")
    m = HEADING.search(body)
    if not m:
        return None
    level = len(m.group(0)) - len(m.group(0).lstrip("#"))
    rest = body[m.end():]
    end = re.search(r"^#{1,%d}\s" % level, rest, re.M)
    text = rest[:end.start()] if end else rest
    return re.sub(r"<!--.*?-->", "", text, flags=re.S)


def check(body, files):
    """(ok, message) for a description and the changed files."""
    ui = ui_files(files)
    if not ui:
        return True, "not a UI change: no annotated before/after needed"
    first = ", ".join(ui[:5]) + (f" and {len(ui) - 5} more" if len(ui) > 5 else "")
    why = f"This pull request changes the UI ({first}), so its description needs a \"## UI before/after\" section"
    text = section(body or "")
    if text is None:
        return False, f"{why}; there is none. {HOW}"
    missing = []
    for p in PLACEHOLDERS:
        if p.lower() in text.lower():
            missing.append(f"the template's placeholder line (\"{p}\"): replace it with the figures")
    no_change = NO_CHANGE.search(text)
    if no_change and not missing:
        gallery = [f for f in files if matches(f, (GALLERY,))]
        if gallery:
            return False, (f"{why}. It says \"No visible change\", but the pull request changes gallery screens "
                           f"({', '.join(gallery[:3])}): show them with annotated before/after figures. {HOW}")
        return True, f"UI change with no visible change: {no_change.group(1).strip()}"
    if not re.search(r"!\[[^\]]*\]\([^)\s]+[^)]*\)|<img\s[^>]*src=", text, re.I):
        missing.append("no image: add the before/after figure (Markdown ![...](url) or <img src=...>)")
    if not re.search(r"^\s*(\d+)[.)]\s+\S|^\s*\|\s*\d+\s*\|", text, re.M):
        missing.append("no numbered note: one numbered line per box (\"1. What changed and why\") or a numbered "
                       "table row")
    if missing:
        return False, f"{why}, and that section is incomplete: " + "; ".join(missing) + f". {HOW}"
    local = [u for u in re.findall(r"!\[[^\]]*\]\(([^)\s]+)", text) if not re.match(r"^https?://", u)]
    note = ""
    if local:
        note = (f" (warning: {', '.join(local)} is not a URL; publish the figures with --publish or attach them, or "
                "they won't show)")
    return True, "UI change with annotated before/after figures" + note


def body_from_event(path):
    with open(path) as f:
        ev = json.load(f)
    pr = ev.get("pull_request")
    if not isinstance(pr, dict):
        raise ValueError(f"{path} is not a pull_request event")
    return pr.get("body") or ""


def changed_files(base):
    r = subprocess.run(["git", "diff", "--name-only", f"{base}...HEAD"], cwd=ROOT, stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE, universal_newlines=True)
    if r.returncode != 0:
        raise ValueError(f"git diff {base}...HEAD failed: {r.stderr.strip()}")
    return [ln for ln in r.stdout.splitlines() if ln.strip()]


def workflow_paths():
    """The pull_request paths of ui-gallery.yml (a plain read of its list: no YAML parser needed)."""
    with open(os.path.join(ROOT, ".github", "workflows", "ui-gallery.yml")) as f:
        text = f.read()
    m = re.search(r"^  pull_request:\n    paths:\n((?:      - .*\n)+)", text, re.M)
    if not m:
        raise AssertionError("no pull_request paths in ui-gallery.yml")
    return [ln.split("- ", 1)[1].strip().strip("\"'") for ln in m.group(1).splitlines()]


def self_test():
    n = 0
    assert list(UI_PATHS[:-1]) == workflow_paths(), \
        "UI_PATHS no longer mirrors ui-gallery.yml's pull_request paths: update one of them"
    n += 1
    assert matches("core/ui/ui_screens.c", UI_PATHS) and matches("core/ui/lang/fr.po", UI_PATHS)
    assert matches("docs/ux/screens/240x320/home.png", UI_PATHS) and matches("AUTHORS", UI_PATHS)
    assert not matches("core/uix.c", UI_PATHS) and not matches("docs/ux/refining.md", UI_PATHS)
    assert not matches("tests/host/uiSimX.c", UI_PATHS) and not matches("core/radio/tones.h", UI_PATHS)
    assert glob_re("a/*.c").match("a/b.c") and not glob_re("a/*.c").match("a/b/c.c")
    n += 5

    ui = ["core/ui/ui_screens.c"]
    good = ("## What and why\n\nThings.\n\n## UI before/after\n\nMade with the tool.\n\n### UX-018\n\n"
            "![UX-018: before and after](https://github.com/o/r/blob/ui-annotations/b/ux018.png?raw=true)\n\n"
            "1. Before: the codeplug number.\n2. After: the position.\n\n## Testing\n\nyes\n")
    ok, msg = check(good, ui)
    assert ok and "warning" not in msg, msg
    ok, msg = check(good.replace("## UI before/after", "## ui Before / After"), ui)
    assert ok, msg
    ok, msg = check("", ["docs/ux/refining.md", "tools/x.py"])
    assert ok and "not a UI change" in msg, msg
    ok, msg = check("", ui)
    assert not ok and "there is none" in msg and "tools/ui_before_after.py" in msg and "core/ui/ui_screens.c" in msg
    ok, msg = check(None, ui)
    assert not ok
    n += 5
    # an image or a note only in another section, or in a comment, doesn't count
    ok, msg = check("## UI before/after\n\n<!-- ![x](https://e/x.png)\n1. note -->\n\n## Testing\n\n"
                    "![x](https://e/x.png)\n\n1. note\n", ui)
    assert not ok and "no image" in msg and "no numbered note" in msg, msg
    ok, msg = check("## UI before/after\n\n![x](https://e/x.png)\n\n- a note\n", ui)
    assert not ok and "no numbered note" in msg and "no image" not in msg, msg
    ok, msg = check("## UI before/after\n\n<img width=\"600\" src=\"https://e/x.png\">\n\n| 1 | the box |\n", ui)
    assert ok, msg
    ok, msg = check("## UI before/after\n\n<!-- how to -->\n\n_Paste the pr.md that tools/ui_before_after.py wrote "
                    "here._\n\n## Checklist\n", ui)
    assert not ok and "placeholder" in msg, msg
    with open(os.path.join(ROOT, ".github", "PULL_REQUEST_TEMPLATE.md")) as f:
        template = f.read()
    ok, msg = check(template, ui)                       # the template as it comes fails, and says why
    assert not ok and "placeholder" in msg and "no image" in msg, msg
    ok, msg = check(template, ["docs/dev/ci.md"])
    assert ok, msg
    ok, msg = check(good + "\n" + PLACEHOLDERS[0] + "\n", ui)       # after the next heading: not the section's
    assert ok, msg
    ok, msg = check(good.replace("## Testing", "### Later") + PLACEHOLDERS[0], ui)   # a subheading: still in it
    assert not ok and "placeholder" in msg, msg
    ok, msg = check("## UI before/after\n\n![x](ux018.png)\n\n1. a\n", ui)
    assert ok and "warning" in msg, msg
    n += 9
    nochange = "## UI before/after\n\nNo visible change: moves a helper between files; the gallery is the same.\n"
    ok, msg = check(nochange, ["tests/host/Makefile"])
    assert ok and "no visible change" in msg, msg
    ok, msg = check(nochange, ["tests/host/Makefile", "docs/ux/screens/128x64/home.png"])
    assert not ok and "gallery" in msg, msg
    ok, msg = check("## UI before/after\n\nNo visible change: no\n", ["tests/host/Makefile"])
    assert not ok, msg
    n += 3

    with tempfile.TemporaryDirectory() as d:
        ev = os.path.join(d, "event.json")
        with open(ev, "w") as f:
            json.dump({"action": "edited", "pull_request": {"number": 1, "body": good}}, f)
        assert body_from_event(ev) == good
        with open(ev, "w") as f:
            json.dump({"pull_request": {"number": 1, "body": None}}, f)
        assert body_from_event(ev) == ""
        with open(ev, "w") as f:
            json.dump({"push": {}}, f)
        try:
            body_from_event(ev)
            raise AssertionError("a push event was accepted")
        except ValueError:
            pass
        n += 3
    print(f"check_pr_ui_evidence self-test passed ({n} checks)")
    return 0


def main():
    if sys.argv[1:] == ["--self-test"]:
        return self_test()
    ap = argparse.ArgumentParser(description="Check that a UI pull request's description has annotated before/after "
                                             "figures (docs/ux/refining.md 7)")
    src = ap.add_mutually_exclusive_group(required=True)
    src.add_argument("--event", help="GitHub event JSON (GITHUB_EVENT_PATH): the description is read from it")
    src.add_argument("--body", help="a file with the description")
    ap.add_argument("--files", help="with --event: the changed files, one a line")
    ap.add_argument("--base", default="origin/main", help="with --body: the changed files are REF...HEAD")
    args = ap.parse_args()
    try:
        if args.event:
            if not args.files:
                ap.error("--event needs --files")
            body = body_from_event(args.event)
            with open(args.files) as f:
                files = [ln.strip() for ln in f if ln.strip()]
        else:
            with open(args.body) as f:
                body = f.read()
            files = changed_files(args.base)
    except (OSError, ValueError) as e:
        print(f"check_pr_ui_evidence: {e}", file=sys.stderr)
        return 2
    ok, msg = check(body, files)
    if ok:
        print(msg)
        return 0
    if os.environ.get("GITHUB_ACTIONS") == "true":
        print(f"::error title=UI before/after missing::{msg}")
    else:
        print(f"check_pr_ui_evidence: {msg}", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
