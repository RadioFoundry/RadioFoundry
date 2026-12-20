#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The host tool's update route (tools/rfoundry/rfoundry/anytone.py) against the update mode's real protocol engine
(appUpdateSim, built from core/appupdate/app_update.c): every board whose update mode RadioFoundry serves (board.mk
BOARD_APP_UPDATE) is opened with the hello its registry entry names, identified as one of its models, and written an
image that must land at its own address. Run by `make -C tests/host`."""
import os
import re
import random
import select
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..")
sys.path.insert(0, os.path.join(ROOT, "tools", "rfoundry"))
from rfoundry import anytone  # noqa: E402
from rfoundry import boards  # noqa: E402

FIRST = 0x0800C000		# the simulator's window (appUpdateSim.c)
END = 0x08200000


class PipePort:
    """A serial-port look-alike over the simulator's stdin / stdout"""

    def __init__(self, proc):
        self.proc = proc
        self.fd = proc.stdout.fileno()

    def write(self, b):
        self.proc.stdin.write(b)
        self.proc.stdin.flush()

    def read(self, n):
        r, _, _ = select.select([self.fd], [], [], 0.02)
        return os.read(self.fd, n) if r else b""

    def reset_input_buffer(self):
        while select.select([self.fd], [], [], 0)[0]:
            if not os.read(self.fd, 65536):
                break


def served_boards():
    out = []
    for b in sorted(os.listdir(os.path.join(ROOT, "boards"))):
        mk = os.path.join(ROOT, "boards", b, "board.mk")
        if os.path.isfile(mk) and any(line.split() == ["BOARD_APP_UPDATE", ":=", "y"] for line in open(mk)):
            out.append(b)
    return out


def identity(board_id):
    """The model and version the board's hal_app_update_t gives, from its sources"""
    d = os.path.join(ROOT, "boards", board_id)
    for f in sorted(os.listdir(d)):
        if f.endswith(".c"):
            src = open(os.path.join(d, f)).read()
            m = re.search(r"hal_app_update_t\s+\w+\s*=\s*\{(.*?)\n\};", src, re.S)
            if m:
                model = re.search(r'\.model\s*=\s*"([^"]*)"', m.group(1))
                # a model the board reads at start-up (its factory record): the array's default, what the simulator runs
                var = re.search(r"\.model\s*=\s*(\w+)\s*,", m.group(1))
                if model is None and var:
                    model = re.search(r'char\s+%s\s*\[\w*\]\s*=\s*"([^"]*)"' % var.group(1), src)
                version = re.search(r'\.version\s*=\s*"([^"]*)"', m.group(1))
                if model and version:
                    return model.group(1), version.group(1)
    raise SystemExit("app_update_wire_check: boards/%s has no hal_app_update_t with a model and version" % board_id)


def check(sim, board_id):
    board = boards.get(board_id)
    want_model, want_version = identity(board_id)
    rnd = random.Random(board_id)
    image = bytes(rnd.randrange(256) for _ in range(150 * 1024 + 7))
    with tempfile.TemporaryDirectory(prefix="rfoundry-appupd-") as d:
        out = os.path.join(d, "nand.bin")
        proc = subprocess.Popen([sim, out, want_model, want_version], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        radio = anytone.Radio(PipePort(proc), log=lambda *a: None, hello=anytone.hello_of(board))
        radio.hello()
        model, hw, version = radio.identify()
        if (model, version) != (want_model, want_version):
            raise SystemExit("%s: identity %r %r, the board gives %r %r" % (board_id, model, version, want_model,
                                                                            want_version))
        anytone.check_radio(board, model)	# one of the registry's models for the board
        radio.write(FIRST, image)
        proc.stdin.close()
        if proc.wait(timeout=10) != 0:
            raise SystemExit("%s: the simulator did not end with the write done" % board_id)
        nand = open(out, "rb").read()
    pad = -len(image) % anytone.CHUNK
    if nand[:len(image)] != image or nand[len(image):len(image) + pad] != bytes(pad):
        raise SystemExit("%s: the image did not land at its own address" % board_id)
    print("app_update_wire_check: %s ok (%s %s, %d frames)" % (board_id, model, version, anytone.frames_needed(len(image))))


def main():
    sim = sys.argv[1]
    served = served_boards()
    if not served:
        raise SystemExit("app_update_wire_check: no board serves the update mode")
    for b in served:
        check(sim, b)


if __name__ == "__main__":
    main()
