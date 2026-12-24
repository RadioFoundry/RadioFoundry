# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The image stamp (rfoundry/stamp.py, docs/spec/image-stamp.md): finding and filling the record, which model an
installer picks, the registry's look models, and the installers that write it (rfoundry's update mode route,
stubtool --write-app). No serial port.

    python3 -m unittest discover -s tools/rfoundry/tests -v        (tools/ci.sh runs this)
"""
import contextlib
import hashlib
import io
import os
import random
import struct
import sys
import tempfile
import unittest
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
sys.path.insert(0, HERE)
import home  # noqa: E402,F401 (the settings folder in a temporary folder)
from rfoundry import anytone as at, boards, cli, debuglink, manifest as mf, stamp  # noqa: E402

BLANK = stamp.MAGIC + bytes([stamp.VERSION, 0, 0, 0]) + bytes(16)


def image(n=6000, at_off=0x400, seed=2, head=b""):
    data = bytearray(random.Random(seed).getrandbits(8) for _ in range(n))
    data[:len(head)] = head
    data[at_off:at_off + stamp.SIZE] = BLANK
    return bytes(data)


# a board that stamps: its registry entry gives look models
STAMPED = next((b for b in boards.BOARDS.values() if b.stamp), None)


class Record(unittest.TestCase):
    def test_find_by_search_and_by_manifest(self):
        img = image()
        self.assertEqual(stamp.find(img), 0x400)
        self.assertEqual(stamp.find(img, {"stamp": {"offset": 0x400, "size": 32}}), 0x400)
        self.assertIsNone(stamp.find(bytes(100)))
        with self.assertRaises(stamp.StampError):
            stamp.find(img, {"stamp": {"offset": 0x404, "size": 32}})
        with self.assertRaises(stamp.StampError):
            stamp.find(img + BLANK)

    def test_patch_fills_the_model_only(self):
        img = image()
        out = stamp.patch(img, "Look-B")
        self.assertEqual(len(out), len(img))
        self.assertEqual(out[:0x410], img[:0x410])
        self.assertEqual(out[0x410:0x420], b"Look-B".ljust(16, b"\0"))
        self.assertEqual(out[0x420:], img[0x420:])
        self.assertEqual(stamp.read(out, 0x400), "Look-B")
        self.assertEqual(stamp.read(img, 0x400), "")
        self.assertIs(stamp.patch(img, None), img)
        self.assertEqual(stamp.read(stamp.patch(out, "Look-C"), 0x400), "Look-C")

    def test_refusals(self):
        img = image()
        for bad in ("", "x" * 16, "café", "a\tb"):
            with self.assertRaises(stamp.StampError):
                stamp.patch(img, bad)
        with self.assertRaises(stamp.StampError):
            stamp.patch(bytes(100), "Look-B")
        other = bytearray(img)
        other[0x40C] = 2
        with self.assertRaises(stamp.StampError):
            stamp.patch(bytes(other), "Look-B")
        self.assertEqual(stamp.read(bytes(other), 0x400), "")


class Header(unittest.TestCase):
    def test_matches_the_firmware(self):
        """core/app/image_stamp.h: the record the firmware builds, when the tree is there (not in the executable)"""
        h = os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(HERE))), "core", "app", "image_stamp.h")
        if not os.path.isfile(h):
            self.skipTest("no source tree")
        import re
        text = open(h).read()
        self.assertEqual(re.search(r'IMAGE_STAMP_MAGIC\s+"(\w+)"', text).group(1).encode(), stamp.MAGIC)
        self.assertEqual(int(re.search(r"IMAGE_STAMP_VERSION\s+(\d+)u", text).group(1)), stamp.VERSION)
        self.assertEqual(int(re.search(r"IMAGE_STAMP_MODEL_MAX\s+(\d+)u", text).group(1)), stamp.SIZE - stamp.MODEL_AT)
        self.assertEqual(stamp.MODEL_MAX, stamp.SIZE - stamp.MODEL_AT - 1)


class Choice(unittest.TestCase):
    ST = {"default": "R-1", "looks": {"b": "B-1", "c": "C-1"}, "identity": {"ANS-B": "B-1"}}

    def test_order(self):
        c = stamp.choose
        self.assertEqual(c(self.ST, given="X", running="C-1", identity="ANS-B", look="c"), ("X", "given"))
        self.assertEqual(c(self.ST, running="C-1", identity="ANS-B", look="c"), ("C-1", "running"))
        self.assertEqual(c(self.ST, running="", identity="ANS-B", look="c"), ("B-1", "identity"))
        self.assertEqual(c(self.ST, identity="ANS-X", look="c"), ("C-1", "look"))
        self.assertEqual(c(self.ST, identity="ANS-X"), ("R-1", "default"))
        self.assertEqual(c(None, running="C-1", identity="ANS-B"), (None, None))
        self.assertEqual(c(None, given="X"), ("X", "given"))
        with self.assertRaises(stamp.StampError):
            c(self.ST, look="z")

    def test_model_arg(self):
        self.assertEqual(stamp.model_arg(self.ST, "b"), "B-1")
        self.assertEqual(stamp.model_arg(self.ST, "c-1"), "C-1")
        self.assertEqual(stamp.model_arg(self.ST, "r-1"), "R-1")
        self.assertEqual(stamp.model_arg(self.ST, "Other"), "Other")
        self.assertIsNone(stamp.model_arg(self.ST, None))
        with self.assertRaises(stamp.StampError):
            stamp.model_arg(None, "x" * 16)


@unittest.skipIf(STAMPED is None, "no board gives look models")
class Registry(unittest.TestCase):
    def test_every_board_carries_its_looks(self):
        import tomllib
        root = os.path.dirname(os.path.dirname(os.path.dirname(HERE)))
        for b in boards.BOARDS.values():
            with open(os.path.join(root, "boards", b.id, "board.toml"), "rb") as f:
                d = tomllib.load(f)
            looks = {lk["id"]: lk["model"] for lk in d.get("looks", []) if "model" in lk}
            if not looks:
                self.assertIsNone(b.stamp, b.id)
                continue
            self.assertEqual(b.stamp["default"], None if d.get("detects_model") else d["model"])
            self.assertEqual(b.stamp["looks"], looks)
            self.assertEqual(b.stamp["identity"], d["flash"].get("anytone", {}).get("stamp", {}))


ANYTONE = next((b for b in boards.by(family="anytone-update") if b.stamp and not b.codec_slot), None)


@unittest.skipIf(ANYTONE is None, "no anytone-update board that stamps")
class UpdateModeInstall(unittest.TestCase):
    """rfoundry flash through the update mode: the identity answer, --model, the radio's own model kept"""

    def flash(self, answer, extra=(), probe=None, manifest=True):
        b = ANYTONE
        app = image(5000, head=struct.pack("<II", 0x20010000, b.app_base | 1))
        fake = at.FakeRadio(model=answer)
        out = io.StringIO()
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "rfoundry-%s-v0.bin" % b.id)
            with open(path, "wb") as f:
                f.write(app)
            if manifest:
                m = mf.generate(b, app, "v0", "1" * 40)
                m["stamp"] = {"offset": 0x400, "size": 32}
                with open(path[:-4] + ".json", "w") as f:
                    f.write(mf.dumps(m))
            argv = ["flash", path, "--yes", "--no-reporting", "--no-verify"] + ([] if manifest else ["--board", b.id])
            with mock.patch.object(at, "open_port", lambda port: fake), mock.patch.object(at, "TIMEOUT", 0.01), \
                    mock.patch.object(debuglink, "probe", return_value=probe), \
                    contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
                rc = cli.main(argv + list(extra))
        self.assertEqual(rc, 0, out.getvalue())
        got = fake.image()[:len(app)]
        self.assertEqual(got[:0x410] + got[0x420:], app[:0x410] + app[0x420:])
        return stamp.read(got, 0x400), out.getvalue()

    def answers(self):
        return [n for ns in ANYTONE.anytone_models.values() for n in ns]

    def test_identity_then_default(self):
        for ans in self.answers():
            got, log = self.flash(ans)
            want = ANYTONE.stamp["identity"].get(ans, ANYTONE.stamp["default"])
            self.assertEqual(got, want or "", log)	# None: written blank, the radio finds its model
            if want:
                self.assertIn("stamp    model " + got, log)

    def test_model_option_and_local_build(self):
        look, model = sorted(ANYTONE.stamp["looks"].items())[0]
        for ans in self.answers():
            self.assertEqual(self.flash(ans, ["--model", look])[0], model)
            self.assertEqual(self.flash(ans, ["--model", look], manifest=False)[0], model)

    def test_running_model_kept(self):
        model = sorted(ANYTONE.stamp["looks"].values())[-1]
        probe = {"board": ANYTONE.debuglink_names[0], "model": model, "port": "x"}
        for ans in self.answers():
            self.assertEqual(self.flash(ans, probe=probe)[0], model)
            self.assertEqual(self.flash(ans, ["--model", "TEST-1"], probe=probe)[0], "TEST-1")	# given wins


