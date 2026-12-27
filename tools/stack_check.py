#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Static worst-case stack depth of every FreeRTOS task in a firmware build (docs/dev/stack-check.md).

The firmware is compiled with GCC's -fcallgraph-info=su: next to each object (or the LTO partition, next to the .elf)
a .ci file holds the functions, their frame sizes and their direct calls. This tool merges them into one call graph,
finds the tasks in the compiled sources (xTaskCreate and RTOS_TASK calls, the stack size evaluated by the compiler's preprocessor)
and follows the deepest call chain from each task's entry function:

  need = deepest chain (sum of frames) + port overhead (what the RTOS port saves on a task stack) + margin

It fails when the need exceeds the task's stack. A platform whose interrupts run one at a time on a stack of their
own (--irq-stack, or --irq-stack-symbols for its ends in the ELF) names the function that installs a handler (--irq-register): every function passed to it is a root,
and the deepest of them plus the margin must fit that stack. A platform whose start-up code (main() until the scheduler
runs) has a stack of a fixed size names its ends in the ELF (--startup-stack-symbols): main() is then a root too, with
the port overhead (a fault's frame) and the margin. Calls through function pointers are resolved from the sources: a
function stored into a struct field (a designated or positional initializer, an assignment) is a target of the calls
through that field of that struct type; a function stored into a variable or passed as an argument is a target of
the calls through that variable or parameter. What the sources can't show comes from tools/stack_check_edges.txt.
Unresolved calls, recursion (each cycle counted once) and library functions without a call graph are reported.

  make BOARD=<radio> stack-check         (the Makefile passes the build's compiler, flags and port overhead)
  tools/stack_check.py --build build/dm1701 --cc arm-none-eabi-gcc --cflags "..." --overhead 208
  tools/stack_check.py --self-test
"""
import argparse
import bisect
import concurrent.futures
import hashlib
import io
import multiprocessing
import os
import pickle
import re
import shlex
import subprocess
import sys
import tempfile
import threading

INDIRECT = "__indirect_call"
STR = r'"((?:[^"\\]|\\.)*)"'
FIELD_RE = re.compile(r'(\w+)\s*:\s*' + STR)
FRAME_RE = re.compile(r'^(\d+) bytes \(([\w,]+)\)$')
LOC_RE = re.compile(r'^(.*):(\d+):(\d+)$')
# An LTO partition's prefix: a temporary file's (/tmp/ccXXXXXX.ltrans3.o:), or the incremental cache's
# (build/x/lto-cache/ltrans0003.o:)
LTRANS_RE = re.compile(r'^.*[./]ltrans\d+\.o:')
IDENT = r'[A-Za-z_]\w*'
# Member types that hold a number, never a function: stores into such a member are not followed as pointers
SCALAR_TYPES = {"bool", "char", "int", "unsigned", "short", "long", "float", "double", "int8_t", "uint8_t", "int16_t",
                "uint16_t", "int32_t", "uint32_t", "int64_t", "uint64_t", "size_t"}
# A task's creation: FreeRTOS' calls, or core/app/rtos_static.h's RTOS_TASK (the same first three arguments)
TASK_RE = re.compile(r'\b(?:xTaskCreate(?:Static)?|RTOS_TASK)\s*\(\s*&?\s*(' + IDENT + r')\s*,\s*("(?:[^"\\]|\\.)*"|[^,]+?)\s*,\s*'
                     r'([^,]+?)\s*,')
# The callee of a call expression: a name, then members and subscripts, maybe as (*p)
SUBSCRIPT = r'\[(?:[^\[\]]|\[[^\[\]]*\])*\]'		# [i], and one subscript inside: tab[st[i].scr]
CHAIN = IDENT + r'(?:\s*(?:\.|->)\s*' + IDENT + r'|\s*' + SUBSCRIPT + r')*'
CALLEE_RE = re.compile(r'\(?\s*\*?\s*(' + CHAIN + r')\s*\)?\s*\(')
CALLBASE_RE = re.compile(r'\(?\s*(' + IDENT + r')\s*\([^()]*\)\s*\)?\s*(?:\.|->)\s*(' + CHAIN + r')\s*\(')
COMPOUND_RE = re.compile(r'\(\s*(?:const\s+)?(?:struct\s+)?(' + IDENT + r')\s*\)\s*\{')
ASSIGN_RE = re.compile(r'(?<![\w.>\]])(' + CHAIN + r')\s*=(?!=)\s*([^;{}]+?)\s*;')
ASSIGN_LHS_RE = re.compile(r'(?<![\w.>\]])(' + CHAIN + r')\s*\Z')	# the chain that ends where a string does
ASSIGN_EQ_RE = re.compile(r'[\w\]]\s*(=)(?!=)')				# an = a chain can end before


def assignments(t):
    """ASSIGN_RE.finditer(t), without trying the pattern at every identifier: from each = a chain can end before, to the
    leftmost start of that chain, where the pattern itself decides. An = whose statement meets a brace before its ;
    can't end one (in a long enum, the pattern would scan to its end from every member). An = inside brackets can
    belong to a chain that starts before them (tab[i = 1].x = 2): there the plain search decides"""
    pos = depth_at = depth = 0
    nxt = {c: -1 for c in ";{}"}
    for q in ASSIGN_EQ_RE.finditer(t):
        e = q.start(1)
        if e < pos:
            continue
        for c in nxt:
            if nxt[c] < e:
                nxt[c] = t.find(c, e)
        semi = nxt[";"]
        if semi < 0 or any(0 <= nxt[c] < semi for c in "{}"):
            continue
        depth += t.count("[", depth_at, e) - t.count("]", depth_at, e)
        depth_at = e
        if depth > 0:
            m = ASSIGN_RE.search(t, pos)
            if m is None:
                return
            yield m
            pos = m.end()
            continue
        w = max(pos, e - 400)
        lhs = ASSIGN_LHS_RE.search(t, w, e)
        if lhs is not None and lhs.start() == w and w > pos:
            lhs = ASSIGN_LHS_RE.search(t, pos, e)
        if lhs is None:
            continue
        m = ASSIGN_RE.match(t, lhs.start())
        if m is not None:
            yield m
            pos = m.end()
DECL_FNPTR_RE = re.compile(r'\(\s*\*\s*(' + IDENT + r')\s*\)\s*\([^()]*\)\s*=\s*([^;{}]+?)\s*[;,]')
CALL_RE = re.compile(r'\b(' + IDENT + r')\s*\(')
# A declaration: type, qualifiers, pointers, the name, array bounds (ident_type)
DECL_RE = re.compile(r"\b(?:struct\s+|union\s+)?(" + IDENT + r")\s+(?:const\s+|volatile\s+)*(?:\*\s*(?:const\s+)?)*(" +
                     IDENT + r")\s*(?:\[[^\]]*\]\s*)*[;=,)]")
# The next name in a declaration's list, after its comma
LIST_RE = re.compile(r"\s*(?:\*\s*(?:const\s+)?)*(" + IDENT + r")\s*(?:\[[^\]]*\]\s*)*[;=,)]")
VIA_RE = re.compile(r"(" + CHAIN + r")\s*\($")	# the chain a call is made through: aud->start(
ATOMIC_STORE_RE = re.compile(r'__atomic_store_n\s*\(\s*&?\s*\(?\s*(' + CHAIN + r')\s*\)?\s*,\s*([^,]+?)\s*,')
DEFINE_RE = re.compile(r'^[ \t]*#[ \t]*define[ \t]+(' + IDENT + r')(\([^)]*\))?[ \t]*(.*)$', re.M)
KEYWORDS = {"if", "while", "for", "switch", "return", "sizeof", "do", "else", "case", "goto", "typeof", "__typeof__",
            "_Static_assert", "__attribute__", "__asm__", "asm", "alignof", "_Alignof", "offsetof", "defined"}
QUALIFIERS = {"const", "volatile", "struct", "union", "enum", "unsigned", "signed", "register", "restrict", "static",
              "extern", "inline", "__restrict", "__inline", "__volatile__"}

DEFAULT_LIB_BYTES = 64


# ── the call graph ───────────────────────────────────────────────────────────

class Func:
    __slots__ = ("title", "name", "file", "line", "frame", "qual")

    def __init__(self, title, name, file, line, frame, qual):
        self.title, self.name, self.file, self.line, self.frame, self.qual = title, name, file, line, frame, qual


def base_name(name):
    """foo.constprop.0 / foo.lto_priv.0 / foo.isra.0 / foo.part.0 -> foo"""
    return name.split(".", 1)[0]


def lto_clone(title):
    """A title without its LTO partition and .lto_priv suffixes: /tmp/x.ltrans3.o:foo.part.0.lto_priv.0 is
    foo.part.0, board_has_battery.lto_priv.1.lto_priv.0 is board_has_battery"""
    return re.sub(r"(\.lto_priv\.\d+)+$", "", LTRANS_RE.sub("", title))


def parse_label(label):
    """A node label: name, then file:line:col, then 'N bytes (static|dynamic|dynamic,bounded)' when defined here"""
    parts = label.replace("\\n", "\n").split("\n")
    name = base_name(parts[0])
    if name.startswith("__builtin_"):
        name = name[len("__builtin_"):]
    file = line = frame = qual = None
    for p in parts[1:]:
        m = FRAME_RE.match(p)
        if m:
            frame, qual = int(m.group(1)), m.group(2)
            continue
        m = LOC_RE.match(p)
        if m:
            file, line = m.group(1), int(m.group(2))
    return name, file, line, frame, qual


def parse_ci(text, funcs, edges):
    """Add one .ci (VCG) file's nodes and edges. funcs: title -> Func, edges: title -> [(target title, call site)]"""
    # gcc names a source by the path it was given, the shared copy's for one read from RFOUNDRY_THIRD_PARTY: back to
    # its tree name, in function locations and call sites alike
    if SHARED_TP:
        text = text.replace(SHARED_TP + "/", "third_party/")
    for line in text.splitlines():
        line = line.strip()
        kind = line.split(":", 1)[0]
        if kind not in ("node", "edge"):
            continue
        f = dict(FIELD_RE.findall(line))
        if kind == "node":
            title = f.get("title")
            if title is None or title == INDIRECT:
                continue
            name, file, lno, frame, qual = parse_label(f.get("label", title))
            old = funcs.get(title)
            # a declaration (no frame) never replaces a definition seen in another file
            if old is None or (old.frame is None and frame is not None):
                funcs[title] = Func(title, name, file, lno, frame, qual)
        else:
            src, dst = f.get("sourcename"), f.get("targetname")
            if src is not None and dst is not None:
                edges.setdefault(src, []).append((dst, f.get("label")))


LTRANS_TMP_RE = re.compile(r'[^"\s]*cc[A-Za-z0-9]{6}\.ltrans')
LTRANS_TMP_NAME_RE = re.compile(r'cc[A-Za-z0-9]{6}\.ltrans')	# found much faster than the whole prefix


def read_ci_dir(build):
    """The call graph files of a build, and a digest of what they say (part of the inputs' key, run). In name order,
    directories too: the first definition of a title wins and the edge order sets where a cycle is cut, so a file
    system's own order (APFS and ext4 differ) would change the figures"""
    texts = []
    h = hashlib.sha256()
    for root, dirs, files in os.walk(build):
        dirs.sort()
        for fn in sorted(files):
            if fn.endswith(".ci"):
                with open(os.path.join(root, fn), encoding="utf-8", errors="replace") as fh:
                    text = fh.read()
                texts.append(text)
                # LTO names its partitions after a temporary file, another one at each link. A file without functions
                # (one that holds only data) adds nothing to the search
                if "node:" in text or "edge:" in text:
                    if LTRANS_TMP_NAME_RE.search(text):
                        text = LTRANS_TMP_RE.sub("ltrans", text)
                    h.update(("%s\0%s\0" % (os.path.relpath(os.path.join(root, fn), build), text)).encode())
    return texts, h.hexdigest()


class Graph:
    def __init__(self):
        self.funcs = {}
        self.edges = {}
        self.by_name = {}		# source name -> [titles of definitions]

    def load_dir(self, build):
        texts, self.digest = read_ci_dir(build)
        self.load(texts)
        return len(texts)

    def load(self, texts):
        for text in texts:
            parse_ci(text, self.funcs, self.edges)
        self.index()

    def index(self):
        self.by_name = {}
        for t, f in self.funcs.items():
            if f.frame is not None:
                self.by_name.setdefault(f.name, []).append(t)
        # LTO: a partition may name a function another partition defines with its own prefix
        # ("/tmp/x.ltrans0.o:foo.lto_priv.0" for "/tmp/x.ltrans3.o:foo.lto_priv.0"): point the edge at the definition
        stripped = {}
        for t, f in self.funcs.items():
            if f.frame is not None:
                stripped.setdefault(LTRANS_RE.sub("", t), []).append(t)
        # and a header's static inline function promoted under another name in each partition
        # ("board_has_battery.lto_priv.1" called, "board_has_battery.lto_priv.1.lto_priv.0" defined): the same name
        # from the same file, the largest frame. Only the .lto_priv suffixes differ: a compiler clone (foo.part.0,
        # foo.constprop.0) is another function than foo, and taking foo for it would make foo call itself
        for src, lst in self.edges.items():
            for i, (dst, loc) in enumerate(lst):
                if dst == INDIRECT or self.defined(dst):
                    continue
                cand = stripped.get(LTRANS_RE.sub("", dst), [])
                decl = self.funcs.get(dst)
                if len(cand) != 1 and decl is not None and decl.file is not None and "lto_priv" in dst:
                    clone = lto_clone(dst)
                    cand = sorted((t for t in self.by_name.get(decl.name, []) if self.funcs[t].file == decl.file and
                                   lto_clone(t) == clone), key=lambda t: -self.funcs[t].frame)[:1]
                if len(cand) == 1:
                    lst[i] = (cand[0], loc)

    def defined(self, title):
        f = self.funcs.get(title)
        return f is not None and f.frame is not None

    def lookup(self, name, file=None):
        """Titles of the definitions of a function: a static one in `file` first, else every one of that name"""
        ts = self.by_name.get(base_name(name), [])
        if file is not None and len(ts) > 1:
            local = [t for t in ts if self.funcs[t].file == file]
            if local:
                return local
        return ts

    def visible(self, name, file):
        """Definitions a name in `file` can mean: the file's own, else a global function (not another file's static
        or a compiler clone)"""
        ts = self.by_name.get(name, [])
        local = [t for t in ts if self.funcs[t].file == file]
        return local or [t for t in ts if ":" not in t and "." not in t]

    def lookup_spec(self, spec):
        """A table target: 'name' or 'path/file.c:name'"""
        if ":" in spec:
            file, name = spec.rsplit(":", 1)
            return [t for t in self.by_name.get(name, []) if self.funcs[t].file and
                    (self.funcs[t].file == file or self.funcs[t].file.endswith("/" + file))]
        return self.by_name.get(spec, [])

    def display(self, title):
        f = self.funcs.get(title)
        return f.name if f else title


# ── the hand-kept table ──────────────────────────────────────────────────────

class Table:
    """tools/stack_check_edges.txt: what the call graph and the sources can't show"""

    def __init__(self):
        self.ptr = {}		# pointer field, variable or parameter name -> [target specs]
        self.call = {}		# function name -> [target specs] for every indirect call it makes
        self.file = {}		# source file -> [target specs] for its indirect calls the sources don't resolve
        self.lib = {}		# function without call graph -> bytes
        self.extern = {}	# code outside the build (@name in a call or ptr line) -> bytes
        self.task = []		# (entry function, stack expression)
        self.notask = set()
        self.recursion = set()	# functions (name or path/file.c:name) whose recursion is reviewed (not reported)
        self.charged = set()	# the same, one more trip around the cycle added to the tasks that reach them
        self.fpu = set()	# functions that run floating point instructions the disassembly doesn't show
        self.nofpu = set()	# code outside the build (@name) that doesn't, or never returns to the task

    def load(self, path):
        with open(path, encoding="utf-8") as fh:
            for no, line in enumerate(fh, 1):
                line = line.split("#", 1)[0].strip()
                if not line:
                    continue
                words = line.split()
                kind = words[0]
                try:
                    if kind in ("ptr", "call", "file"):
                        key = words[1].rstrip(":")
                        if len(words) < 3:
                            raise ValueError(kind)
                        getattr(self, kind).setdefault(key, []).extend(words[2:])
                    elif kind in ("lib", "extern"):
                        (self.lib if kind == "lib" else self.extern)[words[1]] = int(words[2], 0)
                    elif kind == "task":
                        self.task.append((words[1], " ".join(words[2:])))
                    elif kind == "notask":
                        self.notask.add(words[1])
                    elif kind in ("recursion", "recursion-charged"):
                        if len(words) < 2:
                            raise ValueError(kind)
                        self.recursion.update(words[1:])
                        if kind == "recursion-charged":
                            self.charged.update(words[1:])
                    elif kind in ("fpu", "nofpu"):
                        if len(words) < 2:
                            raise ValueError(kind)
                        getattr(self, kind).update(words[1:])
                    else:
                        raise ValueError(kind)
                except (IndexError, ValueError):
                    raise SystemExit("%s:%d: can't read '%s'" % (path, no, line))
        bad = sorted(n for n in self.nofpu if not n.startswith("@") or n[1:] not in self.extern)
        if bad:
            raise SystemExit("%s: nofpu %s: not an extern line's @NAME" % (path, " ".join(bad)))

    def unknown_fpu(self, graph, disasm, root):
        """The table's fpu names that are none of its lib or extern lines, no function of this build and in no source
        (a name misspelled or renamed would drop a task's FPU charge without a word; the table serves every board)"""
        out = [n for n in self.fpu if n not in self.lib and n.lstrip("@") not in self.extern and
               not graph.by_name.get(n) and n not in graph.funcs and not (disasm and disasm.lookup(n))]
        if out:
            pat = re.compile(r"\b(%s)\b" % "|".join(re.escape(n.rsplit(":", 1)[-1]) for n in out))
            seen = set()
            for d, dirs, files in os.walk(root):
                dirs[:] = [x for x in dirs if x not in ("build", ".git")]
                for fn in files:
                    if fn.endswith((".c", ".h", ".S", ".s")):
                        with open(os.path.join(d, fn), encoding="utf-8", errors="replace") as fh:
                            seen.update(pat.findall(fh.read()))
            out = [n for n in out if n.rsplit(":", 1)[-1] not in seen]
        return sorted(out)


# ── C source scanning ────────────────────────────────────────────────────────

# A comment, or a string or character literal to its closing quote (a group) or the end of its line; a backslash
# takes the character after it, a newline too. Unclosed, a block comment runs to the end
COMMENT_STRING_RE = re.compile(r'//[^\n]*|/\*[\s\S]*?(?:\*/|\Z)|"(?:\\[\s\S]?|[^"\\\n])*(")?|'
                               r"'(?:\\[\s\S]?|[^'\\\n])*(')?")
NOT_NEWLINE_RE = re.compile(r"[^\n]")


def strip_comments(src, keep_strings=False):
    """C source without comments, strings emptied unless keep_strings (line numbers and offsets of code kept: every
    removed character becomes a space)"""
    def blank(m):
        t = m.group(0)
        if t[0] == "/":
            return NOT_NEWLINE_RE.sub(" ", t)
        if keep_strings:
            return t
        # the quotes stay; everything between them goes, an escaped newline too
        close = m.group(1) is not None or m.group(2) is not None
        return t[0] + " " * (len(t) - 1 - close) + (t[0] if close else "")
    return COMMENT_STRING_RE.sub(blank, src)


PAIRS = {"(": ")", "[": "]", "{": "}"}


def split_ternary(v):
    """(then, else) of a conditional expression c ? a : b outside brackets, else None"""
    depth, q, nested = 0, None, 0
    for i, c in enumerate(v):
        if c in "([{":
            depth += 1
        elif c in ")]}":
            depth -= 1
        elif depth == 0 and c == "?":
            if q is None:
                q = i
            else:
                nested += 1
        elif depth == 0 and c == ":" and q is not None:
            if nested:
                nested -= 1
            else:
                return v[q + 1:i], v[i + 1:]
    return None


def has_truth_operator(v):
    """Whether v, outside brackets, compares or combines truth values (== != < > <= >= && || !): its value is 0 or 1"""
    depth = 0
    for i, c in enumerate(v):
        if c in "([{":
            depth += 1
        elif c in ")]}":
            depth -= 1
        elif depth == 0:
            two = v[i:i + 2]
            if two in ("==", "!=", "<=", ">=", "&&", "||"):
                return True
            if c == "<" and two != "<<" and v[i - 1:i] != "<":
                return True
            if c == ">" and two != ">>" and v[i - 1:i] not in (">", "-"):
                return True
            if c == "!" and (i == 0 or v[i - 1] in " (") and two != "!=":
                return True
    return False


def match_close(t, i):
    """Index of the bracket closing the one at t[i] (len(t) when unbalanced)"""
    depth = 0
    for j in range(i, len(t)):
        c = t[j]
        if c in "([{":
            depth += 1
        elif c in ")]}":
            depth -= 1
            if depth == 0:
                return j
    return len(t)


def split_top(s, sep):
    """s split at sep outside brackets"""
    out, depth, start = [], 0, 0
    for i, c in enumerate(s):
        if c in "([{":
            depth += 1
        elif c in ")]}":
            depth -= 1
        elif c == sep and depth == 0:
            out.append(s[start:i])
            start = i + 1
    out.append(s[start:])
    return out


def type_word(decl):
    """The type name of a declaration: its first word that isn't a qualifier"""
    for w in re.findall(IDENT, re.sub(r"\[[^\]]*\]", "", decl)):
        if w not in QUALIFIERS:
            return w
    return None


def parse_params(text):
    """[(name, type)] of a parameter list (type None for a function pointer)"""
    out = []
    for p in split_top(text, ","):
        p = p.strip()
        if p in ("", "void", "..."):
            continue
        m = re.search(r"\(\s*\*\s*(" + IDENT + r")", p)
        if m:
            out.append((m.group(1), None))
            continue
        words = re.findall(IDENT, re.sub(r"\[[^\]]*\]", "", p))
        if not words:
            continue
        out.append((words[-1], type_word(p) if len(words) > 1 else None))
    return out


class FileText:
    """One source file: code without comments, line offsets, top-level function bodies, macros"""

    def __init__(self, path, raw):
        self.path = path
        self.raw = raw
        # preprocessor lines blanked: an #if inside an initializer would hide the member after it
        self.code = re.sub(r"(?m)^[ \t]*#(?:[^\n]*\\\n)*[^\n]*", lambda m: re.sub(r"[^\n]", " ", m.group(0)),
                           strip_comments(raw))
        self.line_off = [0]
        for ln in raw.split("\n"):
            self.line_off.append(self.line_off[-1] + len(ln) + 1)
        self.funcs = []		# (body start, body end, name, params)
        self.statics = set()	# names of the functions defined static
        self.blocks = []	# top-level {...} that aren't function bodies: (start, end)
        self.macros = {}	# name -> [(params or None, body)]
        # the files it #includes with quotes, by name as written ("aprs_int.h", "app/rtos_static.h")
        self.includes = re.findall(r'(?m)^[ \t]*#[ \t]*include[ \t]*"([^"]+)"', raw)
        self.scan()

    def offset(self, line, col):
        if line < 1 or line >= len(self.line_off):
            return None
        return self.line_off[line - 1] + col - 1

    def scan(self):
        t = self.code
        i, n = 0, len(t)
        while i < n:
            j = t.find("{", i)
            if j < 0:
                break
            end = match_close(t, j)
            k = j - 1
            while k >= 0 and t[k].isspace():
                k -= 1
            name = None
            if k >= 0 and t[k] == ")":
                # function definition: the name before the matching parenthesis
                depth = 0
                p = k
                while p >= 0:
                    if t[p] == ")":
                        depth += 1
                    elif t[p] == "(":
                        depth -= 1
                        if depth == 0:
                            break
                    p -= 1
                m = re.search(r"(" + IDENT + r")\s*$", t[max(0, p - 200):p])
                if m and m.group(1) not in KEYWORDS:
                    name = m.group(1)
                    self.funcs.append((j, end, name, parse_params(t[p + 1:k])))
                    head = t[max(t.rfind(";", 0, p), t.rfind("}", 0, p)) + 1:p]
                    if re.search(r"\bstatic\b", head):
                        self.statics.add(name)
            if name is None:
                self.blocks.append((j, end))
            i = end + 1
        self.func_starts = [f[0] for f in self.funcs]
        # macros, from the original text (continuation lines joined)
        raw = re.sub(r"\\\n", " ", self.raw)
        for m in DEFINE_RE.finditer(strip_comments(raw)):
            params = None
            if m.group(2) is not None:
                params = [p.strip() for p in m.group(2)[1:-1].split(",") if p.strip()]
            self.macros.setdefault(m.group(1), []).append((params, m.group(3).strip()))

    def enclosing(self, off):
        """(name, params, body start) of the function whose body holds offset off, else None"""
        i = bisect.bisect_right(self.func_starts, off) - 1
        if i >= 0 and self.funcs[i][0] <= off <= self.funcs[i][1]:
            return self.funcs[i]
        return None


class Struct:
    def __init__(self, name):
        self.name = name
        self.members = []	# [(name, type or None, is_array)]

    def member(self, name):
        for m in self.members:
            if m[0] == name:
                return m
        return None


class CModel:
    """What the sources say about function pointers: struct types, and which functions each pointer can hold. Made
    from the sources alone, so it can be made while the image links; attach gives it the call graph"""

    def __init__(self, root, files, headers):
        self.g = None
        self.root = root
        self.files = {}		# path -> FileText (sources and headers)
        self.structs = {}	# type name -> Struct
        self.alias = {}		# typedef name -> type name
        self.globals = {}	# variable name -> type (file scope and extern declarations)
        self.file_vars = {}	# (path, name) -> type (file scope, including anonymous struct types)
        self.binds = {}		# key -> set of refs: ("fn", title) or ("key", key)
        self.member_args = []	# (member key, argument index, ref): resolve_member_args
        self.anon = 0
        self.decls = {}		# path -> {name: (starts, [(start, end, type)])}: ident_type's declarations
        paths = list(files) + list(headers)
        for p, ft in zip(paths, [ft for chunk in per_file(parse_files, root, paths) for ft in chunk]):
            if ft is not None:
                self.files[p] = ft
        self.params = {}	# function name (param_fn) -> parameter names
        self.defined_in = {}	# function name -> files that define it
        self.global_in = {}	# function name -> files that define it without static
        for p, ft in self.files.items():
            self.scan_types(ft)
            for _s, _e, name, params in ft.funcs:
                self.params.setdefault(self.param_fn(ft, name), [pn for pn, _t in params])
                self.defined_in.setdefault(name, set()).add(p)
                if name not in ft.statics:
                    self.global_in.setdefault(name, set()).add(p)
        # Each file's values read the types of all of them but write only what that file binds, its own variables
        # and declarations: merged in file order, the result is the one a single pass makes
        global _FORKED
        _FORKED = self
        for binds, member_args, file_vars, decls in per_file(scan_file_values, None, list(self.files)):
            for k, refs in binds.items():
                self.binds.setdefault(k, set()).update(refs)
            self.member_args += member_args
            for k, v in file_vars:
                self.file_vars.setdefault(k, v)
            for k, v in decls.items():
                self.decls.setdefault(k, v)
        _FORKED = None

    def attach(self, graph):
        """The call graph: the functions the names the scan met mean, and the arguments passed through members"""
        self.g = graph
        self.binds = {k: {self.resolve(r) for r in refs} for k, refs in self.binds.items()}
        self.member_args = [(k, i, self.resolve(r)) for k, i, r in self.member_args]
        self.resolve_member_args()
        return self

    def read(self, path):
        try:
            with open(src_path(self.root, path), encoding="utf-8", errors="replace") as fh:
                return fh.read()
        except OSError:
            return None

    # types

    def resolve_type(self, name):
        seen = 0
        while name in self.alias and seen < 10:
            name = self.alias[name]
            seen += 1
        return name

    def struct(self, name):
        return self.structs.get(self.resolve_type(name)) if name else None

    def parse_members(self, body, owner):
        st = Struct(owner)
        for d in split_top(body, ";"):
            d = d.strip()
            if not d or d.startswith("#"):
                continue
            m = re.match(r"(?:struct|union)\s*(" + IDENT + r")?\s*\{", d)
            if m:
                b = d.index("{")
                e = match_close(d, b)
                self.anon += 1
                sub = m.group(1) or "%s::%d" % (owner, self.anon)
                inner = self.parse_members(d[b + 1:e], sub)
                self.structs[sub] = inner
                names = [re.findall(IDENT, re.sub(r"\[[^\]]*\]", "", x)) for x in split_top(d[e + 1:], ",")]
                names = [(w[-1], "[" in x) for w, x in zip(names, split_top(d[e + 1:], ",")) if w]
                if names:
                    for nm, arr in names:
                        st.members.append((nm, sub, arr))
                else:
                    st.members.extend(inner.members)	# anonymous: its members belong to the parent
                continue
            m = re.search(r"\(\s*\*\s*(" + IDENT + r")\s*(\[[^\]]*\])?\s*\)\s*\(", d)
            if m:
                st.members.append((m.group(1), None, bool(m.group(2))))
                continue
            d = re.sub(r":\s*\w+\s*$", "", d)
            decls = split_top(d, ",")
            tw = type_word(decls[0])
            for k, x in enumerate(decls):
                words = re.findall(IDENT, re.sub(r"\[[^\]]*\]", "", x))
                if not words or (k == 0 and len(words) < 2):
                    continue
                st.members.append((words[-1], tw, "[" in x))
        return st

    def scan_types(self, ft):
        t = ft.code
        for m in re.finditer(r"\b(typedef\s+)?(?:struct|union)\s+(" + IDENT + r")?\s*\{", t):
            b = t.index("{", m.start())
            e = match_close(t, b)
            tag = m.group(2)
            if not tag:
                self.anon += 1
                tag = "<anon %s %d>" % (ft.path, self.anon)
            self.structs[tag] = self.parse_members(t[b + 1:e], tag)
            semi = t.find(";", e)
            tail = t[e + 1:semi if semi >= 0 else len(t)]
            if "{" in tail:		# an initializer follows: cut at the end of the declaration
                tail = t[e + 1:self.decl_end(t, e + 1)]
            for d in split_top(tail, ","):
                words = re.findall(IDENT, re.sub(r"\[[^\]]*\]", "", d.split("=", 1)[0]))
                if not words:
                    continue
                if m.group(1):
                    self.alias.setdefault(words[-1], tag)
                else:
                    self.file_vars[(ft.path, words[-1])] = tag
                    if "=" in d:
                        val = d.split("=", 1)[1].strip()
                        if val.startswith("{"):
                            self.parse_init(ft, val[1:match_close(val, 0)], tag, "[" in d.split("=", 1)[0])
        # file-scope function pointers, static bool (*name)(void): they shadow other files' functions of that name
        for m in re.finditer(r"\(\s*\*\s*(" + IDENT + r")\s*\)\s*\(", t):
            if any(s <= m.start() <= e for s, e, _n, _p in ft.funcs):
                continue
            head = t[max(t.rfind(";", 0, m.start()), t.rfind("}", 0, m.start())) + 1:m.start()]
            if head.count("(") == head.count(")") and not re.search(r"\btypedef\b", head):
                self.file_vars.setdefault((ft.path, m.group(1)), "?")
        for m in re.finditer(r"\btypedef\s+(?:struct\s+|union\s+)?(" + IDENT + r")\s+\**\s*(" + IDENT + r")\s*;", t):
            self.alias.setdefault(m.group(2), m.group(1))
        # A type named by a macro, #define mcu_gps_cfg_t at32_gps_cfg_t: the shared MCU contract's names
        for name, defs in ft.macros.items():
            for params, body in defs:
                if params is None and name.endswith("_t") and re.fullmatch(IDENT, body.strip()):
                    self.alias.setdefault(name, body.strip())
        for m in re.finditer(r"\bextern\s+(?:const\s+)?(?:struct\s+)?(" + IDENT + r")\s+(?:const\s+)?\**\s*"
                             r"(?:const\s+)?(" + IDENT + r")\s*[;\[]", t):
            self.globals.setdefault(m.group(2), m.group(1))

    @staticmethod
    def decl_end(t, i):
        """The end of the statement or declaration from i: its semicolon, or the bracket closing one i is inside (a
        macro call in an if's condition ends there, not at a later semicolon in another function)"""
        depth = 0
        for j in range(i, len(t)):
            c = t[j]
            if c in "([{":
                depth += 1
            elif c in ")]}":
                depth -= 1
                if depth < 0:
                    return j
            elif c == ";" and depth == 0:
                return j
        return len(t)

    # values: initializers, assignments, arguments

    @staticmethod
    def param_fn(ft, name):
        """A function as parameter keys name it: a static one with its file, so two files' static functions of one
        name (each file's start()) don't share what is passed to them"""
        return "%s:%s" % (ft.path, name) if name in ft.statics else name

    def bind(self, key, ref):
        if key is not None and ref is not None:
            self.binds.setdefault(key, set()).add(ref)
            if key[0] == "m":		# also reachable by the field name alone, for call sites of unknown type
                self.binds.setdefault(("f", key[2]), set()).add(ref)
            elif key[0] == "f":		# stored where the type is unknown: a candidate for every type's field
                self.binds.setdefault(("u", key[1]), set()).add(ref)
            elif key[0] == "v":		# and a file's variable by its name from other files (extern)
                self.binds.setdefault(("g", key[2]), set()).add(("key", key))

    def name_ref(self, ft, off, name):
        """A function (by title; a source function the build inlined or folded by its bare name), or the pointer a
        name chain names (a key)"""
        if re.fullmatch(IDENT, name):
            key = self.chain_key(ft, off, name)
            if key[0] == "p":
                return ("key", key)
            # The name and what the sources say of it so far (a file-scope variable of that name declared above):
            # resolve reads the call graph for the rest
            ref = ("name", ft.path, name, key, (ft.path, name) in self.file_vars)
            return self.resolve(ref) if self.g is not None else ref
        return ("key", self.chain_key(ft, off, name))

    def resolve(self, ref):
        """A name's ref (name_ref) once the call graph is there: a function, else the pointer it names"""
        if ref is None or ref[0] != "name":
            return ref
        _n, path, name, key, shadowed = ref
        ts = [] if shadowed else self.graph_visible(name, path)
        if ts:
            return ("fns", tuple(ts))
        if path in self.defined_in.get(name, ()):
            return ("fns", (name,))		# this file's function, inlined or folded away in the build
        return ("key", key)

    def value_refs(self, ft, off, val):
        """What an expression stored into a pointer may refer to. Resolve plain name chains and conditional branches
        directly. Compound literals bind through their fields. Approximate other expressions by their names."""
        v = val.strip()
        v = re.sub(r"^\(\s*[\w\s\*]+\)\s*(?=[&\w(])", "", v)	# a cast
        v = v.lstrip("&").strip()
        while v.startswith("(") and match_close(v, 0) == len(v) - 1:
            v = v[1:-1].strip()
        # c ? a : b holds a or b, never what c compares; a comparison or a logical operator yields a truth value, not
        # a pointer (n = d->count != NULL ? d->count() : 0 stores a number)
        branches = split_ternary(v)
        if branches is not None:
            return self.value_refs(ft, off, branches[0]) + self.value_refs(ft, off, branches[1])
        if has_truth_operator(v):
            return []
        if re.fullmatch(CHAIN, v):
            return [self.name_ref(ft, off, v)]
        literal = COMPOUND_RE.match(v)
        if literal and match_close(v, literal.end() - 1) == len(v) - 1:
            # The expression produces a struct value or its address. scan_values binds its callbacks to their
            # own fields. Following them from the aggregate would mix unrelated data and callback pointers.
            return []
        refs = []
        for m in re.finditer(r"(?<![\w.>])(" + CHAIN + r")(?![\w\s]*\()", v):
            if m.group(1) not in KEYWORDS and m.group(1) not in QUALIFIERS:
                refs.append(self.name_ref(ft, off, m.group(1)))
        # a call's result (a pointer computed at run time, the stock codec's entry points) can't be followed
        if any(c not in KEYWORDS and not c.startswith("__atomic_load") for c in re.findall(r"(" + IDENT + r")\s*\(", v)):
            refs.append(("opaque", None))
        return refs

    def parse_init(self, ft, inner, typ, is_array, off=0):
        st = self.struct(typ)
        items = split_top(inner, ",")
        if is_array:
            for it in items:
                it = re.sub(r"^\s*\[[^\]]*\]\s*=", "", it).strip()
                if it.startswith("{"):
                    self.parse_init(ft, it[1:match_close(it, 0)], typ, False, off)
            return
        if st is None:
            return
        idx = 0
        for it in items:
            m = re.match(r"\s*\.\s*(" + IDENT + r")\s*=\s*(.*)$", it, re.S)
            if m:
                field, val = m.group(1), m.group(2).strip()
                names = [x[0] for x in st.members]
                idx = names.index(field) + 1 if field in names else idx
            else:
                if idx >= len(st.members):
                    break
                field, val = st.members[idx][0], it.strip()
                idx += 1
            mem = st.member(field)
            if mem is None or not val:
                continue
            if val.startswith("{"):
                sub = val[1:match_close(val, 0)]
                if mem[1] is None or self.struct(mem[1]) is None:	# an array of pointers
                    for v in split_top(sub, ","):
                        for ref in self.value_refs(ft, off, v):
                            self.bind(("m", self.resolve_type(typ), field), ref)
                else:
                    self.parse_init(ft, sub, mem[1], mem[2], off)
            else:
                for ref in self.value_refs(ft, off, val):
                    self.bind(("m", self.resolve_type(typ), field), ref)

    def scan_values(self, ft):
        t = ft.code
        # initialized declarations of a known struct type, and compound literals
        for m in re.finditer(r"\b(?:struct\s+|union\s+)?(" + IDENT + r")\s+(?:const\s+|volatile\s+)*\**\s*"
                             r"(?:const\s+)?(" + IDENT + r")\s*((?:\[[^\]]*\]\s*)*)=\s*\{", t):
            if self.struct(m.group(1)) is None:
                continue
            b = m.end() - 1
            self.parse_init(ft, t[b + 1:match_close(t, b)], m.group(1), bool(m.group(3)), m.start())
            if ft.enclosing(m.start()) is None:
                self.file_vars.setdefault((ft.path, m.group(2)), m.group(1))
        for m in COMPOUND_RE.finditer(t):
            if self.struct(m.group(1)) is not None:
                b = m.end() - 1
                self.parse_init(ft, t[b + 1:match_close(t, b)], m.group(1), False, m.start())
        # assignments and pointer declarations with a value; a statement that calls one of the file's function-like
        # macros is scanned again expanded (an atomic store in a macro is an assignment)
        for m in assignments(t):
            self.assign(ft, m.start(1), m.group(1), m.group(2))
        for m in DECL_FNPTR_RE.finditer(t):
            self.assign(ft, m.start(1), m.group(1), m.group(2))
        fmacros = [n for n, defs in ft.macros.items() if any(d[0] is not None for d in defs)]
        if fmacros:
            for m in re.finditer(r"\b(?:%s)\s*\(" % "|".join(map(re.escape, fmacros)), t):
                if ft.enclosing(m.start()) is None:
                    continue
                for e in self.expand(ft, t[m.start():self.decl_end(t, m.start())]):
                    for a in ASSIGN_RE.finditer(e):
                        self.assign(ft, m.start(), a.group(1), a.group(2))
                    for a in ATOMIC_STORE_RE.finditer(e):
                        self.assign(ft, m.start(), a.group(1), a.group(2))
        # arguments: a function or a pointer passed to a parameter
        for start, end, _name, _params in ft.funcs:
            for m in CALL_RE.finditer(t, start, end):
                callee = m.group(1)
                if callee in KEYWORDS:
                    continue
                fn = self.param_fn(ft, callee)
                # a call through a member (aud->start(cb)): its arguments go to the functions the member holds,
                # bound once every file is scanned (resolve_member_args)
                via = None
                k = m.start() - 1
                while k > start and t[k].isspace():
                    k -= 1
                if t[k] in ".>":	# else the chain is the callee alone
                    via = VIA_RE.search(t[max(start, m.start() - 200):m.end()])
                    via = self.chain_key(ft, m.start(), via.group(1)) if via and via.group(1) != callee else None
                if fn not in self.params and via is None:
                    continue
                b = m.end() - 1
                e = match_close(t, b)
                args = t[b + 1:e]
                if not re.search(IDENT, args):
                    continue
                for i, a in enumerate(split_top(args, ",")):
                    for ref in self.value_refs(ft, b + 1, a):
                        if fn in self.params:
                            self.bind(("p", fn, i), ref)
                        if via is not None and via[0] in "mf":
                            self.member_args.append((via, i, ref))

    def resolve_member_args(self):
        """Bind the arguments of calls through members to the parameters of the functions those members hold"""
        for key, i, ref in self.member_args:
            for title in self.targets(key) | (self.targets(("u", key[2])) if key[0] == "m" else set()):
                f = self.g.funcs.get(title)
                fn = "%s:%s" % (f.file, f.name) if f is not None and f.file else title
                if fn not in self.params and f is not None:
                    fn = f.name
                if fn in self.params:
                    self.bind(("p", fn, i), ref)

    def assign(self, ft, off, lhs, rhs):
        for ref in self.value_refs(ft, off, rhs):
            self.bind(self.chain_key(ft, off, lhs), ref)

    # keys: what a pointer expression names

    def ident_type(self, ft, off, name):
        f = ft.enclosing(off)
        if f is not None:
            for pn, pt in f[3]:
                if pn == name:
                    return pt
        index = self.decls.get(ft.path)
        if index is None:
            # Every declaration in the file, by name, in one pass: a match for one name can't start inside another's
            # unless it is the same declaration, so each name's list is what a search for that name alone finds
            index = self.decls[ft.path] = {}
            for m in DECL_RE.finditer(ft.code):
                index.setdefault(m.group(2), ([], []))
                index[m.group(2)][0].append(m.start())
                index[m.group(2)][1].append((m.start(), m.end(), m.group(1)))
                # ... and the names later in a list of them (static counts_t total, base;)
                last = m
                while last.group().endswith(",") and (last := LIST_RE.match(ft.code, last.end())):
                    index.setdefault(last.group(1), ([], []))
                    index[last.group(1)][0].append(m.start())
                    index[last.group(1)][1].append((m.start(), last.end(), m.group(1)))
        # The last declaration of a struct type before off, in the function first, then in the file: matches don't
        # overlap, so walking back from off finds the function's before the file's
        starts, found = index.get(name, ((), ()))
        i = bisect.bisect_left(starts, off)
        while i > 0:
            i -= 1
            start, end, typ = found[i]
            if end <= off and self.struct(typ) is not None:
                return typ
        return self.file_vars.get((ft.path, name)) or self.globals.get(name)

    def return_type(self, name):
        """The struct type a function returns a pointer to (its definition or declaration), else None"""
        pat = re.compile(r"\b(?:struct\s+)?(" + IDENT + r")\s*\*\s*(?:const\s+)?" + re.escape(name) + r"\s*\(")
        for ft in self.files.values():
            if name in ft.code:
                for m in pat.finditer(ft.code):
                    if self.struct(m.group(1)) is not None:
                        return m.group(1)
        return None

    def chain_key(self, ft, off, chain, base_type=None):
        """("m", type, field) / ("f", field) for a member, ("p", function, index) for a parameter, ("v", file, name)
        for a variable. base_type: the type of the chain's first part when it is a call's result"""
        chain = re.sub(SUBSCRIPT, "", chain)
        parts = re.split(r"\s*(?:\.|->)\s*", chain.strip())
        if base_type is not None:
            parts = ["-"] + parts
        if len(parts) == 1:
            name = parts[0]
            f = ft.enclosing(off)
            if f is not None:
                for i, (pn, _pt) in enumerate(f[3]):
                    if pn == name:
                        return ("p", self.param_fn(ft, f[2]), i)
            return ("v", ft.path, name)
        typ = base_type or self.ident_type(ft, off, parts[0])
        for p in parts[1:-1]:
            st = self.struct(typ)
            mem = st.member(p) if st else None
            typ = mem[1] if mem else None
        st = self.struct(typ)
        if st is not None and st.member(parts[-1]) is not None:
            return ("m", self.resolve_type(typ), parts[-1])
        return ("f", parts[-1])

    def scalar_member(self, typ, name):
        st = self.struct(typ)
        m = st.member(name) if st is not None else None
        return m is not None and not m[2] and m[1] in SCALAR_TYPES

    def targets(self, key, opaque=None):
        """Functions a pointer may hold, following stores of one pointer into another. opaque (a list): set when a
        store along the way came from something the sources can't follow"""
        out, seen, todo = set(), set(), [key]
        while todo:
            k = todo.pop()
            if k in seen:
                continue
            seen.add(k)
            # A number: what is stored into it is no function (a radio's power level). Never the pointer that is called:
            # a number there means two files name different types alike (sink_t), so its stores are still followed
            if k != key and k[0] == "m" and self.scalar_member(k[1], k[2]):
                continue
            for ref in self.binds.get(k, ()):
                if ref[0] == "fns":
                    out.update(ref[1])
                elif ref[0] == "opaque":
                    if opaque is not None:
                        opaque.append(k)
                elif ref[1] is not None:
                    todo.append(ref[1])
        return out

    # call sites

    def header_macro(self, ft, name):
        """A macro from a header: one the file includes first, else any header. Never another .c file's: a
        file's own macros (dlog.c's LOCK) mean nothing in the next"""
        heads = [o for o in self.files.values() if o.path.endswith(".h") and name in o.macros]
        for inc in ft.includes:
            for o in heads:
                if o.path == inc or o.path.endswith("/" + inc):
                    return o.macros[name]
        return heads[0].macros[name] if heads else None

    def expand(self, ft, text):
        """Call site text with a leading macro expanded (the file's macros, then the headers')"""
        for _round in range(3):
            m = re.match(r"\s*(\(?\s*\*?\s*)(" + IDENT + r")", text)
            if not m:
                return [text]
            name = m.group(2)
            defs = ft.macros.get(name)
            if defs is None:
                defs = self.header_macro(ft, name)
            if not defs:
                return [text]
            outs = []
            for params, body in defs:
                rest = text[m.end():]
                if params is not None:
                    rest = rest.lstrip()
                    if not rest.startswith("("):
                        continue
                    e = match_close(rest, 0)
                    args = split_top(rest[1:e], ",")
                    for p, a in zip(params, args):
                        body = re.sub(r"\b%s\b" % re.escape(p), a.strip(), body)
                    rest = rest[e + 1:]
                outs.append(m.group(1) + body + rest)
            if len(outs) != 1:
                return outs or [text]
            text = outs[0]
        return [text]

    def call_site(self, loc):
        """(keys, expression text) of the indirect call at 'file:line:col'"""
        m = LOC_RE.match(loc or "")
        if not m:
            return [], "?"
        path = m.group(1)
        ft = self.files.get(path)
        if ft is None:
            raw = self.read(path)
            if raw is None:
                return [], loc
            ft = self.files[path] = FileText(path, raw)
        off = ft.offset(int(m.group(2)), int(m.group(3)))
        if off is None:
            return [], loc
        line_end = ft.code.find(";", off)
        text = ft.code[off:line_end if line_end >= 0 else len(ft.code)]
        keys = []
        shown = []
        for t in self.expand(ft, text):
            self.callees(ft, off, t, keys, shown)
        return list(dict.fromkeys(keys)), re.sub(r"\s+", " ", shown[0] if shown else text.strip()[:60])

    def visible(self, name, ft):
        """Titles a name in ft can mean as a function. A file-scope variable of that name shadows another file's
        function. LTO titles a global it made local like a static (partition:name): the sources tell them apart"""
        if (ft.path, name) in self.file_vars:
            return []
        return self.graph_visible(name, ft.path)

    def graph_visible(self, name, path):
        ts = self.g.visible(name, path)
        if ts:
            return ts
        files = self.global_in.get(name, ())
        return [t for t in self.g.by_name.get(name, []) if self.g.funcs[t].file in files]

    def is_function(self, name, ft):
        """A name in ft that calls a function directly: one of the file's own, or a global one"""
        if (ft.path, name) in self.file_vars:
            return False
        if ft.path in self.defined_in.get(name, ()) or self.visible(name, ft):
            return True
        # One that LTO inlined everywhere has no node, but the sources define it: globally, or in a header. Not when
        # the file declares a variable, parameter or pointer of that name
        if not (self.global_in.get(name) or any(p.endswith(".h") for p in self.defined_in.get(name, ()))):
            return False
        return not (re.search(r"\(\s*\*\s*(?:const\s+)?" + name + r"\b", ft.code) or
                    re.search(r"(?<!return)[\s*]" + name + r"\s*[=;,)\[]", ft.code))

    def callees(self, ft, off, t, keys, shown, depth=0):
        """Keys of the pointer calls in the call expression at the start of t. GCC puts a pointer call made in an
        argument (f(x, p->g())) at the outer call's location: when the outer callee is a function, its arguments are
        searched"""
        c = CALLBASE_RE.match(t)
        if c:		# through the pointer a function returns: (current())->op()
            keys.append(self.chain_key(ft, off, c.group(2), self.return_type(c.group(1)) or "?"))
            shown.append("%s()%s" % (c.group(1), re.sub(r"\s+", "", c.group(2))))
            return
        c = CALLEE_RE.match(t)
        if not c:
            return
        chain = c.group(1)
        if not (re.fullmatch(IDENT, chain) and self.is_function(chain, ft) and
                self.chain_key(ft, off, chain)[0] != "p") or depth > 3:
            keys.append(self.chain_key(ft, off, chain))
            shown.append(chain)
            return
        b = c.end() - 1
        args = t[b + 1:match_close(t, b)]
        for m in re.finditer(r"(?<![\w.>])\(?\s*\*?\s*" + CHAIN + r"\s*\)?\s*\(", args):
            name = re.match(r"\(?\s*\*?\s*(" + IDENT + r")", m.group(0)).group(1)
            if name in KEYWORDS:
                continue
            sub_keys = []
            self.callees(ft, off, args[m.start():], sub_keys, shown, depth + 1)
            keys.extend(sub_keys)


_FORKED = None		# the model the value pass reads (scan_file_values), in this process or a forked one


def parse_files(root, paths):
    """FileText of each path, None for one that can't be read"""
    out = []
    for p in paths:
        try:
            with open(src_path(root, p), encoding="utf-8", errors="replace") as fh:
                out.append(FileText(p, fh.read()))
        except OSError:
            out.append(None)
    return out


def scan_file_values(_arg, paths):
    """CModel.scan_values over paths: (binds, member arguments, file variables, declarations) they add"""
    m = _FORKED
    binds, member_args, file_vars, decls = m.binds, m.member_args, dict(m.file_vars), set(m.decls)
    m.binds, m.member_args = {}, []
    for p in paths:
        m.scan_values(m.files[p])
    out = (m.binds, m.member_args, [(k, v) for k, v in m.file_vars.items() if k not in file_vars],
           {k: v for k, v in m.decls.items() if k not in decls})
    m.binds, m.member_args = binds, member_args
    return out


def per_file(fn, arg, items):
    """fn(arg, chunk) over contiguous chunks of items, in forked processes that start with this one's state, or here
    with one CPU or another thread running (a fork copies no thread); the chunks' results, in order"""
    n = 1
    if len(items) >= 64 and threading.active_count() == 1 and "fork" in multiprocessing.get_all_start_methods():
        try:
            n = len(os.sched_getaffinity(0))
        except AttributeError:
            n = os.cpu_count() or 1
        n = min(n, 8)
    if n > 1:
        size = -(-len(items) // (4 * n))
        chunks = [items[i:i + size] for i in range(0, len(items), size)]
        try:
            with multiprocessing.get_context("fork").Pool(n) as pool:
                return pool.starmap(fn, [(arg, c) for c in chunks], chunksize=1)
        except OSError:		# no processes or semaphores here: one pass, below
            pass
    return [fn(arg, items)]


# A worktree may read third_party/ from another checkout (RFOUNDRY_THIRD_PARTY, platform/third_party.mk): a submodule
# missing here is read there, and its files keep their tree names (third_party/<name>/...) in the report
SHARED_TP = os.environ.get("RFOUNDRY_THIRD_PARTY", "").rstrip("/")


def src_path(root, rel):
    """Where a source named by its tree path is read: the tree, else the shared third_party/"""
    p = os.path.join(root, rel)
    if SHARED_TP and rel.startswith("third_party/") and not os.path.exists(p):
        q = os.path.join(SHARED_TP, rel[len("third_party/"):])
        if os.path.exists(q):
            return q
    return p


def tree_path(path):
    """A dependency file's path back to its tree name when the build read it from the shared third_party/"""
    if SHARED_TP and path.startswith(SHARED_TP + "/"):
        return "third_party/" + path[len(SHARED_TP) + 1:]
    return path


def compiled_sources(build, root, deps=None):
    """Source files of the objects in a build directory (build/x/core/ui/ui.o or .d -> core/ui/ui.c), and the headers
    their dependency files list. An object whose source includes the stack sizes (stack_sizes.h) holds only data and is
    built after the run on the image without them: left out, with what it includes, so both runs read the same.
    deps: a dict that gets each object's and dependency file's (size, time), None for a left out one's"""
    objs, headers, sized = {}, set(), set()
    for r, _dirs, names in os.walk(build):
        for fn in names:
            stem, ext = os.path.splitext(fn)
            if ext not in (".o", ".d"):
                continue
            path = os.path.join(r, fn)
            rel = os.path.relpath(os.path.join(r, stem + ".c"), build)
            objs.setdefault(rel, []).append((path, file_stat(path)))
            if ext == ".d":
                words = dep_headers(path)
                if any(os.path.basename(w) == "stack_sizes.h" for w in words):
                    sized.add(rel)
                    continue
                for w in words:
                    w = tree_path(w)
                    if not os.path.isabs(w):
                        headers.add(os.path.normpath(w))
    srcs = []
    for rel, paths in objs.items():
        is_src = os.path.isfile(src_path(root, rel))
        if is_src and rel not in sized:
            srcs.append(rel)
        if deps is not None:
            for path, st in paths:
                if rel in sized:
                    deps[path] = None
                elif is_src or path.endswith(".d"):
                    deps[path] = st
    return sorted(srcs), sorted(headers)


def dep_headers(path):
    """The headers a dependency file lists"""
    try:
        with open(path, encoding="utf-8", errors="replace") as fh:
            return [w for w in fh.read().replace("\\\n", " ").split() if w.endswith(".h")]
    except OSError:
        return []


def file_stat(path):
    try:
        st = os.stat(path)
        return st.st_size, st.st_mtime_ns
    except OSError:
        return None


# ── tasks ────────────────────────────────────────────────────────────────────

def eval_c_int(expr, macros, depth=0):
    """A C integer constant expression after macro expansion (casts and U/L suffixes dropped)"""
    if depth > 20:
        raise ValueError(expr)

    def sub(m):
        name = m.group(0)
        if name in macros:
            return "(" + str(eval_c_int(macros[name], macros, depth + 1)) + ")"
        return name
    e = re.sub(r"\(\s*(?:const\s+)?(?:unsigned\s+|signed\s+)?(?:u?int\d+_t|size_t|configSTACK_DEPTH_TYPE|"
               r"UBaseType_t|BaseType_t|StackType_t|int|long|short|char)\s*\)", "", expr)
    e = re.sub(r"\b(0[xX][0-9A-Fa-f]+|\d+)[uUlL]+\b", r"\1", e)
    e = re.sub(IDENT, sub, e)
    if not re.fullmatch(r"[\s0-9xXa-fA-F()+\-*/%<>|&~]*", e):
        raise ValueError(expr)
    return int(eval(e.replace("/", "//"), {"__builtins__": {}}, {}))


def preprocessor_macros(cc, cflags, root, path):
    drop = ("-MMD", "-MP", "-MD", "-fstack-usage")
    flags = [f for f in shlex.split(cflags) if f not in drop and not f.startswith("-fcallgraph-info") and
             not f.startswith("-flto")]
    out = subprocess.run(shlex.split(cc) + flags + ["-E", "-dM", src_path(root, path)], cwd=root, capture_output=True,
                         text=True)
    if out.returncode != 0:
        raise SystemExit("stack_check: the preprocessor failed on %s:\n%s" % (path, out.stderr[-2000:]))
    macros = {}
    for line in out.stdout.splitlines():
        m = re.match(r"#define\s+(" + IDENT + r")\s*(.*)$", line)
        if m:
            macros[m.group(1)] = m.group(2).strip()
    return macros


def stack_sizes(sites, root, cc, cflags, word):
    """{(expression, file): bytes or None}: each stack expression evaluated in its file, with the build's preprocessor
    (every file at once)"""
    paths = sorted({p for _e, p in sites})
    macros = {}
    if cc and paths:
        with concurrent.futures.ThreadPoolExecutor(max_workers=min(len(paths), os.cpu_count() or 1)) as ex:
            macros.update(zip(paths, ex.map(lambda p: preprocessor_macros(cc, cflags, root, p), paths)))
    out = {}
    for expr, path in sites:
        try:
            out[(expr, path)] = eval_c_int(expr, macros.get(path, {})) * word
        except (ValueError, SyntaxError, ZeroDivisionError):
            out[(expr, path)] = None
    return out


def task_sites(graph, root, files, table, model=None):
    """[(entry title, task name, where, expression, file, entry name)]: the xTaskCreate and RTOS_TASK calls in the
    compiled sources and the table's `task` lines. model: a source model that holds the sources' text"""
    sites = []
    for path in files:
        ft = model.files.get(path) if model is not None else None
        if ft is not None:
            t = ft.raw
        else:
            try:
                with open(src_path(root, path), encoding="utf-8", errors="replace") as fh:
                    t = fh.read()
            except OSError:
                continue
        if "xTaskCreate" not in t and "RTOS_TASK" not in t:
            continue
        t = strip_comments(t, keep_strings=True)
        for m in TASK_RE.finditer(t):
            fn, name, expr = m.group(1), m.group(2), m.group(3)
            name = name[1:-1] if name.startswith('"') else fn
            titles = graph.lookup(fn, path)
            if not titles or fn in table.notask:
                continue	# a variable holding the entry (FreeRTOS' idle task): the table names it
            for title in titles:
                sites.append((title, name, "%s:%d" % (path, t.count("\n", 0, m.start()) + 1), expr, path, fn))
    titles = {s[0] for s in sites}
    for fn, expr in table.task:
        for title in graph.lookup_spec(fn):
            if title not in titles:
                titles.add(title)
                f = graph.funcs[title]
                sites.append((title, f.name, "table", expr, f.file, fn))
    return sites


def find_tasks(graph, root, files, table, cc, cflags, word, stacks=None, sites=None):
    """[(entry title, task name, stack bytes, where, expression, entry name, file)]: the tasks of task_sites (sites,
    when given) with their stacks. stacks: {entry: bytes or None} of the image's stack symbols, the size of a task
    that has one; the others' expressions are evaluated with the preprocessor, every file at once (none without cc:
    None)"""
    stacks = stacks or {}
    if sites is None:
        sites = task_sites(graph, root, files, table)
    sizes = stack_sizes({(s[3], s[4]) for s in sites if stacks.get(s[5]) is None}, root, cc, cflags, word)
    tasks, seen = [], {}
    for title, name, where, expr, path, fn in sites:
        row = (title, name, stacks[fn] if stacks.get(fn) is not None else sizes[(expr, path)], where, expr, fn, path)
        if title not in seen:
            seen[title] = len(tasks)
            tasks.append(row)
        elif tasks[seen[title]][2] is None:	# FreeRTOS' static and dynamic variants: the one that evaluates
            tasks[seen[title]] = row
    return tasks


def find_irqs(graph, root, files, registers):
    """[(handler title, where)]: the functions passed as the last argument of a call to one of `registers` (the
    platform's "install this interrupt handler") in the compiled sources"""
    if not registers:
        return []
    call = re.compile(r"\b(?:" + "|".join(re.escape(r) for r in registers) + r")\s*\(")
    out, seen = [], set()
    for path in files:
        try:
            with open(src_path(root, path), encoding="utf-8", errors="replace") as fh:
                t = fh.read()
        except OSError:
            continue
        if not any(r in t for r in registers):
            continue
        t = strip_comments(t)
        for m in call.finditer(t):
            close = match_close(t, m.end() - 1)
            if close >= len(t):
                continue
            arg = split_top(t[m.end():close], ",")[-1].strip().lstrip("&").strip()
            if not re.fullmatch(IDENT, arg):
                continue	# the declaration's parameter list, or a handler held in a variable
            for title in graph.lookup(arg, path):
                if title not in seen and graph.defined(title):
                    seen.add(title)
                    out.append((title, "%s:%d" % (path, t.count("\n", 0, m.start()) + 1)))
    return out


# ── code without a call graph: the disassembly ───────────────────────────────

REGLIST_RE = re.compile(r"([a-z]+)(\d+)\s*-\s*[a-z]*(\d+)")
# A floating point instruction on ARM: every VFP mnemonic starts with v (vmov, vldr, vpush, vmrs...), no integer one
# does. Only read where the platform's port charges less to a task without the FPU (--overhead-nofpu)
FP_INS_RE = re.compile(r"^v[a-z]")
FUNC_LABEL_RE = re.compile(r"^([0-9a-f]+) <([^>]+)>:$")
SYM_SIZE_RE = re.compile(r"^[0-9a-f]+\s.*\t([0-9a-f]+)\s+(\S+)$")	# objdump -t: "addr flags section\tsize name"
# The mnemonics Disasm's patterns can match: a call (CALL_RE), a stack frame (push, stmdb sp!, vpush, sub sp, subi sp)
CALL_MNEMONICS = frozenset(("bl", "blx", "b", "b.w", "bsr", "jbsr", "jsri", "jmpi", "br", "jbr"))
FRAME_MNEMONICS = frozenset(("push", "push.w", "stmdb", "stmdb.w", "sub", "subw", "sub.w", "subs", "subi"))


def reg_count(text):
    """Registers in a list: 'r4, r5, lr', 'r4-r7, lr', 's16-s31' (C-SKY: 'r4-r11, r15')"""
    n = 0
    for r in text.split(","):
        r = r.strip()
        m = REGLIST_RE.fullmatch(r)
        if m:
            n += int(m.group(3)) - int(m.group(2)) + 1
        elif r:
            n += 1
    return n


class Disasm:
    """Frames and direct calls of the functions in an ELF, from objdump: the C library, the compiler's runtime and
    assembly, which have no call graph. ARM Thumb (push, stmdb sp!, vpush, sub sp) and C-SKY (push, subi sp). Every
    stack adjustment in a function is added (more than one path's), a call through a register is not seen"""
    CALL_RE = re.compile(r"^(?:bl|blx|b|b\.w|bsr|jbsr|jsri|jmpi|br|jbr)\s+(?:0x)?([0-9a-f]+)\b[^<]*<([^>+]+)>$")

    @staticmethod
    def start(objdump, elf):
        """objdump on the ELF, running while the caller reads the rest (from_elf): into files, as a pipe nobody reads
        yet would stop it"""
        outs = [tempfile.TemporaryFile() for _ in range(2)]
        return elf, [(subprocess.Popen([objdump] + opts + [elf], stdout=out, stderr=subprocess.DEVNULL), out)
                     for opts, out in zip((["-d", "--no-show-raw-insn"], ["-t"]), outs)]

    @classmethod
    def from_elf(cls, started, fixed=None):
        elf, procs = started
        texts = []
        for p, out in procs:
            p.wait()
            out.seek(0)
            texts.append(out.read().decode("utf-8", "replace"))
            out.close()
        if any(p.returncode != 0 for p, _out in procs):
            raise SystemExit("stack_check: objdump failed on %s" % elf)
        return cls(texts[0], texts[1], fixed)

    def __init__(self, dis, sym, fixed=None):
        self.funcs = {}		# address -> [name, frame, set of called addresses, runs a floating point instruction]
        self.syms = {}		# every symbol's address, functions or not (a linker script's stack bounds)
        self.memo = {}
        self.fixed = fixed or {}	# symbol -> bytes, not followed (the table's lib lines)
        self.fp_next = None	# address -> the next step towards a floating point instruction (fpu_path)
        cur = None
        for line in dis.splitlines():
            if line.endswith(">:"):
                m = FUNC_LABEL_RE.match(line)
                if m:
                    cur = [m.group(2), 0, set(), False]
                    self.funcs[int(m.group(1), 16)] = cur
                    continue
            if cur is None or ":\t" not in line:
                continue
            # Most instructions neither move the stack pointer nor call: their mnemonic says so before any pattern runs
            rest = line.split(":\t", 1)[1]
            mn = rest.split(None, 1)[0] if rest.strip() else ""
            if mn[:1] == "v" and mn[1:2].isalpha() and mn[1:2].islower():	# FP_INS_RE
                cur[3] = True
            if mn in CALL_MNEMONICS:
                m = self.CALL_RE.match(" ".join(rest.split()))
                if m:
                    cur[2].add(int(m.group(1), 16))
                continue
            if mn not in FRAME_MNEMONICS and not mn.startswith("vpush"):
                continue
            ins = " ".join(rest.split("//")[0].split(";")[0].split())
            # no continue: a vpush is a frame too
            m = re.match(r"^(?:push(?:\.w)?|stmdb(?:\.w)? sp!,) \{([^}]*)\}", ins)
            if m:
                cur[1] += 4 * reg_count(m.group(1))
                continue
            m = re.match(r"^vpush(?:\.\d+)? \{([^}]*)\}", ins)
            if m:
                cur[1] += (8 if m.group(1).strip().startswith("d") else 4) * reg_count(m.group(1))
                continue
            m = re.match(r"^sub(?:w|\.w|s)? sp, (?:sp, )?#(\d+)", ins)
            if m:
                cur[1] += int(m.group(1))
                continue
            m = re.match(r"^push ([r0-9, \-]+)$", ins)
            if m:
                cur[1] += 4 * reg_count(m.group(1))
                continue
            m = re.match(r"^subi (?:sp|r14), (?:(?:sp|r14), )?(\d+)$", ins)
            if m:
                cur[1] += int(m.group(1))
        # Every copy of a name: two files' static functions of one name are two local symbols
        self.named = {}		# function symbol or disassembly label -> addresses
        self.sizes = {}		# every symbol's size
        self.undefined = set()	# symbols the image refers to without a definition (a link that allows that)
        for line in sym.splitlines():
            m = re.match(r"^([0-9a-f]+)\s.*\s(\S+)$", line)
            if m and "*UND*" in line:
                self.undefined.add(m.group(2))
            elif m:
                self.syms.setdefault(m.group(2), int(m.group(1), 16))
                z = SYM_SIZE_RE.match(line)
                if z:
                    self.sizes.setdefault(z.group(2), int(z.group(1), 16))
            if m and " F " in line:
                self.named.setdefault(m.group(2), set()).add(int(m.group(1), 16) & ~1)
        self.by_base = {}	# base name (no .constprop.0, .lto_priv.0) -> addresses
        for a, f in self.funcs.items():
            self.named.setdefault(f[0], set()).add(a)
            self.by_base.setdefault(base_name(f[0]), []).append(a)

    def task_stacks(self):
        """{entry: stack bytes, or None where the image has none yet}: the stacks RTOS_STACK names
        (core/app/rtos_static.h), entry_stack and entry_stack_words, as linked"""
        out = {}
        for name in self.undefined:
            if name.endswith("_stack") and name + "_words" in self.undefined:
                out[name[:-6]] = None
        for name, size in self.sizes.items():
            if name.endswith("_stack") and name + "_words" in self.syms:
                out[name[:-6]] = size
        return out

    def summary(self):
        """What the search reads from the image, without its addresses: each function's name, frame, floating point use
        and callees by name, and the function symbols' names. A relink that only moves code leaves it as it was"""
        names = {a: f[0] for a, f in self.funcs.items()}
        funcs = sorted((f[0], f[1], f[3], tuple(sorted(names.get(c, "?") for c in f[2]))) for f in self.funcs.values())
        return repr((funcs, sorted((n, len(a)) for n, a in self.named.items())))

    def lookup(self, name):
        """Addresses of a function: every symbol of that name (each file's static one), else every function of that
        base name (a clone or an LTO private copy); [] when the ELF has no code of that name. The ELF doesn't say
        which file a copy came from (LTO leaves its file symbols empty), so a caller takes them all"""
        named = sorted(a for a in self.named.get(name, ()) if a in self.funcs)
        return named or sorted(self.by_base.get(base_name(name), []))

    def fpu_path(self, name):
        """[names] from a function down its direct calls to one that runs a floating point instruction (the function
        itself, when it does; of several copies of the name, the first that does); [] when none does, None when the
        ELF has no code of that name. The table's lib lines fix a depth, not what the code does, so this walk goes
        through them"""
        if self.fp_next is None:
            # Backwards from every function with a floating point instruction: each caller gets its step towards one
            rev = {}
            for a, f in self.funcs.items():
                for c in f[2]:
                    rev.setdefault(c, set()).add(a)
            nxt = {a: None for a, f in sorted(self.funcs.items()) if f[3]}
            todo = list(nxt)
            while todo:
                more = []
                for c in todo:
                    for a in sorted(rev.get(c, ())):
                        if a not in nxt:
                            nxt[a] = c
                            more.append(a)
                todo = more
            self.fp_next = nxt
        addrs = self.lookup(name)
        if not addrs:
            return None
        for a in addrs:
            if a in self.fp_next:
                path = []
                while a is not None:
                    path.append(self.funcs[a][0])
                    a = self.fp_next[a]
                return path
        return []

    def depth(self, name):
        """(bytes, [names]) of the deepest chain from a symbol (its deepest copy), or None when the ELF hasn't it"""
        named = sorted(a for a in self.named.get(name, ()) if a in self.funcs)
        if not named:
            return None
        return max((self._depth(a, ()) for a in named), key=lambda d: d[0])

    def _depth(self, a, stack):
        if a in self.memo:
            return self.memo[a]
        f = self.funcs.get(a)
        if f is None or a in stack:
            return (0, [])
        if f[0] in self.fixed:
            return (self.fixed[f[0]], [f[0]])
        best = (0, [])
        for c in f[2]:
            if c != a:
                d = self._depth(c, stack + (a,))
                if d[0] > best[0]:
                    best = d
        r = (f[1] + best[0], [f[0]] + best[1])
        if not stack or a not in stack:
            self.memo[a] = r
        return r


# ── the search ───────────────────────────────────────────────────────────────

class Analysis:
    def __init__(self, graph, model, table, lib_default, disasm=None):
        self.g, self.model, self.table = graph, model, table
        self.lib_default = lib_default
        self.disasm = disasm
        self.lib_path = {}		# function without call graph -> its deepest chain in the disassembly
        self.memo = {}			# title -> (bytes, [(title, call site, how)])
        self.unresolved = {}		# (caller title, call site) -> expression
        self.approx = {}		# (caller title, call site) -> expression: resolved by the field name only
        self.never = {}			# (caller title, call site) -> expression: a field nothing stores into
        self.recursion = set()		# titles closing a cycle
        self.assumed = {}		# functions without call graph -> bytes counted
        self.guessed = set()		# titles of those that are in the image: their bytes are a guess
        self.cache = {}
        self.charge_errors = set()	# charged cycles too large to count (charge_at)
        self.reach = {}			# root -> {title: the caller it was reached from}

    def frame(self, title):
        f = self.g.funcs.get(title)
        if f is not None and f.frame is not None:
            return f.frame
        if title.startswith("@"):
            return self.table.extern[title[1:]]
        name = f.name if f else title
        for n in (name, title):
            if n in self.table.lib:
                return self.table.lib[n]
        if self.disasm is not None:
            d = self.disasm.depth(LTRANS_RE.sub("", title))
            if d is None and name != title:
                d = self.disasm.depth(name)
            if d is not None:
                self.lib_path[title] = d[1]
                return d[0]
        self.assumed[name] = self.lib_default
        # A guess about code that runs, unless the image has no code of that name (a pointer store the sources show
        # in code this build leaves out) or the graph has the copy it does have (another file's static of that name)
        if self.disasm is None or (self.disasm.lookup(name) and not self.g.by_name.get(base_name(name))):
            self.guessed.add(title)
        return self.lib_default

    def indirect_targets(self, caller, loc):
        """Functions an indirect call may reach: the table's, and what the sources store into the pointer. A pointer
        whose stores the sources show but that never holds a function of this build is never called (a struct field
        of a known type nothing stores into: an optional operation that is NULL on this radio; a callback whose setter
        nothing in this build calls). A pointer with no store in sight is unresolved"""
        key = (caller, loc)
        if key in self.cache:
            return self.cache[key]
        f = self.g.funcs.get(caller)
        cname = f.name if f else caller
        out = set()
        for spec in self.table.call.get(cname, []):
            out.update(self.table_targets(spec))
        keys, expr = self.model.call_site(loc)
        never = bool(keys)
        for k in keys:
            if k[0] == "p":
                names = self.model.params.get(k[1], [])
                last = names[k[2]] if k[2] < len(names) else None
            else:
                last = k[-1]
            for spec in self.table.ptr.get(last, []):
                out.update(self.table_targets(spec))
            traced = True		# what the sources store into it is known: nothing found means never called
            opaque = []
            if k[0] == "m":
                found = self.model.targets(k, opaque) | self.model.targets(("u", k[2]), opaque)
            elif k[0] == "f":
                found = self.model.targets(k)
                traced = False
                if found:
                    self.approx[key] = expr
            elif k[0] == "v":
                found = self.model.targets(k, opaque) or self.model.targets(("g", k[2]), opaque)
                traced = k in self.model.binds or ("g", k[2]) in self.model.binds
            else:
                found = self.model.targets(k, opaque)
                traced = k in self.model.binds
            never = never and traced and not opaque and not found
            out.update(found)
        if not out and not never:
            for spec in self.table.file.get(LOC_RE.sub(r"\1", loc or ""), []):
                out.update(self.table_targets(spec))
        if not out and cname not in self.table.call:
            (self.never if never else self.unresolved)[key] = expr
        self.cache[key] = out
        return out

    def table_targets(self, spec):
        if spec.startswith("@"):
            if spec[1:] not in self.table.extern:
                raise SystemExit("stack_check: %s is not an extern in the table" % spec)
            return {spec}
        return set(self.g.lookup_spec(spec))

    def calls(self, title):
        for dst, loc in self.g.edges.get(title, []):
            if dst == INDIRECT:
                for t in sorted(self.indirect_targets(title, loc)):
                    yield t, loc
            else:
                yield dst, loc

    def depth(self, root):
        """Deepest chain from root: (bytes, path [(title, call site of the next step)]); an iterative depth-first
        search, each cycle cut where it closes (and recorded). A depth found below a cut holds only while the function
        the cycle was cut at is on the search's stack: it is forgotten when that one is done, so a task that enters the
        cycle elsewhere gets the chain from there"""
        if root in self.memo:
            return self.memo[root]
        stack = [(root, iter(list(self.calls(root))), None)]	# (title, its calls, call site in the parent)
        onstack = {root}
        best = {root: (0, None, None)}		# title -> (deepest callee bytes, callee, call site)
        cuts = {root: set()}		# title -> the functions on the stack its depth was cut at
        below = {}			# function -> the titles with a depth cut at it
        while stack:
            title, it, _site = stack[-1]
            pushed = False
            for dst, loc in it:
                if dst in onstack:
                    self.recursion.add(dst)
                    cuts[title].add(dst)
                elif dst in self.memo:
                    cuts[title] |= cuts.get(dst, set())
                    if self.memo[dst][0] > best[title][0]:
                        best[title] = (self.memo[dst][0], dst, loc)
                else:
                    best[dst] = (0, None, None)
                    cuts[dst] = set()
                    onstack.add(dst)
                    stack.append((dst, iter(list(self.calls(dst))), loc))
                    pushed = True
                    break
            if pushed:
                continue
            stack.pop()
            onstack.discard(title)
            b, nxt, loc = best[title]
            path = [(title, loc)] + (self.memo[nxt][1] if nxt is not None else [])
            for t in below.pop(title, ()):
                self.memo.pop(t, None)
                cuts.pop(t, None)
            self.memo[title] = (self.frame(title) + self.charge_at(title) + b, path)
            cuts[title].discard(title)
            for t in cuts[title]:
                below.setdefault(t, set()).add(title)
            if stack:
                parent = stack[-1][0]
                cuts[parent] |= cuts[title]
                if self.memo[title][0] > best[parent][0]:
                    best[parent] = (self.memo[title][0], title, _site)
        return self.memo[root]

    def reachable(self, root):
        """Every function a root may call, each with the caller it was first reached from (the root's is None)"""
        if root in self.reach:
            return self.reach[root]
        seen = {root: None}
        todo = [root]
        while todo:
            more = []
            for t in todo:
                for dst, _loc in self.calls(t):
                    if dst not in seen:
                        seen[dst] = t
                        more.append(dst)
            todo = more
        self.reach[root] = seen
        return seen

    def fpu_of(self, title):
        """Why one function may run a floating point instruction ([steps], the last the reason), or None"""
        f = self.g.funcs.get(title)
        name = f.name if f else title
        if title.startswith("@"):
            return None if title in self.table.nofpu else ["%s (code outside the build)" % title]
        if name in self.table.fpu or title in self.table.fpu:
            return ["%s (the table)" % name]
        if self.disasm is None:
            return ["%s (no disassembly to look in)" % name]
        # The symbol: the title without its partition or file ("core/x.c:handle", "/tmp/x.ltrans0.o:put")
        sym = LTRANS_RE.sub("", title).rsplit(":", 1)[-1]
        p = self.disasm.fpu_path(sym)
        if p is None and name != sym:
            p = self.disasm.fpu_path(name)
        # None: the ELF has no code of that name (dead, or only inlined into callers, which are looked at themselves)
        return p or None

    def fpu_use(self, root):
        """Why a task may run a floating point instruction somewhere in its life, the FPU's context then on its stack at
        every switch: the call chain to the first function that does ([titles], [disassembly steps or a reason]), or
        None. A call no target is known for counts as one that does"""
        reach = self.reachable(root)
        for t in sorted(reach):
            why = self.fpu_of(t)
            if why:
                chain = [t]
                while reach[chain[-1]] is not None:
                    chain.append(reach[chain[-1]])
                return chain[::-1], why
        for (c, loc), e in sorted(self.unresolved.items()):
            if c in reach:
                chain = [c]
                while reach[chain[-1]] is not None:
                    chain.append(reach[chain[-1]])
                return chain[::-1], ["%s at %s (unresolved pointer call)" % (e, loc)]
        return None

    def cycle(self, title):
        """[titles] of a shortest way from a function back to itself, or None"""
        seen = {title: None}
        todo = [title]
        while todo:
            more = []
            for t in todo:
                for dst, _loc in self.calls(t):
                    if dst == title:
                        path = [t]
                        while seen[path[-1]] is not None:
                            path.append(seen[path[-1]])
                        return path[::-1] + [title]
                    if dst not in seen:
                        seen[dst] = t
                        more.append(dst)
            todo = more
        return None

    def bounded(self, title):
        """A cycle through this function is one the table's recursion lines name"""
        if self.g.display(title) in self.table.recursion:
            return True
        return any(title in self.g.lookup_spec(r) for r in self.table.recursion if ":" in r)

    CYCLE_NODES = 12	# the most functions a charged cycle may span: the search tries every way around

    def charged(self, title):
        """A cycle through this function is one the table's recursion-charged lines name"""
        if self.g.display(title) in self.table.charged:
            return True
        return any(title in self.g.lookup_spec(r) for r in self.table.charged if ":" in r)

    def cycle_cost(self, title):
        """Bytes of the deepest way from a function back to itself, each frame once: one more trip around its cycle.
        ValueError when the functions on its cycles are more than CYCLE_NODES"""
        if title in self.cache.setdefault("cycle_cost", {}):
            return self.cache["cycle_cost"][title]
        # The functions on a cycle through it: reached from it, and reaching it
        fwd = set(self.reachable(title))
        back, todo = {title}, [title]
        callers = {}
        for t in fwd:
            for dst, _loc in self.calls(t):
                callers.setdefault(dst, set()).add(t)
        while todo:
            t = todo.pop()
            for c in callers.get(t, ()):
                if c in fwd and c not in back:
                    back.add(c)
                    todo.append(c)
        if len(back) > self.CYCLE_NODES:
            raise ValueError("%s: %d functions on its cycles, more than %d" %
                             (self.g.display(title), len(back), self.CYCLE_NODES))
        best = 0
        stack = [(title, self.frame(title), {title}, iter(list(self.calls(title))))]
        while stack:
            t, cost, on, it = stack[-1]
            for dst, _loc in it:
                if dst == title:
                    best = max(best, cost)
                elif dst in back and dst not in on:
                    stack.append((dst, cost + self.frame(dst), on | {dst}, iter(list(self.calls(dst)))))
                    break
            else:
                stack.pop()
        self.cache["cycle_cost"][title] = best
        return best

    def charge_at(self, title):
        """Bytes depth() adds at a function on a cycle a recursion-charged line names: one more trip around it, on the
        chains through it only. A cycle over CYCLE_NODES adds nothing and is kept in charge_errors (the check fails)"""
        if not self.table.charged or not self.charged(title):
            return 0
        try:
            return self.cycle_cost(title)
        except ValueError as e:
            self.charge_errors.add(str(e))
            return 0

    def charge(self, root):
        """The charged trips on a root's deepest chain (after depth(root)), as [(function, bytes)]: depth counts them"""
        return [(self.g.display(t), self.charge_at(t)) for t, _l in self.depth(root)[1] if self.charge_at(t)]

    def incomplete(self, root):
        """Why a root's deepest chain may be short (after depth(root)): the first unresolved pointer call, function
        whose frame is a guess, frame that grows at run time and recursion the table doesn't bound that it reaches,
        each as text; [] when none"""
        reach = self.reachable(root)
        why = []
        unres = sorted(loc for c, loc in self.unresolved if c in reach)
        if unres:
            why.append("an unresolved pointer call at %s" % unres[0])
        guessed = sorted(self.g.display(t) for t in self.guessed if t in reach)
        if guessed:
            why.append("%s's frame guessed" % guessed[0])
        # "dynamic" without "bounded": alloca or a variable length array, whose size GCC doesn't give
        grows = sorted(self.g.display(t) for t in reach if t in self.g.funcs and self.g.funcs[t].qual == "dynamic")
        if grows:
            why.append("%s's frame grows at run time" % grows[0])
        rec = sorted({self.g.display(t) for t in self.recursion if t in reach and not self.bounded(t)})
        if rec:
            why.append("recursion through %s" % rec[0])
        return why


HIL_FREE = 64		# bytes every task keeps free on the radio (tests/hil/test_task_stacks.py)
SIZES_HEAD = """\
// Generated by tools/stack_check.py --write-sizes (make, docs/dev/stack-check.md) for core/app/task_stacks.c. Each
// task's stack in words for this build: its deepest chain, the port overhead and the margin, rounded up to 8 bytes
"""


# FreeRTOS starts a task's stack below its top word and aligns that down to 8 bytes (portBYTE_ALIGNMENT), so up to
# the top 8 bytes are never used (8 with the generated sizes, whole 8-byte stacks). A task's port column counts them
RTOS_TOP = 8


def stack_words(need, word):
    """A stack of `need` bytes in words, rounded up to 8 bytes (the AAPCS stack alignment)"""
    return -(-need // 8) * 8 // word


# Arguments that change only the report or what is done with it, not the search (the image goes in as its disassembly)
REPORT_ARGS = ("write_sizes", "elf", "verbose", "path_len", "max_unresolved", "label", "report_only", "cache",
               "model", "model_only", "self_test")


def inputs_key(args, graph_digest, sources):
    """Everything the search reads but the image: this tool, its arguments, the call graph files, the table and the
    sources"""
    h = hashlib.sha256()
    for path in (os.path.abspath(__file__), args.edges):
        try:
            with open(path, "rb") as fh:
                h.update(fh.read())
        except (OSError, TypeError):
            h.update(b"-")
    h.update(repr(sorted((k, v) for k, v in vars(args).items() if k not in REPORT_ARGS)).encode())
    h.update(graph_digest.encode())
    h.update(sources.encode())
    return h.hexdigest()


def sources_key(root, files, headers):
    """This tool and the sources' names and content: what the source model (CModel) reads"""
    h = hashlib.sha256()
    with open(os.path.abspath(__file__), "rb") as fh:
        h.update(fh.read())
    for p in list(files) + list(headers):
        try:
            with open(src_path(root, p), "rb") as fh:
                h.update(("%s\0" % p).encode() + hashlib.sha256(fh.read()).digest())
        except OSError:
            h.update(("%s -\n" % p).encode())
    return h.hexdigest()


def build_sources(build, root, memo=None):
    """(files, headers, their sources_key) of a build (compiled_sources). memo: a file that keeps them with the size and
    time of every object, dependency file and source they came from, reused while all are as they were"""
    with open(os.path.abspath(__file__), "rb") as fh:
        tool = hashlib.sha256(fh.read()).hexdigest()
    kept = load_cache(memo, tool)
    if kept is not None and sources_unchanged(build, root, *kept[:4]):
        return kept[2], kept[3], kept[4]
    deps = {}
    files, headers = compiled_sources(build, root, deps)
    stats = [file_stat(src_path(root, p)) for p in files + headers]
    key = sources_key(root, files, headers)
    save_cache(memo, tool, (deps, stats, files, headers, key))
    return files, headers, key


def sources_unchanged(build, root, deps, stats, files, headers):
    """Whether a build's objects, dependency files and sources are as compiled_sources found them (deps, stats). An
    object it leaves out, or one without a source (an LTO partition), changes nothing"""
    seen = 0
    for r, _dirs, names in os.walk(build):
        for fn in names:
            if not fn.endswith((".o", ".d")):
                continue
            path = os.path.join(r, fn)
            st = deps.get(path, False)
            seen += st is not False
            if st is False or st is None:
                stem = os.path.splitext(path)[0]
                if any(os.path.basename(w) == "stack_sizes.h" for w in dep_headers(stem + ".d")):
                    continue
                if st is None or fn.endswith(".d") or \
                        os.path.isfile(src_path(root, os.path.relpath(stem + ".c", build))):
                    return False
            elif file_stat(path) != st:
                return False
    return seen == len(deps) and all(file_stat(src_path(root, p)) == st for p, st in zip(files + headers, stats))


def search_inputs(texts, root, files, headers, sources, table, model_path):
    """What a search starts from: the call graph, the source model attached to it, and the tasks' creation sites"""
    graph = Graph()
    graph.load(texts)
    model = source_model(model_path, root, files, headers, sources).attach(graph)
    return graph, model, task_sites(graph, root, files, table, model)


def sources_memo(model):
    """Where build_sources keeps the source list: beside the source model"""
    return os.path.splitext(model)[0] + "_sources.cache" if model else None


class LazyModel:
    """A cached search's source model, read from its file and attached to the call graph only when used"""

    def __init__(self, load):
        self._load = load
        self._model = None

    def __getattr__(self, name):
        if self._model is None:
            self._model = self._load()
        return getattr(self._model, name)


def source_model(path, root, files, headers, key, write=False):
    """The source model from the file make wrote while the image linked (--model-only), when made from these sources
    (key: their sources_key); else made here, and written back with write"""
    model = load_cache(path, key)
    if model is None:
        model = CModel(root, files, headers)
        if write:
            save_cache(path, key, model)
    return model


def load_cache(path, key):
    """The last run's search when its inputs were the same, else None"""
    if not path:
        return None
    try:
        with open(path, "rb") as fh:
            got = pickle.load(fh)
    except Exception:	# missing, or written by another version: search again
        return None
    return got[1] if isinstance(got, tuple) and len(got) == 2 and got[0] == key else None


def save_cache(path, key, state):
    if not path:
        return
    tmp = path + ".tmp"
    try:
        os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
        with open(tmp, "wb") as fh:
            pickle.dump((key, state), fh, protocol=pickle.HIGHEST_PROTOCOL)
        os.replace(tmp, path)
    except (OSError, pickle.PicklingError, RecursionError) as e:
        print("stack_check: cache %s not written: %s" % (path, e), file=sys.stderr)


def write_sizes(path, label, sizes, word):
    """The list of this build's own stack sizes for core/app/task_stacks.c, rewritten only when it changed (that file
    is rebuilt then); prints each task's size. sizes: (task name, bytes it needs, its stack now or None,
    bytes it keeps at least or None, why it keeps them, it has RTOS_STACK's symbols, its entry). A task with a size
    to keep (its fixed one, when its chain may be short) gets no less; one without the symbols is left out of the
    list and of the totals. Returns 2 on an error, else whether the list changed"""
    lines, seen, own = [], set(), []
    for name, need, _limit, keep, _why, reads, entry in sizes:
        if entry in seen:
            print("stack_check: two tasks with the entry %s: one stack symbol for both" % entry, file=sys.stderr)
            return 2
        seen.add(entry)
        words = max(stack_words(need, word), (keep or 0) // word)
        own.append(words * word)
        if reads:
            lines.append("RTOS_STACK_SIZE(%s, %d)\n" % (entry, words))
    text = SIZES_HEAD + "".join(lines)
    try:
        with open(path, encoding="utf-8") as fh:
            changed = fh.read() != text
    except OSError:
        changed = True
    if changed:
        os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
        with open(path, "w", encoding="utf-8") as fh:
            fh.write(text)
    sized = [(s, b) for s, b in zip(sizes, own) if s[5]]
    rest = [s for s in sizes if not s[5]]
    print("stack sizes %s: %s %s, %d tasks: %d bytes%s" %
          (label, path, "written" if changed else "unchanged", len(sized), sum(b for _s, b in sized),
           ", %d more with fixed sizes" % len(rest) if rest else ""))
    print("      " + ", ".join("%s %d%s" % (s[0], b, "*" if s[3] is not None else "") for s, b in sized))
    for s, _b in sized:
        if s[3] is not None:
            print("      * %s keeps at least its fixed size: %s" % (s[0], s[4]))
    for s in rest:
        print("      %s: not created with RTOS_TASK or RTOS_STACK (core/app/rtos_static.h)" % s[0])
    return changed


def run(args):
    root = os.path.abspath(args.root)
    if args.model_only:
        files, headers, sources = build_sources(args.build, root, sources_memo(args.model))
        source_model(args.model, root, files, headers, sources, write=True)
        return 0
    objdump = Disasm.start(args.objdump, args.elf) if args.objdump and args.elf else None
    texts, graph_digest = read_ci_dir(args.build)
    if not texts:
        print("stack_check: no .ci files in %s (the build needs -fcallgraph-info=su)" % args.build, file=sys.stderr)
        return 2
    table = Table()
    if args.edges and os.path.exists(args.edges):
        table.load(args.edges)
    files, headers, sources = build_sources(args.build, root, sources_memo(args.model))
    # The search's inputs as a key: a run on the same inputs (a relink that only moved code, a rebuild that changed a
    # string) takes the search from the last run's cache and only reports again. The image's part of the key needs
    # the disassembly: when the rest already differs, the search's other inputs are read while objdump runs
    key = inputs_key(args, graph_digest, sources)
    cached = load_cache(args.cache, key)	# (the image's part of the key, the search)
    fresh = search_inputs(texts, root, files, headers, sources, table, args.model) if cached is None else None
    disasm = Disasm.from_elf(objdump, table.lib) if objdump else None
    image = hashlib.sha256(disasm.summary().encode()).hexdigest() if disasm is not None else "-"
    if cached is not None and cached[0] == image:
        # the image's own symbols (the interrupt and start-up stacks' ends) are read from this image below
        graph, _model, _disasm, an, sites, irqs = cached[1]
        model = an.model = LazyModel(lambda: source_model(args.model, root, files, headers, sources).attach(graph))
    else:
        graph, model, sites = fresh or search_inputs(texts, root, files, headers, sources, table, args.model)
        cached, an, irqs = None, None, None
    # Each task's stack as linked. Writing the sizes, from the image without stacks, only a task that keeps its fixed
    # size needs that size evaluated (below)
    stacks = disasm.task_stacks() if disasm is not None else {}
    tasks = find_tasks(graph, root, files, table, None if args.write_sizes else args.cc, args.cflags or "", args.word,
                       stacks, sites)
    if disasm is not None:
        # A task whose entry isn't in the image isn't created in this build: the link dropped it with the code that
        # creates it (the call graph files come from before that)
        tasks = [t for t in tasks if LTRANS_RE.sub("", t[0]).rsplit(":", 1)[-1] in disasm.syms]
    if not tasks:
        print("stack_check: no tasks found", file=sys.stderr)
        return 2
    bad = table.unknown_fpu(graph, disasm, root)
    if bad:
        print("stack_check: %s: fpu %s: no lib or extern line names it, and no source" % (args.edges, " ".join(bad)),
              file=sys.stderr)
        return 2
    if args.irq_stack_symbols:
        # The interrupt stack's size as linked: no number to keep in step with the linker script
        names = args.irq_stack_symbols.split(",")
        if disasm is None or len(names) != 2 or any(n not in disasm.syms for n in names):
            print("stack_check: --irq-stack-symbols %s: not in the ELF (needs --objdump and --elf)" %
                  args.irq_stack_symbols, file=sys.stderr)
            return 2
        args.irq_stack = disasm.syms[names[1]] - disasm.syms[names[0]]
    startup = 0
    if args.startup_stack_symbols:
        # The start-up stack as linked, like the interrupt stack's
        names = args.startup_stack_symbols.split(",")
        if disasm is None or len(names) != 2 or any(n not in disasm.syms for n in names):
            print("stack_check: --startup-stack-symbols %s: not in the ELF (needs --objdump and --elf)" %
                  args.startup_stack_symbols, file=sys.stderr)
            return 2
        startup = disasm.syms[names[1]] - disasm.syms[names[0]]
    if an is None:
        an = Analysis(graph, model, table, args.lib_default, disasm)
    label = args.label or os.path.basename(os.path.normpath(args.build))
    if args.write_sizes and args.margin < HIL_FREE:
        print("stack_check: --write-sizes with a margin of %d bytes: every task keeps %d free on the radio "
              "(tests/hil/test_task_stacks.py)" % (args.margin, HIL_FREE), file=sys.stderr)
        return 2
    if args.write_sizes and (disasm is None or not args.cc):
        print("stack_check: --write-sizes needs --cc, --objdump and --elf", file=sys.stderr)
        return 2
    # The tasks RTOS_STACK's symbols name are sized; the others keep the stack at their creation site
    reads = {t[0] for t in tasks if t[5] in stacks}
    entry_of = {t[0]: t[5] for t in tasks}
    # A port that saves the FPU's registers only for a task that has run a floating point instruction: the others
    # are charged the smaller figure
    split = args.overhead_nofpu is not None and args.overhead_nofpu != args.overhead
    fails = 0
    # Writing the sizes, from the image without stacks, only the sizes are printed: the report is the next run's
    stdout = sys.stdout
    if args.write_sizes:
        sys.stdout = io.StringIO()
    print("stack check %s: port overhead %s, margin %d bytes, %d tasks (bytes)" %
          (label, ("%d bytes with the FPU, %d without" % (args.overhead + RTOS_TOP, args.overhead_nofpu + RTOS_TOP))
           if split else "%d bytes" % (args.overhead + RTOS_TOP), args.margin, len(tasks)))
    reach = set()
    least = None
    needs = []		# (title, task name, bytes this build needs, its stack now)
    try:
        for t in [t for t in an.recursion if an.charged(t)]:
            an.cycle_cost(t)
    except ValueError as e:
        print("stack_check: recursion-charged %s" % e, file=sys.stderr)
        return 2
    for title, name, limit, where, expr, _fn, _file in tasks:
        worst, path = an.depth(title)
        more = an.charge(title)
        reach.update(an.reachable(title))
        fp = an.fpu_use(title) if split else None
        overhead = (args.overhead if fp or not split else args.overhead_nofpu) + RTOS_TOP
        need = worst + overhead + args.margin
        needs.append((title, name, need, limit))
        if args.write_sizes:
            continue	# the image has no stacks: the report is the next run's, on the image with them
        if limit is None:
            print("  %-8s ?    stack size '%s' at %s not evaluated" % (name, expr, where))
            fails += 1
            continue
        free = limit - need
        if least is None or free < least[0]:
            least = (free, name)
        status = "ok" if free >= 0 else "OVER"
        fails += free < 0
        print("  %-8s %-4s stack %5d  deepest %5d  port %3d  free %5d  (%s, %s)" %
              (name, status, limit, worst, overhead, free, graph.display(title), where))
        for n, b in more:
            print("      recursion: %s once more, %d bytes counted" % (n, b))
        if fp:
            chain, why = fp
            print("      FPU: " + (" > ".join(graph.display(t) for t in chain) + " > " if args.verbose else "") +
                  " > ".join(why))
        if free < 0 or args.verbose:
            prev = None
            for t, loc in path[:args.path_len]:
                f = graph.funcs.get(t)
                mark = ""
                if prev is not None and prev in an.cache:	# reached through a function pointer
                    mark = "  (pointer%s)" % (", by field name" if prev in an.approx else "")
                prev = (t, loc)
                where = f.file if f and f.file else "-"
                if t in an.lib_path:
                    where = "disassembly: " + " > ".join(an.lib_path[t][:6]) + (" > ..." if len(an.lib_path[t]) > 6 else "")
                print("      %5d  %-28s %s%s" % (an.frame(t), graph.display(t), where, mark))
            if len(path) > args.path_len:
                print("      ... %d more" % (len(path) - args.path_len))
        else:
            print("      " + " > ".join(graph.display(t) for t, _l in path[:args.path_len]) +
                  (" > ..." if len(path) > args.path_len else ""))
    if startup:
        entry = [t for t in graph.lookup(args.startup_entry) if graph.defined(t)]
        if len(entry) != 1:
            print("  %-8s ?    no single definition of %s with a call graph" % ("start-up", args.startup_entry))
            fails += 1
        else:
            worst, path = an.depth(entry[0])
            reach.update(an.reachable(entry[0]))
            free = startup - (worst + args.overhead + args.margin)
            status = "ok" if free >= 0 else "OVER"
            fails += free < 0
            print("  %-8s %-4s stack %5d  deepest %5d  free %5d  (%s, before the scheduler)" %
                  ("start-up", status, startup, worst, free, graph.display(entry[0])))
            print("      " + " > ".join(graph.display(t) for t, _l in path[:args.path_len]) +
                  (" > ..." if len(path) > args.path_len else ""))
            if least is None or free < least[0]:
                least = (free, "start-up")
    if args.irq_stack:
        if irqs is None:
            irqs = find_irqs(graph, root, files, args.irq_register)
        if not irqs:
            print("  interrupts: no handler passed to %s found" % ", ".join(args.irq_register or ["(no --irq-register)"]))
            fails += 1
        else:
            # One handler at a time (the platform's interrupts don't nest): the deepest one decides
            deep = None
            for title, where in irqs:
                worst, path = an.depth(title)
                reach.update(an.reachable(title))
                if deep is None or worst > deep[0]:
                    deep = (worst, title, where, path)
            worst, title, where, path = deep
            free = args.irq_stack - worst - args.margin
            status = "ok" if free >= 0 else "OVER"
            fails += free < 0
            print("  %-8s %-4s stack %5d  deepest %5d  free %5d  (%s, %s; %d handlers, one at a time)" %
                  ("irq", status, args.irq_stack, worst, free, graph.display(title), where, len(irqs)))
            print("      " + " > ".join(graph.display(t) for t, _l in path[:args.path_len]) +
                  (" > ..." if len(path) > args.path_len else ""))
            if args.verbose:
                for t, w in irqs:
                    print("      %5d  %-28s %s" % (an.depth(t)[0], graph.display(t), w))
            if least is None or free < least[0]:
                least = (free, "irq")
    unres = sorted((graph.display(c), loc, e) for (c, loc), e in an.unresolved.items() if c in reach)
    if unres:
        print("  unresolved pointer calls reachable from a task (%d; tools/stack_check_edges.txt can name targets):"
              % len(unres))
        for c, loc, e in unres[:args.max_unresolved]:
            print("      %-28s %-44s %s" % (c, loc, e))
        if len(unres) > args.max_unresolved:
            print("      ... %d more" % (len(unres) - args.max_unresolved))
    if args.verbose:
        ap = sorted((graph.display(c), loc, e) for (c, loc), e in an.approx.items() if c in reach)
        if ap:
            print("  resolved by the field name alone (type unknown at the call site, %d):" % len(ap))
            for c, loc, e in ap:
                print("      %-28s %-44s %s" % (c, loc, e))
    nv = sorted((graph.display(c), loc, e) for (c, loc), e in an.never.items() if c in reach)
    if nv and args.verbose:
        print("  fields no function is stored into in this build (calls skipped, %d):" % len(nv))
        for c, loc, e in nv:
            print("      %-28s %-44s %s" % (c, loc, e))
    rec = sorted({graph.display(t) for t in an.recursion if t in reach and not an.bounded(t)})
    if rec:
        print("  recursion (each cycle counted once): " + ", ".join(rec))
        if args.verbose:
            for t in sorted({t for t in an.recursion if t in reach and not an.bounded(t)}, key=graph.display):
                c = an.cycle(t)
                print("      " + (" > ".join(graph.display(x) for x in c) if c else graph.display(t)))
    dyn = sorted({graph.display(t) for t in reach if graph.funcs.get(t) and graph.funcs[t].qual and
                  graph.funcs[t].qual != "static"})
    if dyn:
        print("  dynamic frames (alloca or a variable length array; the fixed part counted): " + ", ".join(dyn))
    lib = sorted(n for n in an.assumed if n not in table.lib)
    if lib and args.verbose:
        print("  no call graph, %d bytes assumed each: %s" % (args.lib_default, ", ".join(lib)))
    elif lib:
        print("  %d functions without a call graph counted as %d bytes each (-v lists them)" % (len(lib), args.lib_default))
    if an.charge_errors:
        print("stack_check: recursion-charged %s" % "; ".join(sorted(an.charge_errors)), file=sys.stderr)
        return 2
    if not cached:
        # without the source model, which has its own file: most of the cache's bytes, and a run that takes the search
        # from the cache doesn't read it (LazyModel)
        an.model = None
        save_cache(args.cache, key, (image, (graph, None, disasm, an, sites, irqs)))
        an.model = model
    sys.stdout = stdout
    if args.write_sizes:
        # A task whose chain may be short (an unresolved call, a guessed frame, recursion) keeps its fixed size; one
        # without RTOS_STACK's symbols keeps it anyway
        site = {t[0]: (t[4], t[6]) for t in tasks}
        short = {title: an.incomplete(title) for title, _n, _need, _l in needs}
        fixed = stack_sizes({site[t] for t, why in short.items() if why}, root, args.cc, args.cflags or "", args.word)
        fixed = {t: fixed[site[t]] for t, why in short.items() if why}
        sizes = []
        for title, name, need, limit in needs:
            why = short[title]
            if why and fixed.get(title) is None:
                print("stack_check: %s needs its fixed size (%s), which doesn't evaluate" % (name, "; ".join(why)),
                      file=sys.stderr)
                return 2
            sizes.append((name, need, limit, fixed.get(title) if why else None, "; ".join(why), title in reads,
                          entry_of[title]))
        # The image here has the fixed sizes: the check that counts is the next run's, on the image with these
        return 2 if write_sizes(args.write_sizes, label, sizes, args.word) == 2 else 0
    if fails:
        print("stack check %s: %d task(s) over%s" % (label, fails, " (report only)" if args.report_only else ""))
        return 0 if args.report_only else 1
    print("stack check %s: every task fits, the least free: %s %d bytes" % (label, least[1], least[0]))
    return 0


# ── self-test ────────────────────────────────────────────────────────────────

SELF_H = """\
typedef struct { int (*go)(int); void (*stop)(void); } ops_t;
typedef struct { const ops_t *ops; int n; } dev_t;
extern const dev_t dev;
typedef void (*cb_t)(void);
"""

SELF_C = """\
#include "t.h"
#define T_STACK (64 + 16)
#define LOCK() lock_fn()
static int deep(int x) { char b[200]; (void)b; return x; }
static void leaf(void) { }
static void other(void) { }
static int shallow(int x) { return x; }
static const ops_t ops = { .go = deep, .stop = leaf };
static const ops_t ops2 = { shallow, other };
const dev_t dev = { &ops, 1 };
static cb_t lock_fn;
static void rec(int n) { if (n) rec(n - 1); }
static void run_cb(cb_t cb) { cb(); }
static void task_a(void *p) { dev.ops->go(1); rec(3); }
static void task_b(void *p) { run_cb(leaf); LOCK(); }
void start(void)
{
	lock_fn = other;
	xTaskCreate(task_a, "a", T_STACK, NULL, 1, NULL);
	RTOS_TASK(task_b, "b", 32, NULL, 1, NULL);	/* "c" */
}
static int add(int a, int b) { return a + b; }
static void task_c(void *p) { add(1, dev.ops->go(2)); }
static void isr_x(void) { leaf(); }
void irq_install(int n, cb_t fn);
static void wire(void) { irq_install(3, isr_x); irq_install(4, &deep_isr); }
static const ops_t *const tab[2] = { &ops, &ops2 };
static struct { int scr; } st[2];
static void task_d(void *p) { int i = 0; tab[st[i].scr]->go(1); }
typedef struct { void (*each)(cb_t cb); } iter_t;
typedef struct { const iter_t *iter; } screen_t;
static void iterate(cb_t cb) { cb(); }
static const screen_t screen = { .iter = &(const iter_t){ .each = iterate } };
static void filter(void) { screen.iter->each(leaf); }
"""

SELF_CI = """\
graph: { title: "t.c"
node: { title: "t.c:deep" label: "deep\\nt.c:4:12\\n208 bytes (static)" }
node: { title: "t.c:leaf" label: "leaf\\nt.c:5:13\\n0 bytes (static)" }
node: { title: "t.c:other" label: "other\\nt.c:6:13\\n4 bytes (static)" }
node: { title: "t.c:shallow" label: "shallow\\nt.c:7:12\\n0 bytes (static)" }
node: { title: "t.c:rec" label: "rec\\nt.c:12:13\\n8 bytes (static)" }
edge: { sourcename: "t.c:rec" targetname: "t.c:rec" label: "t.c:12:33" }
node: { title: "t.c:run_cb" label: "run_cb\\nt.c:13:13\\n8 bytes (static)" }
node: { title: "__indirect_call" label: "Indirect Call Placeholder" shape : ellipse }
edge: { sourcename: "t.c:run_cb" targetname: "__indirect_call" label: "t.c:13:31" }
node: { title: "t.c:task_a" label: "task_a\\nt.c:14:13\\n8 bytes (static)" }
edge: { sourcename: "t.c:task_a" targetname: "__indirect_call" label: "t.c:14:31" }
edge: { sourcename: "t.c:task_a" targetname: "t.c:rec" label: "t.c:14:47" }
node: { title: "t.c:task_b" label: "task_b\\nt.c:15:13\\n16 bytes (static)" }
edge: { sourcename: "t.c:task_b" targetname: "t.c:run_cb" label: "t.c:15:31" }
edge: { sourcename: "t.c:task_b" targetname: "__indirect_call" label: "t.c:15:45" }
node: { title: "start" label: "start\\nt.c:16:6\\n8 bytes (dynamic,bounded)" }
node: { title: "xTaskCreate" label: "xTaskCreate\\nt.h:1:6" shape : ellipse }
node: { title: "t.c:isr_x" label: "isr_x\\nt.c:25:13\\n12 bytes (static)" }
node: { title: "t.c:iterate" label: "iterate\\nt.c:30:13\\n8 bytes (static)" }
edge: { sourcename: "start" targetname: "xTaskCreate" label: "t.c:19:2" }
}
"""


SELF_ARM = """\
080549f4 <sniprintf>:
 80549f4:\tpush\t{r2, r3}
 80549f6:\tpush\t{r4, lr}
 80549f8:\tsub\tsp, #136\t@ 0x88
 80549fa:\tbl\t8054b64 <_svfiprintf_r>
 80549fe:\tbne.n\t8054a10 <sniprintf+0x1c>

08054b64 <_svfiprintf_r>:
 8054b64:\tstmdb\tsp!, {r4, r5, r6, r7, r8, r9, sl, fp, ip}
 8054b68:\tvpush\t{s16-s31}
 8054b6c:\tbx\tlr
"""

SELF_SYM = """\
080549f4 g     F .text\t00000040 sniprintf
080549f4 g     F .text\t00000040 snprintf
08054b64 g     F .text\t00000100 _svfiprintf_r
"""

SELF_CSKY = """\
0304b504 <sinf>:
 304b504:\tpush      \tr4, r15
 304b506:\tsubi      \tr14, r14, 8
 304b51e:\tbsr      \t0x304ed8c\t// 304ed8c <__subsf3>
 304b522:\tbt      \t0x304b548\t// 304b548 <sinf+0x44>
"""


def self_test():
    ok = True

    def check(cond, what):
        nonlocal ok
        print("%s %s" % ("ok  " if cond else "FAIL", what))
        ok = ok and cond

    with tempfile.TemporaryDirectory() as d:
        os.makedirs(os.path.join(d, "build"))
        for name, text in (("t.c", SELF_C), ("t.h", SELF_H)):
            with open(os.path.join(d, name), "w") as fh:
                fh.write(text)
        with open(os.path.join(d, "build", "t.ci"), "w") as fh:
            fh.write(SELF_CI)
        with open(os.path.join(d, "build", "t.d"), "w") as fh:
            fh.write("build/t.o: t.c t.h\n")
        g = Graph()
        check(g.load_dir(os.path.join(d, "build")) == 1, "one .ci file read")
        check(g.funcs["t.c:deep"].frame == 208 and g.funcs["t.c:deep"].name == "deep", "frame and name from a label")
        check(not g.defined("xTaskCreate"), "a declaration has no frame")
        check(g.funcs["start"].qual == "dynamic,bounded", "a bounded dynamic frame")
        check(base_name("find_name.constprop.0") == "find_name", "clone suffixes dropped")
        files, headers = compiled_sources(os.path.join(d, "build"), d)
        check(files == ["t.c"] and headers == ["t.h"], "sources and headers from the dependency file")
        model = CModel(d, files, headers).attach(g)
        check(model.struct("dev_t").member("ops")[1] == "ops_t", "a struct member's type")
        check(model.targets(("m", model.resolve_type("ops_t"), "go")) == {"t.c:deep", "t.c:shallow"},
              "designated and positional initializers bind a member")
        keys, _e = model.call_site("t.c:14:31")
        check(keys == [("m", model.resolve_type("ops_t"), "go")], "a call through board-style members: %s" % keys)
        keys, _e = model.call_site("t.c:23:31")
        check(keys == [("m", model.resolve_type("ops_t"), "go")], "a pointer call in an argument, at the outer call")
        ln = SELF_C.splitlines().index("static void task_d(void *p) { int i = 0; tab[st[i].scr]->go(1); }")
        keys, _e = model.call_site("t.c:%d:%d" % (ln + 1, SELF_C.splitlines()[ln].index("tab[") + 1))
        check(keys == [("m", model.resolve_type("ops_t"), "go")], "a subscript inside a subscript: %s" % keys)
        keys, _e = model.call_site("t.c:13:31")
        check(keys == [("p", "t.c:run_cb", 0)] and model.targets(keys[0]) == {"t.c:leaf"}, "a parameter bound by a call")
        keys, _e = model.call_site("t.c:15:45")
        check(model.targets(keys[0]) == {"t.c:other"}, "a macro expanded to a variable bound by an assignment")
        check(eval_c_int("( ( uint16_t ) 128U )", {}) == 128, "a cast and a suffix")
        check(eval_c_int("T_STACK * 2", {"T_STACK": "(64 + 16)"}) == 160, "a macro expanded")
        tasks = find_tasks(g, d, files, Table(), None, "", 4)
        check([(t[1], t[2]) for t in tasks] == [("a", None), ("b", 128)],
              "tasks found (without the preprocessor a macro stack stays unknown)")
        irqs = find_irqs(g, d, files, ["irq_install"])
        check([t for t, _w in irqs] == ["t.c:isr_x"], "interrupt handlers from the install calls: %s" % irqs)
        an = Analysis(g, model, Table(), DEFAULT_LIB_BYTES)
        b, path = an.depth("t.c:task_a")
        check(b == 8 + 208 and [t for t, _l in path] == ["t.c:task_a", "t.c:deep"],
              "the deepest path goes through the pointer: %d" % b)
        check("t.c:rec" in an.recursion, "recursion found")
        b, path = an.depth("t.c:task_b")
        check(b == 16 + 8 and [t for t, _l in path] == ["t.c:task_b", "t.c:run_cb"],
              "a callback parameter and a macro call: %d" % b)
        check(not model.targets(("m", model.resolve_type("screen_t"), "iter")),
              "a pointer to a compound literal has no callback targets")
        check(model.targets(("m", model.resolve_type("iter_t"), "each")) == {"t.c:iterate"} and
              model.targets(("p", "t.c:iterate", 0)) == {"t.c:leaf"},
              "a compound literal's callback member binds both the iterator and its visitor")
        model.binds.clear()
        an2 = Analysis(g, model, Table(), DEFAULT_LIB_BYTES)
        an2.depth("t.c:task_a")
        an2.depth("t.c:task_b")
        check(any(loc == "t.c:14:31" for (_c, loc) in an2.never), "a typed field nothing stores into is never called")
        check(any(loc == "t.c:15:45" for (_c, loc) in an2.unresolved), "an unbound pointer variable is reported")
        ft = FileText("u.c", "static bool (*start)(void);\nstatic void a(void)\n{\n}\nvoid b(void)\n{\n}\n")
        check(ft.statics == {"a"}, "static definitions told from global ones: %s" % ft.statics)
        model.scan_types(ft)
        check(not model.is_function("start", ft) and model.is_function("start", FileText("w.c", "")),
              "a file's pointer variable shadows another file's function of that name")
        body = "void start(int cfg, void (*cb)(void))\n{\n\tcb();\n}\n"
        fx, fy = FileText("x.c", "static " + body), FileText("y.c", body)
        kx, ky = (model.chain_key(f, f.code.index("cb();"), "cb") for f in (fx, fy))
        check(kx == ("p", "x.c:start", 1) and ky == ("p", "start", 1),
              "two files' static functions of one name keep their parameters apart: %s %s" % (kx, ky))
        # what an expression stores into a pointer: the branches of a conditional, never what it compares
        fv = FileText("v.c", "void f(void)\n{\n}\n")

        def stored(e):
            return sorted(r[1][-1] for r in map(model.resolve, model.value_refs(fv, 0, e)) if r[0] == "key")
        check(stored("p != NULL ? a : b") == ["a", "b"], "a conditional stores its branches, not its test: %s" %
              stored("p != NULL ? a : b"))
        check(stored("p ? a : q ? b : c") == ["a", "b", "c"], "a nested conditional: %s" % stored("p ? a : q ? b : c"))
        check(stored("d->count != NULL ? d->count() : 0") == ["d"],
              "a called member is not stored: %s" % stored("d->count != NULL ? d->count() : 0"))
        check(stored("a == b") == [] and stored("a->x < b->y") == [] and stored("a && b") == [] and stored("!a") == [],
              "a comparison or a logical operator stores a number, not a pointer")
        check(stored("a->go") == ["go"] and stored("(cb_t)a") == ["a"], "a plain chain or a cast is stored as before")
        # a variable's type when it isn't first in its declaration
        fl = FileText("l.c", "static ops_t one, two;\nvoid f(void)\n{\n\ttwo.go = 0;\n}\n")
        check(model.ident_type(fl, fl.code.index("two.go"), "two") == "ops_t",
              "a variable declared later in a list has the list's type")
        # a macro call in an if's condition: the statement ends at the condition's bracket, not at a semicolon after it
        tc = "if (M(x)) {\n\ta = 1;\n}\nb = 2;"
        check(CModel.decl_end(tc, tc.index("M(")) == tc.index(") {"),
              "a macro call in a condition ends at the condition: %d" % CModel.decl_end(tc, tc.index("M(")))
        # a type named by a macro, a number member between two pointers, and a call through what looks like a number
        fm = FileText("m.c", "typedef struct {\n\tvoid (*power)(void);\n} a_gps_t;\n#define gps_t a_gps_t\n"
                      "typedef struct {\n\tuint8_t level;\n} view_t;\nvoid f(const gps_t *g)\n{\n\tg->power();\n}\n")
        model.scan_types(fm)
        power = model.chain_key(fm, fm.code.index("g->power"), "g->power")
        check(power == ("m", model.resolve_type("a_gps_t"), "power"), "a type named by a macro: %s" % (power,))
        level = ("m", model.resolve_type("view_t"), "level")
        model.bind(level, ("fns", ("t.c:leaf",)))
        model.bind(power, ("key", level))
        check(model.targets(power) == set(), "stores into a number member are not followed")
        check(model.targets(level) == {"t.c:leaf"}, "a call through a member taken for a number keeps its targets")
        # a function with no node (LTO inlined it) is still one; a pointer declared under its name is not. An argument
        # in the call that returns the pointer's struct
        fi = FileText("i.c", "void f(const ops_t *o)\n{\n\tgone(o->go());\n}\n")
        fp = FileText("p.c", "void f(void)\n{\n\tvoid (*gone)(void) = 0;\n\tgone();\n}\n")
        model.global_in["gone"] = {"other.c"}
        check(model.is_function("gone", fi) and not model.is_function("gone", fp),
              "an inlined function is a function, a local pointer of its name is not")
        m = CALLBASE_RE.match("scheme(type)->go(key)")
        check(m is not None and m.group(1, 2) == ("scheme", "go"), "a call through what a function with arguments returns")
        t = Table()
        t.ptr["go"] = ["leaf"]
        an3 = Analysis(g, model, t, DEFAULT_LIB_BYTES)
        check(an3.depth("t.c:task_a")[0] == 8 + 8, "a table entry names the target")
    dis = Disasm(SELF_ARM, SELF_SYM)
    check(dis.depth("snprintf") == (8 + 8 + 136 + 4 * 9 + 4 * 16, ["sniprintf", "_svfiprintf_r"]),
          "Thumb disassembly: push, sub sp, vpush, a call, an alias: %s" % (dis.depth("snprintf"),))
    dis = Disasm(SELF_ARM, SELF_SYM, {"_svfiprintf_r": 10})
    check(dis.depth("snprintf")[0] == 8 + 8 + 136 + 10, "a lib line fixes a function inside the disassembly")
    dis = Disasm(SELF_CSKY, "")
    check(dis.depth("sinf") == (16, ["sinf"]) and dis.funcs[0x304b504][1] == 16 and
          dis.funcs[0x304b504][2] == {0x304ed8c},
          "C-SKY disassembly: push, subi, bsr")
    self_test_fpu(check)
    print("stack_check self-test: %s" % ("passed" if ok else "FAILED"))
    return 0 if ok else 1


SELF_FP = """\
00001000 <deep>:
 1000:\tvmul.f32\ts0, s0, s1
 1004:\tbx\tlr

00001010 <leaf>:
 1010:\tpush\t{r4, lr}
 1012:\tpop\t{r4, pc}

00001020 <cut>:
 1020:\tpush\t{r4, lr}
 1022:\tbl\t1000 <deep>

00001030 <handle>:
 1030:\tpush\t{r4, lr}
 1032:\tpop\t{r4, pc}

00001040 <handle>:
 1040:\tvadd.f32\ts0, s0, s1
 1044:\tbx\tlr

00001050 <ghost.constprop.0>:
 1050:\tbx\tlr
"""

# Two files' static handle(): the symbol table lists the one without floating point first
SELF_FP_SYM = """\
00000000 l    df *ABS*\t00000000 
00001030 l     F .text\t00000004 handle
00001040 l     F .text\t00000006 handle
00001050 l     F .text\t00000002 ghost.constprop.0
"""


def self_test_fpu(check):
    """The FPU's share of the port overhead and the generated sizes"""
    with tempfile.TemporaryDirectory() as d:
        os.makedirs(os.path.join(d, "build"))
        for name, text in (("t.c", SELF_C), ("t.h", SELF_H)):
            with open(os.path.join(d, name), "w") as fh:
                fh.write(text)
        with open(os.path.join(d, "build", "t.ci"), "w") as fh:
            fh.write(SELF_CI)
        with open(os.path.join(d, "build", "t.d"), "w") as fh:
            fh.write("build/t.o: t.c t.h\n")
        g = Graph()
        g.load_dir(os.path.join(d, "build"))
        files, headers = compiled_sources(os.path.join(d, "build"), d)
        model = CModel(d, files, headers).attach(g)
        dis = Disasm(SELF_FP, SELF_FP_SYM, {"cut": 8})
        an = Analysis(g, model, Table(), DEFAULT_LIB_BYTES, dis)
        fp = an.fpu_use("t.c:task_a")
        check(fp is not None and fp[0] == ["t.c:task_a", "t.c:deep"] and fp[1] == ["deep"],
              "a task reaching a floating point instruction through a pointer: %s" % (fp,))
        check(an.fpu_use("t.c:task_b") is None, "a task whose functions have none: %s" % (an.fpu_use("t.c:task_b"),))
        check(dis.fpu_path("cut") == ["cut", "deep"], "the walk goes through a lib line's cut: %s" % dis.fpu_path("cut"))
        check(dis.fpu_path("nowhere") is None and dis.fpu_path("leaf") == [], "no code, and code without one")
        g2 = Graph()
        g2.funcs["b.c:handle"] = Func("b.c:handle", "handle", "b.c", 1, 8, "static")
        g2.index()
        check(Analysis(g2, model, Table(), DEFAULT_LIB_BYTES, dis).fpu_of("b.c:handle") == ["handle"],
              "a static function of a name two files use: either copy's floating point counts")
        check(dis.depth("handle") == (8, ["handle"]), "the deeper copy of a name: %s" % (dis.depth("handle"),))
        an.frame("ghost")
        an.frame("phantom")
        check(an.guessed == {"ghost"}, "a frame guessed for code in the image, not for a name it hasn't: %s" %
              an.guessed)
        t = Table()
        t.fpu.add("leaf")
        check(Analysis(g, model, t, DEFAULT_LIB_BYTES, dis).fpu_use("t.c:task_b")[1] == ["leaf (the table)"],
              "a table fpu line")
        t.fpu.update(("cut", "fpu_name_in_no_source"))
        check(t.unknown_fpu(g, dis, d) == ["fpu_name_in_no_source"], "an fpu name nothing has: %s" %
              t.unknown_fpu(g, dis, d))
        tf = os.path.join(d, "edges.txt")
        with open(tf, "w") as fh:
            fh.write("extern a 0\nnofpu @a @b\n")
        try:
            Table().load(tf)
            check(False, "a nofpu name without its extern line refused")
        except SystemExit as e:
            check("@b" in str(e) and "@a" not in str(e), "a nofpu name without its extern line refused: %s" % e)
        an.depth("t.c:task_a")
        an.depth("t.c:task_b")
        check(not an.incomplete("t.c:task_b") and an.incomplete("t.c:task_a") == ["recursion through rec"],
              "a chain that may be short: recursion: %s" % an.incomplete("t.c:task_a"))
        # head > mid > head, head > far: a task that enters the cycle at mid after another entered at head still gets
        # far's bytes; and a frame of unknown size
        g3 = Graph()
        for n, b, q in (("t1", 0, "static"), ("t2", 0, "static"), ("head", 40, "static"), ("mid", 8, "static"),
                        ("far", 900, "static"), ("vla", 16, "dynamic"), ("t3", 0, "static")):
            g3.funcs[n] = Func(n, n, "c.c", 1, b, q)
        g3.edges = {"t1": [("head", "")], "t2": [("mid", "")], "head": [("mid", ""), ("far", "")],
                    "mid": [("head", "")], "t3": [("vla", "")]}
        g3.index()
        an3 = Analysis(g3, model, Table(), DEFAULT_LIB_BYTES, dis)
        check((an3.depth("t1")[0], an3.depth("t2")[0]) == (940, 948), "a cycle entered at two functions: %s" %
              ((an3.depth("t1")[0], an3.depth("t2")[0]),))
        an3.depth("t3")
        check(an3.incomplete("t3") == ["vla's frame grows at run time"], "a chain that may be short: a growing frame")
        t = Table()
        t.recursion.add("rec")
        an4 = Analysis(g, model, t, DEFAULT_LIB_BYTES, dis)
        an4.depth("t.c:task_a")
        t2 = Table()
        t2.recursion.add("t.c:rec")
        an5 = Analysis(g, model, t2, DEFAULT_LIB_BYTES, dis)
        an5.depth("t.c:task_a")
        check(an4.incomplete("t.c:task_a") == [] and an5.incomplete("t.c:task_a") == [],
              "recursion the table bounds, by name or by file and name")
        check(an4.charge("t.c:task_a") == [], "a plain recursion line adds nothing")
        t3 = Table()
        t3.recursion.add("t.c:rec")
        t3.charged.add("t.c:rec")
        an6 = Analysis(g, model, t3, DEFAULT_LIB_BYTES, dis)
        an6.depth("t.c:task_a")
        check(an6.incomplete("t.c:task_a") == [] and an6.depth("t.c:task_a")[0] == 8 + 208 and
              an6.charge("t.c:task_a") == [] and an6.charge("t.c:task_b") == [],
              "a charged cycle off the deepest chain adds nothing: %s" % (an6.depth("t.c:task_a"),))
        check(an6.depth("t.c:rec")[0] == 8 + 8 and an6.charge("t.c:rec") == [("rec", 8)],
              "a charged cycle on the deepest chain adds its frames: %s" % (an6.depth("t.c:rec"),))
        an6.cache.pop("cycle_cost")
        an6.CYCLE_NODES = 0
        try:
            an6.cycle_cost("t.c:rec")
            check(False, "a charged cycle over the size cap refused")
        except ValueError as e:
            check("more than 0" in str(e), "a charged cycle over the size cap refused: %s" % e)
        with open(tf, "w") as fh:
            fh.write("recursion-charged t.c:rec\n")
        t4 = Table()
        t4.load(tf)
        check(t4.charged == {"t.c:rec"} and t4.recursion == {"t.c:rec"}, "a recursion-charged line read")
        model.binds.clear()
        an2 = Analysis(g, model, Table(), DEFAULT_LIB_BYTES, dis)
        an2.depth("t.c:task_b")
        fp = an2.fpu_use("t.c:task_b")
        check(fp is not None and "unresolved" in fp[1][0], "an unresolved pointer call counts as the FPU: %s" % (fp,))
        check(an2.incomplete("t.c:task_b") == ["an unresolved pointer call at t.c:13:31"],
              "a chain that may be short: an unresolved call: %s" % an2.incomplete("t.c:task_b"))
        check(Analysis(g, model, Table(), DEFAULT_LIB_BYTES).fpu_of("t.c:leaf") is not None,
              "without a disassembly every function counts as the FPU")
        check(stack_words(1624 + 72 + 128, 4) == 456 and stack_words(1625 + 72 + 128, 4) == 458,
              "sizes in words, rounded up to 8 bytes")
        h = os.path.join(d, "gen", "stack_sizes.h")
        rows = [("ui", 1824, 2064, None, "", True, "ui_task"), ("radio", 2509, 3104, None, "", True, "radio_task")]
        r1 = write_sizes(h, "t", rows, 4)
        with open(h) as fh:
            text = fh.read()
        mtime = os.stat(h).st_mtime_ns
        r2 = write_sizes(h, "t", rows, 4)
        check(r1 is True and r2 is False and "RTOS_STACK_SIZE(ui_task, 456)\n" in text and
              "RTOS_STACK_SIZE(radio_task, 628)\n" in text and os.stat(h).st_mtime_ns == mtime,
              "the sizes list, rewritten only when it changes")
        check(write_sizes(h, "t", [("a", 8, 8, None, "", True, "t"), ("b", 8, 8, None, "", True, "t")], 4) == 2,
              "two tasks of one entry refused")
        write_sizes(h, "t", [("ui", 1824, 1824, 2104, "x", True, "ui_task"),
                             ("radio", 2509, 2512, 2000, "y", True, "radio_task"),
                             ("i2sp", 300, 1024, None, "", False, "i2sp_task")], 4)
        with open(h) as fh:
            text = fh.read()
        check("RTOS_STACK_SIZE(ui_task, 526)\n" in text and "RTOS_STACK_SIZE(radio_task, 628)\n" in text,
              "a task with an incomplete graph keeps its fixed size, or its need when that is more")
        check("i2sp" not in text, "a task without RTOS_STACK's symbols is left out of the list")
        sym = ("20000000 g     O .ccmbss\t00000400 ui_task_stack\n"
               "00000100 g       *ABS*\t00000000 ui_task_stack_words\n"
               "00000000         *UND*\t00000000 gps_task_stack\n"
               "00000000         *UND*\t00000000 gps_task_stack_words\n"
               "20000400 g     O .ccmbss\t00000040 other_stack\n")
        check(Disasm("", sym).task_stacks() == {"ui_task": 1024, "gps_task": None},
              "the tasks' stacks from the image's symbols, and those it has yet to get")
        # LTO: a call to a split-off part with no frame of its own stays a call to that part, never to the function it
        # was split from (that made trim_store call itself)
        g = Graph()
        parse_ci('node: { title: "/tmp/a.ltrans5.o:trim" label: "trim\\nui.c:5:13\\n8 bytes (static)" }\n'
                 'node: { title: "trim.part.0.lto_priv.0" label: "trim.part.0\\nui.c:5:13" }\n'
                 'edge: { sourcename: "/tmp/a.ltrans5.o:trim" targetname: "trim.part.0.lto_priv.0" }\n'
                 'node: { title: "bat.lto_priv.1.lto_priv.0" label: "bat\\nb.h:3:1\\n16 bytes (static)" }\n'
                 'node: { title: "bat.lto_priv.1" label: "bat\\nb.h:3:1" }\n'
                 'edge: { sourcename: "/tmp/a.ltrans5.o:trim" targetname: "bat.lto_priv.1" }\n', g.funcs, g.edges)
        g.index()
        dst = [t for t, _l in g.edges["/tmp/a.ltrans5.o:trim"]]
        check(dst == ["trim.part.0.lto_priv.0", "bat.lto_priv.1.lto_priv.0"],
              "LTO: a split-off part isn't its parent, a promoted inline is its definition: %s" % dst)
        check(lto_clone("/b/x/lto-cache/ltrans0015.o:get.lto_priv.0") == "get" and
              lto_clone("/tmp/cc94x8YG.ltrans15.o:get.lto_priv.0") == "get",
              "a partition's prefix, from a temporary file or the incremental cache")

def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--build", help="build directory with the .ci files and objects")
    ap.add_argument("--root", default=".", help="source tree root (default: the current directory)")
    ap.add_argument("--cc", help="the compiler, to evaluate stack size macros with its preprocessor")
    ap.add_argument("--cflags", help="the build's compile flags (defines and include paths)")
    ap.add_argument("--objdump", help="objdump for the target: frames of code without a call graph (with --elf)")
    ap.add_argument("--elf", help="the linked image")
    ap.add_argument("--edges", default=os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                                     "stack_check_edges.txt"))
    ap.add_argument("--overhead", type=int, default=0, help="bytes the RTOS port saves on a task stack")
    ap.add_argument("--overhead-nofpu", type=int,
                    help="bytes it saves on the stack of a task that never runs a floating point instruction "
                    "(default: --overhead for every task)")
    ap.add_argument("--write-sizes", metavar="HEADER",
                    help="write each task's own stack size into HEADER (RTOS_STACK_SIZE lines, core/app/task_stacks.c) "
                    "instead of checking")
    ap.add_argument("--margin", type=int, default=128, help="bytes that must stay free (default 128)")
    ap.add_argument("--word", type=int, default=4, help="bytes per stack word (default 4)")
    ap.add_argument("--lib-default", type=int, default=DEFAULT_LIB_BYTES,
                    help="bytes for a function without call graph that the table doesn't list (default %d)" %
                    DEFAULT_LIB_BYTES)
    ap.add_argument("--irq-stack", type=int, default=0,
                    help="bytes of the stack the interrupt handlers run on, one at a time (0: not checked)")
    ap.add_argument("--irq-stack-symbols", metavar="BOTTOM,TOP",
                    help="that stack's size from two ELF symbols, its ends (instead of --irq-stack)")
    ap.add_argument("--irq-register", action="append",
                    help="function whose last argument is an interrupt handler (repeatable)")
    ap.add_argument("--startup-stack-symbols", metavar="BOTTOM,TOP",
                    help="the start-up stack's ends in the ELF: check --startup-entry against it (0: not checked)")
    ap.add_argument("--startup-entry", default="main", help="the code that runs on the start-up stack (default main)")
    ap.add_argument("--label", help="name in the report (default: the build directory's)")
    ap.add_argument("--report-only", action="store_true", help="report tasks over their stack, exit 0")
    ap.add_argument("--cache", metavar="FILE",
                    help="keep the search here; a run with the same inputs reports from it without searching again")
    ap.add_argument("--model", metavar="FILE", help="the source model, made by a run with --model-only")
    ap.add_argument("--model-only", action="store_true",
                    help="make the source model into --model and stop: needs the objects, not the image or call graph")
    ap.add_argument("--path-len", type=int, default=40)
    ap.add_argument("--max-unresolved", type=int, default=400)
    ap.add_argument("-v", "--verbose", action="store_true", help="every task's path with frames, and more")
    ap.add_argument("--self-test", action="store_true", help="check the parser and the search on a fixture")
    args = ap.parse_args()
    if args.self_test:
        return self_test()
    if not args.build:
        ap.error("--build is required (or --self-test)")
    return run(args)


if __name__ == "__main__":
    sys.exit(main())
