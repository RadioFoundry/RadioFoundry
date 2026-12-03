#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Check that the UI's draw code names color tokens, never colors (docs/ux/visual-language.md 2).

    tools/check_ui_tokens.py              check core/ui/*.c and core/ui/*.h
    tools/check_ui_tokens.py --self-test  check the checker on sources made up for it

RGB565(...) may appear only where a color is defined, not where one is used:
  - core/ui/ui_screens.c: the bodies of ui_theme_set and accent_apply (the themes and highlight colors), the NIGHT_R*
    defines, and the declarations at file level in its "--- boot splash ---" section (the mark's brand colors);
  - core/ui/ui_gps.c: the body of sys_color (the constellation colors of the sky view, data, not meanings);
  - core/ui/gfx.h: the RGB565 macro itself and GFX_PAPER / GFX_INK.
The places are named by function, define and section marker, so they move with the code. Comments and strings don't
count. Exit status 0 when every use is in an allowed place, 1 otherwise (each one listed as file:line).
"""
import fnmatch
import glob
import os
import re
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))

# path: functions whose bodies may define colors, defines (fnmatch patterns) that may, sections (the words of a
# "// --- words ---" marker) whose file-level declarations may
ALLOW = {
    "core/ui/ui_screens.c": {"functions": ("ui_theme_set", "accent_apply"), "defines": ("NIGHT_R*",),
                             "sections": ("boot splash",)},
    "core/ui/ui_gps.c": {"functions": ("sys_color",)},
    "core/ui/gfx.h": {"defines": ("RGB565", "GFX_PAPER", "GFX_INK")},
}

USE = re.compile(r"\bRGB565\s*\(")
SECTION = re.compile(r"^\s*//\s*---\s*(.*?)\s*---\s*$")
DEFINE = re.compile(r"^\s*#\s*define\s+([A-Za-z_]\w*)")
TOKEN = re.compile(r"[A-Za-z_]\w*|[(){};=]")


def strip_comments(text):
    """The text with comments, strings and character literals blanked (newlines kept, so lines still count)."""
    out = []
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if text.startswith("//", i):
            j = text.find("\n", i)
            j = n if j < 0 else j
        elif text.startswith("/*", i):
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
        elif c in "\"'":
            j = i + 1
            while j < n and text[j] != c and text[j] != "\n":
                j += 2 if text[j] == "\\" else 1
            j = min(j + 1, n)
        else:
            out.append(c)
            i += 1
            continue
        out.append(re.sub(r"[^\n]", " ", text[i:j]))
        i = j
    return "".join(out)


def preprocessor(code):
    """The define name of each line that is part of a preprocessor directive (None for other directives), and the
    code with those lines blanked, so their braces don't count."""
    lines = code.split("\n")
    names = {}
    k = 0
    while k < len(lines):
        if lines[k].lstrip().startswith("#"):
            m = DEFINE.match(lines[k])
            name = m.group(1) if m else None
            while True:
                names[k + 1] = name
                more = lines[k].rstrip().endswith("\\")
                lines[k] = " " * len(lines[k])
                k += 1
                if not more or k >= len(lines):
                    break
        else:
            k += 1
    return names, "\n".join(lines)


def owners(code):
    """For each offset of an RGB565( use: (line, the function whose body holds it, or None at file level)."""
    found = []
    depth = paren = 0
    func = candidate = prev_ident = None
    assign = False
    for m in TOKEN.finditer(code):
        t = m.group(0)
        if t == "(":
            if depth == 0 and paren == 0 and prev_ident is not None:
                candidate = prev_ident
            paren += 1
        elif t == ")":
            paren = max(paren - 1, 0)
        elif t == "{":
            if depth == 0:
                func = candidate if not assign else None
            depth += 1
        elif t == "}":
            depth = max(depth - 1, 0)
            if depth == 0:
                func = candidate = None
                assign = False
        elif t == ";" and depth == 0:
            candidate = None
            assign = False
        elif t == "=" and depth == 0 and paren == 0:
            assign = True
        if t == "RGB565" and USE.match(code, m.start()):
            found.append((code.count("\n", 0, m.start()) + 1, func if depth > 0 else None))
        prev_ident = t if t[0].isalpha() or t[0] == "_" else None
    return found


def sections(text, words):
    """Line ranges (first, last) of the sections whose marker has these words: to the next marker or the end."""
    lines = text.split("\n")
    out = []
    for k, line in enumerate(lines):
        m = SECTION.match(line)
        if m and m.group(1) in words:
            end = len(lines)
            for j in range(k + 1, len(lines)):
                if SECTION.match(lines[j]):
                    end = j
                    break
            out.append((k + 1, end))
    return out


