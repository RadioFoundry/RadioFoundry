#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Check that host code names protocol command numbers in one place, and that those places agree with the firmware.

    tools/check_protocol_ids.py

Two protocols carry a command number in every frame: the debug link (core/debuglink/dl_frame.h and debuglink_proto.h, DL_CMD_*) and
MMDVM (core/hotspot/mmdvm.h, MMDVM_*). Host tools and tests take the numbers by name from one Python module each:
tools/rfoundry_debug.py and tools/bench/mmdvm_cmd.py. This checks that

- every DL_CMD_<NAME> has <NAME> in rfoundry_debug.py with the same value, and the reverse for each name there that
  the header has;
- every name in mmdvm_cmd.py is an MMDVM_<NAME> of the header with the same value;
- each module's UNUSED_COMMAND is no command's number;
- no other Python file under tests/, tools/ and boards/ sends a command by number: a literal as the first argument of
  request(), frame() or split_request(), or an assignment of a known command name to a literal;
- the installable rfoundry package (tools/rfoundry/rfoundry), which ships without tools/, names debug link commands
  CMD_<NAME>, each with DL_CMD_<NAME>'s value.

Exit status 0 when all hold, 1 otherwise.
"""
import ast
import os
import re
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
DL_HEADERS = ("core/debuglink/dl_frame.h", "core/debuglink/debuglink_proto.h")
DL_HEADER = "the debug link headers"
DL_MODULE = "tools/rfoundry_debug.py"
MMDVM_HEADER = "core/hotspot/mmdvm.h"
MMDVM_MODULE = "tools/bench/mmdvm_cmd.py"
SCAN = ("tests", "tools", "boards")      # boards/<b>/hil: a radio's own HIL tests
PACKAGE = "tools/rfoundry/rfoundry"
SEND_CALLS = {"request", "frame", "split_request"}
# Other protocols with a command byte of their own, outside this check: the boot stub's (stub/) and the radio's
# serial bootloader's (serial_loader.py), the AnyTone update loader's, whose frame() takes a flash address, and the
# vendor USB protocol's (rfoundry/usbymodem.py: the stock firmware's read commands, 'G', 'R', 'V')
SKIP_DIRS = {"stub", "__pycache__", "node_modules", ".venv"}
SKIP_FILES = {"tools/serial_loader.py", "tools/anytone_update.py", "tools/rfoundry/tests/test_anytone.py",
              "tools/rfoundry/rfoundry/usbymodem.py", "tools/rfoundry/rfoundry/fakeymodem.py",
              "tools/rfoundry/tests/test_usbymodem.py"}
# KISS (tools/aprs_gate.py) has command numbers from its own standard
KISS_FILES = {"tools/aprs_gate.py"}
CMD_NAME = re.compile(r"(^|_)(CMD|COMMAND)(_|$)")


def read(path):
    return open(os.path.join(ROOT, path), encoding="utf-8").read()


def module_ints(path):
    """{name: int} for the module-level constants of a Python file (plain and tuple assignments, import aliases skipped)"""
    out = {}
    for node in ast.parse(read(path)).body:
        if not isinstance(node, ast.Assign):
            continue
        for tgt in node.targets:
            names = [tgt] if isinstance(tgt, ast.Name) else list(tgt.elts) if isinstance(tgt, ast.Tuple) else []
            vals = [node.value] if isinstance(tgt, ast.Name) else \
                list(node.value.elts) if isinstance(node.value, ast.Tuple) else []
            if isinstance(node.value, ast.Call) and getattr(node.value.func, "id", "") == "range" and \
                    isinstance(tgt, ast.Tuple):
                a = [x.value for x in node.value.args]
                vals = [ast.Constant(v) for v in range(*a)]
            for n, v in zip(names, vals):
                if isinstance(n, ast.Name) and isinstance(v, ast.Constant) and isinstance(v.value, int):
                    out[n.id] = v.value
    return out


def check_dl(errors):
    cmds = {n: int(v, 0) for n, v in re.findall(r"\bDL_CMD_([A-Z0-9_]+)\s*=\s*(0x[0-9A-Fa-f]+|\d+)", "".join(read(h) for h in DL_HEADERS))}
    py = module_ints(DL_MODULE)
    for name, val in cmds.items():
        if name not in py:
            errors.append(f"{DL_MODULE}: no {name} (DL_CMD_{name} = 0x{val:02X})")
        elif py[name] != val:
            errors.append(f"{DL_MODULE}: {name} = 0x{py[name]:02X}, {DL_HEADER} has 0x{val:02X}")
    if py.get("UNUSED_COMMAND") in cmds.values():
        errors.append(f"{DL_MODULE}: UNUSED_COMMAND 0x{py['UNUSED_COMMAND']:02X} is a command")
    return cmds, len(cmds)


def check_mmdvm(errors):
    defs = {n: int(v, 0) for n, v in re.findall(r"^#define\s+MMDVM_([A-Z0-9_]+)\s+(0x[0-9A-Fa-f]+|\d+)\b",
                                                read(MMDVM_HEADER), re.M)}
    py = module_ints(MMDVM_MODULE)
    for name, val in py.items():
        if name == "UNUSED_COMMAND":
            continue
        if name not in defs:
            errors.append(f"{MMDVM_MODULE}: {name} has no MMDVM_{name} in {MMDVM_HEADER}")
        elif defs[name] != val:
            errors.append(f"{MMDVM_MODULE}: {name} = 0x{val:02X}, {MMDVM_HEADER} has 0x{defs[name]:02X}")
    cmds = {v for n, v in py.items() if n not in ("UNUSED_COMMAND", "FRAME_START")}
    if py.get("UNUSED_COMMAND") in cmds:
        errors.append(f"{MMDVM_MODULE}: UNUSED_COMMAND 0x{py['UNUSED_COMMAND']:02X} is a command")
    return set(py) - {"UNUSED_COMMAND"}, len(py) - 1


def literal_int(node):
    return isinstance(node, ast.Constant) and isinstance(node.value, int) and not isinstance(node.value, bool)


def assigns(tree):
    """[(lineno, name, value)] for the module-level names a file sets to an int literal"""
    out = []
    for node in tree.body:
        if not isinstance(node, ast.Assign):
            continue
        for tgt in node.targets:
            tn = [tgt] if isinstance(tgt, ast.Name) else list(tgt.elts) if isinstance(tgt, ast.Tuple) else []
            vs = [node.value] if isinstance(tgt, ast.Name) else \
                list(node.value.elts) if isinstance(node.value, ast.Tuple) else []
            out += [(node.lineno, n.id, v.value) for n, v in zip(tn, vs) if isinstance(n, ast.Name) and literal_int(v)]
    return out


def scan(errors, names, dl_cmds):
    owners = {os.path.join(ROOT, DL_MODULE), os.path.join(ROOT, MMDVM_MODULE)}
    files = 0
    for top in SCAN:
        for d, subdirs, fs in os.walk(os.path.join(ROOT, top)):
            subdirs[:] = [s for s in subdirs if s not in SKIP_DIRS]
            for f in fs:
                path = os.path.join(d, f)
                if not f.endswith(".py") or path in owners:
                    continue
                try:
                    tree = ast.parse(open(path, encoding="utf-8").read())
                except SyntaxError:
                    continue
                rel = os.path.relpath(path, ROOT)
                if rel in SKIP_FILES:
                    continue
                files += 1
                in_package = rel.startswith(PACKAGE + os.sep)
                for node in ast.walk(tree):
                    if isinstance(node, ast.Call) and node.args and literal_int(node.args[0]):
                        fn = node.func.attr if isinstance(node.func, ast.Attribute) else getattr(node.func, "id", "")
                        if fn in SEND_CALLS:
                            errors.append(f"{rel}:{node.lineno}: {fn}(0x{node.args[0].value:02X}, ...): "
                                          "name the command (rfoundry_debug.py or mmdvm_cmd.py)")
                for line, name, val in assigns(tree):
                    if in_package:
                        if name.startswith("CMD_") and name[4:] in dl_cmds and dl_cmds[name[4:]] != val:
                            errors.append(f"{rel}:{line}: {name} = 0x{val:02X}, {DL_HEADER} has "
                                          f"0x{dl_cmds[name[4:]]:02X}")
                        elif name.startswith("CMD_") and name[4:] not in dl_cmds:
                            errors.append(f"{rel}:{line}: {name}: no DL_CMD_{name[4:]} in {DL_HEADER}")
                    elif CMD_NAME.search(name) and not name.startswith("ST_") and rel not in KISS_FILES:
                        errors.append(f"{rel}:{line}: {name} = {val:#04x}: a command number; import it by name "
                                      "(rfoundry_debug.py or mmdvm_cmd.py)")
                    elif name in names:
                        errors.append(f"{rel}:{line}: {name} = {val:#04x}: import it "
                                      "(rfoundry_debug.py or mmdvm_cmd.py)")
    return files


def main():
    errors = []
    dl_cmds, n_dl = check_dl(errors)
    mm_names, n_mm = check_mmdvm(errors)
    files = scan(errors, (set(dl_cmds) | mm_names | {"SFR_DEBUG"}) - {"STATUS"}, dl_cmds)
    for e in errors:
        print(e)
    if errors:
        print(f"check_protocol_ids: {len(errors)} problem(s)")
        return 1
    print(f"check_protocol_ids: {n_dl} debug link and {n_mm} MMDVM numbers agree; {files} files send by name")
    return 0


if __name__ == "__main__":
    sys.exit(main())
