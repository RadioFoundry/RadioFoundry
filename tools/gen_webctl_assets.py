#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Write the web control page's per-radio files (CONFIG_NET_WEBCTL, docs/spec/tcp-services.md 5.1; run by make).

    gen_webctl_assets.py BOARD OUT_DIR [--no-mic]
    gen_webctl_assets.py --self-test

OUT_DIR/keys.json maps each key's name to its bit: the board's KEY_* enum (key_header: boards/BOARD/BOARD.h, else the
header of a board family directory its BOARD_DIRS builds), in order from 0, named in lower case without KEY_
("fn_left": 16). OUT_DIR/radio.svg is the radio's drawing,
site/static/img/radios/src/BOARD.svg, whose key-<name>, encoder and led ids the page makes clickable
(docs/dev/website.md "Radio images"); a radio without one gets no radio.svg and the page draws its keys as buttons.
OUT_DIR/mic.svg is its hand microphone, site/static/img/radios/src/BOARD-mic.svg, when it has a drawing of one; the
page shows it below the radio.
With --no-mic (CONFIG_NET_WEBCTL_MIC off) OUT_DIR/index.html is core/net/webctl_assets/index.html without the parts for
the computer's microphone, each between a <mic> and a </mic> comment; the build uses it in place of the source page.
A file is rewritten only when its content changes. The script prints the files' paths, for make: a $(wildcard) of a
directory made while make reads the Makefile can miss them.
"""
import json
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ENUM = re.compile(r"enum\s*\{([^}]*\bKEY_COUNT\b[^}]*)\}", re.S)
PAGE = os.path.join(ROOT, "core", "net", "webctl_assets", "index.html")
MIC_BEGIN, MIC_END = r"(?:<!--<mic>-->|/\*<mic>\*/)", r"(?:<!--</mic>-->|/\*</mic>\*/)"
MIC = re.compile(MIC_BEGIN + r"(.*?)" + MIC_END + r"\n?", re.S)


def key_bits(header):
    """{name: bit} from the header's enum that ends in KEY_COUNT."""
    with open(header, encoding="utf-8") as f:
        text = re.sub(r"//[^\n]*|/\*.*?\*/", "", f.read(), flags=re.S)
    m = ENUM.search(text)
    if m is None:
        raise SystemExit("%s: no enum with KEY_COUNT" % header)
    names = [n.strip() for n in m.group(1).split(",") if n.strip()]
    if any("=" in n for n in names):
        raise SystemExit("%s: the key enum must count from 0 without values" % header)
    return {n[4:].lower(): i for i, n in enumerate(names) if n.startswith("KEY_") and n != "KEY_COUNT"}


def key_header(board):
    """The header with the board's key enum: boards/BOARD/BOARD.h, else the first header that has one in the board's
    directory or in a boards/<family> directory its board.mk lists in BOARD_DIRS (boards/uv380_family/uvf.h)."""
    own = os.path.join(ROOT, "boards", board, board + ".h")
    if os.path.exists(own):
        return own
    dirs = [os.path.join("boards", board)]
    try:
        with open(os.path.join(ROOT, "boards", board, "board.mk"), encoding="utf-8") as f:
            mk = f.read().replace("\\\n", " ")
        for m in re.finditer(r"(?m)^\s*BOARD_DIRS\s*[:+]?=(.*)$", mk):
            dirs += [d.strip("/") for d in m.group(1).split() if re.fullmatch(r"boards/[\w-]+/?", d)]
        # a board built on another board's sources (include boards/<other>/board.mk) shares its headers
        dirs += re.findall(r"(?m)^\s*include\s+(boards/[\w-]+)/board\.mk\s*$", mk)
    except OSError:
        pass
    for d in dirs:
        full = os.path.join(ROOT, d)
        for f in sorted(os.listdir(full)) if os.path.isdir(full) else ():
            if f.endswith(".h"):
                with open(os.path.join(full, f), encoding="utf-8") as fh:
                    if ENUM.search(re.sub(r"//[^\n]*|/\*.*?\*/", "", fh.read(), flags=re.S)):
                        return os.path.join(full, f)
    raise SystemExit("boards/%s: no header with the key enum (an enum ending in KEY_COUNT)" % board)