def check_text(rel, text):
    """The uses of RGB565( in one file outside its allowed places, as (line, why) pairs; and the uses counted."""
    allow = ALLOW.get(rel, {})
    code = strip_comments(text)
    names, code = preprocessor(code)
    ranges = sections(text, allow.get("sections", ()))
    bad = []
    count = 0
    # uses on preprocessor lines: allowed in a listed define
    for k, line in enumerate(strip_comments(text).split("\n"), 1):
        if k in names:
            for _ in USE.finditer(line):
                count += 1
                name = names[k]
                if name is None or not any(fnmatch.fnmatchcase(name, p) for p in allow.get("defines", ())):
                    bad.append((k, "in #define %s" % name if name else "in a preprocessor line"))
    for line, func in owners(code):
        count += 1
        if func is not None:
            if func not in allow.get("functions", ()):
                bad.append((line, "in %s()" % func))
        elif not any(a <= line <= b for a, b in ranges):
            bad.append((line, "at file level"))
    return sorted(bad), count


def check(root=ROOT):
    files = sorted(glob.glob(os.path.join(root, "core", "ui", "*.c")) + glob.glob(os.path.join(root, "core", "ui", "*.h")))
    fails = []
    uses = 0
    for path in files:
        rel = os.path.relpath(path, root).replace(os.sep, "/")
        with open(path, encoding="utf-8", errors="replace") as f:
            bad, count = check_text(rel, f.read())
        uses += count
        fails += ["%s:%d: RGB565() %s: draw code names a ui_col token (docs/ux/visual-language.md 2)" % (rel, ln, why)
                  for ln, why in bad]
    for line in fails:
        print(line)
    print("check_ui_tokens: %d files, %d RGB565() uses, %d outside the theme, splash, sky view and gfx.h places"
          % (len(files), uses, len(fails)))
    return 1 if fails else 0


SAMPLE_SCREENS = """\
// a comment with RGB565(1, 2, 3) doesn't count
#define NIGHT_R4\tRGB565(255, 0, 0)
#define OTHER\tRGB565(1, 1, 1)
static void accent_apply(void)
{
\tstatic const color_t acc[2] = { RGB565(1, 2, 3), RGB565(4, 5, 6) };
\tif (x) {
\t\tc = RGB565(255, 255, 255);
\t}
}
void ui_theme_set(uint8_t theme)
{
\tui_col.bg = RGB565(0, 0, 0);
\tconst char *s = "RGB565(9, 9, 9)";
}
static void draw_home(void)
{
\tgfx_fill(0, 0, 1, 1, RGB565(8, 8, 8));
}
// --- boot splash ---
static const color_t ORANGE = RGB565(242, 96, 31),
\tSKY = RGB565(203, 74, 24);
static void splash(void)
{
\tgfx_clear(RGB565(1, 1, 1));
}
// --- next ---
static const color_t STRAY = RGB565(1, 2, 3);
"""


def self_test():
    fails = []

    def expect(what, got, want):
        if got != want:
            fails.append("%s: got %r, want %r" % (what, got, want))
        else:
            print("ok %s" % what)

    bad, count = check_text("core/ui/ui_screens.c", SAMPLE_SCREENS)
    expect("uses counted, comments and strings left out", count, 11)
    expect("only the uses outside the allowed places", [ln for ln, _ in bad], [3, 18, 25, 28])
    expect("the reasons", [why for _, why in bad],
           ["in #define OTHER", "in draw_home()", "in splash()", "at file level"])
    bad, _ = check_text("core/ui/ui_other.c", SAMPLE_SCREENS)
    expect("another file has no allowed places", len(bad), 11)
    bad, count = check_text("core/ui/gfx.h", "#define RGB565(r, g, b)\t((color_t)(r))\n#define GFX_INK\tRGB565(1, 2, 3)\n"
                                             "#define LONG\t\\\n\tRGB565(1, 2, 3)\n")
    expect("gfx.h defines, a continued define", (count, bad), (3, [(4, "in #define LONG")]))
    bad, _ = check_text("core/ui/ui_gps.c", "static color_t sys_color(uint8_t s)\n{\n\tstatic const color_t d[1] = {\n"
                                            "\t\tRGB565(1, 2, 3),\n\t};\n\treturn d[s];\n}\n")
    expect("a table in an allowed function", bad, [])
    print("check_ui_tokens self-test %s (%d failure%s)" % ("PASSED" if not fails else "FAILED", len(fails),
                                                          "" if len(fails) == 1 else "s"))
    for f in fails:
        print("FAIL " + f)
    return 1 if fails else 0


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    if argv == ["--self-test"]:
        return self_test()
    if argv:
        print(__doc__.strip())
        return 2
    return check()


if __name__ == "__main__":
    sys.exit(main())