class Stubtool(unittest.TestCase):
    """stubtool --write-app: --model, else the radio's model= kept in a blank stamp"""

    @classmethod
    def setUpClass(cls):
        # as rfoundry loads it: no stub/ left on sys.path for later tests (test_serialflash's missing tool)
        from rfoundry import serialflash
        cls.st = serialflash.tool("stubtool")

    def radio(self, reply):
        class R:
            def dl_request(self, cmd, payload):
                return reply
        return R()

    def test_keeps_the_running_model(self):
        st, img, quiet = self.st, image(), lambda *a: None
        r = self.radio(b"\x00board=X\nmodel=Look-C\ngit=1\n")
        self.assertEqual(st.version_kv(r)["model"], "Look-C")
        self.assertEqual(stamp.read(st.stamp_app(img, None, r, quiet), 0x400), "Look-C")
        self.assertEqual(stamp.read(st.stamp_app(img, "Look-B", r, quiet), 0x400), "Look-B")
        stamped = stamp.patch(img, "Look-B")
        self.assertEqual(st.stamp_app(stamped, None, r, quiet), stamped)
        blank = self.radio(b"\x00board=X\n")
        st.version_kv(blank)
        self.assertEqual(st.stamp_app(img, None, blank, quiet), img)
        self.assertEqual(st.stamp_app(img, None, None, quiet), img)
        with self.assertRaises(st.DumpError):
            st.stamp_app(bytes(64), "Look-B", r, quiet)
        self.assertEqual(hashlib.sha256(st.stamp_app(bytes(64), None, r, quiet)).digest(),
                         hashlib.sha256(bytes(64)).digest())


if __name__ == "__main__":
    unittest.main()