def write(path, data):
    try:
        with open(path, "rb") as f:
            if f.read() == data:
                return False
    except OSError:
        pass
    with open(path, "wb") as f:
        f.write(data)
    return True


def without_mic(page):
    """The page without its microphone parts."""
    out = MIC.sub("", page)
    if out == page or re.search(MIC_BEGIN + "|" + MIC_END, out) or re.search(MIC_BEGIN, "".join(MIC.findall(page))):
        raise SystemExit("%s: the <mic> and </mic> comments don't pair up" % PAGE)
    return out


def self_test():
    """No name the microphone parts of the page define is used outside them, what is left still parses, and the comments
    pair up."""
    from gen_http_assets import minify, parses
    with open(PAGE, encoding="utf-8") as f:
        page = f.read()
    parts = "\n".join(MIC.findall(page))
    rest = minify(PAGE, without_mic(page).encode("utf-8")).decode("utf-8")    # as served: no comments
    names = set(re.findall(r"\bid=(\w+)", parts)) | set(re.findall(r"^(?:async )?(?:function|const) (\w+)", parts, re.M))
    for decl in re.findall(r"^let (.*);$", parts, re.M):
        names |= set(re.findall(r"(?:^|, )(\w+)(?= =|,|$)", decl))
    names.discard("mic")    # the radio's hand microphone has that name too: its drawing, its keys, the page's class
    if not {"mdev", "micKey", "micText", "testing", "keyed", "mpeak"} <= names:
        raise SystemExit("%s: the microphone parts' names weren't found: %s" % (PAGE, sorted(names)))
    left = sorted(n for n in names if re.search(r"\b%s\b" % n, rest))
    if left or "$('mic')" in rest:
        raise SystemExit("%s: used outside the microphone parts: %s" % (PAGE, " ".join(left) or "$('mic')"))
    if parses(PAGE, rest.encode("utf-8")):
        raise SystemExit(1)
    for bad in ("a /*<mic>*/ b", "a /*</mic>*/ b", "/*<mic>*/ a /*<mic>*/ b /*</mic>*/", "no parts"):
        try:
            without_mic(bad)
        except SystemExit:
            continue
        raise SystemExit("taken without a word: %s" % bad)
    assert without_mic("a<!--<mic>-->b<!--</mic>-->c/*<mic>*/d/*</mic>*/e") == "ace"
    print("gen_webctl_assets: %d names of the microphone parts, none used outside them" % len(names))


def main():
    if sys.argv[1:] == ["--self-test"]:
        return self_test()
    args = [a for a in sys.argv[1:] if a != "--no-mic"]
    if len(args) != 2:
        raise SystemExit(__doc__)
    board, out = args
    keys = key_bits(key_header(board))
    os.makedirs(out, exist_ok=True)
    files = [os.path.join(out, "keys.json")]
    write(files[0], json.dumps(keys, separators=(",", ":")).encode())
    for src, name in ((board + ".svg", "radio.svg"), (board + "-mic.svg", "mic.svg")):
        svg = os.path.join(ROOT, "site", "static", "img", "radios", "src", src)
        dst = os.path.join(out, name)
        if os.path.exists(svg):
            with open(svg, "rb") as f:
                write(dst, f.read())
            files.append(dst)
        elif os.path.exists(dst):
            os.remove(dst)
    if "--no-mic" in sys.argv[1:]:
        with open(PAGE, encoding="utf-8") as f:
            files.append(os.path.join(out, "index.html"))
            write(files[-1], without_mic(f.read()).encode("utf-8"))
    print(" ".join(files))


if __name__ == "__main__":
    main()
