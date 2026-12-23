# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""rfoundry flash --route stub (stubroute.py): the command line it hands stubtool, per radio, and its refusals."""
import contextlib
import io
import os
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import home  # noqa: E402,F401 (the settings folder in a temporary folder)
from rfoundry import boards, cli, stubroute  # noqa: E402
import test_hidflash as TG  # noqa: E402
import test_k22fcodec as T  # noqa: E402
import random  # noqa: E402

# The radios on the route, from the registry: a board of the USB HID update family, and the others
HID_BOARD = TG.BOARD
F4_BOARDS = sorted(b for b in stubroute.BOARDS if b != HID_BOARD)


class FakeStubtool:
    def __init__(self):
        self.calls = []

    def main(self, argv, raise_errors=False):
        path = argv[argv.index("--write-app") + 1]
        with open(path, "rb") as f:
            self.calls.append((argv, f.read()))
        return 0


def run_cli(argv):
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        rc = cli.main(argv)
    return rc, out.getvalue() + err.getvalue()


class Route(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp()
        self.fake = FakeStubtool()
        self._tool = stubroute.serialflash.tool
        stubroute.serialflash.tool = lambda name: self.fake

    def tearDown(self):
        stubroute.serialflash.tool = self._tool

    def image(self, n=30000):
        p = os.path.join(self.tmp, "odr.bin")
        with open(p, "wb") as f:
            f.write(bytes(random.Random(4).getrandbits(8) for _ in range(n)))
        return p

    def test_f4_radios_get_the_application_through_the_stub(self):
        self.assertTrue(F4_BOARDS)
        for bid in F4_BOARDS:
            self.fake.calls.clear()
            rc, log = run_cli(["flash", self.image(), "--board", bid, "--route", "stub", "--port", "/dev/x", "--yes"])
            self.assertEqual(rc, 0, log)
            argv, data = self.fake.calls[0]
            self.assertEqual(argv[:5], ["/dev/x", "--rfoundry-enter", "--board", bid, "--write-app"])
            self.assertEqual(len(data), 30000)
            self.assertIn("reset", argv)

    def test_hid_board_merges_the_codec_when_given_the_stock_file(self):
        img, spec = T.synthetic(random.Random(77))
        stock = os.path.join(self.tmp, "stock.sgl")
        with open(stock, "wb") as f:
            f.write(TG.make_update_file(img, model=TG.MODEL))
        G = TG.G
        orig = G.load_specs
        spec["placed"] = {"tag": 1}
        G.load_specs = lambda directory=G.PACKS_DIR, board=None: {"synthetic": spec}
        try:
            rc, log = run_cli(["flash", self.image(), "--board", HID_BOARD, "--route", "stub", "--stock", stock,
                               "--port", "/dev/x", "--yes"])
            self.assertEqual(rc, 0, log)
            _, data = self.fake.calls[0]
            self.assertEqual(len(data), G.DESC_ADDR + G.DESC_LEN - G.FLASH_BASE)
            self.fake.calls.clear()
            rc, log = run_cli(["flash", self.image(), "--board", HID_BOARD, "--route", "stub", "--port", "/dev/x", "--yes"])
            self.assertEqual(rc, 0, log)
            self.assertEqual(len(self.fake.calls[0][1]), 30000)
            self.assertIn("keeps the one it has", log)
        finally:
            G.load_specs = orig

    def test_argv_always_enters_through_rfoundry(self):
        # a stub left running is found by stubtool itself (--rfoundry-enter's rerun): no attach option to pass
        import inspect
        self.assertEqual(list(inspect.signature(stubroute.argv).parameters), ["board_id", "image_path", "port", "backup_dir"])

    def test_other_errors_are_not_retried(self):
        # RadioFoundry answered and the stub refused (or failed): attaching would only repeat it on a stub that is gone
        class DumpError(Exception):
            pass
        calls = []

        def main(argv, raise_errors=False):
            calls.append(argv)
            raise DumpError("sector(s) 8 hold the radio's codec")
        self.fake.main = main
        rc, log = run_cli(["flash", self.image(), "--board", stubroute.BOARDS[0], "--route", "stub", "--port", "/dev/x",
                           "--yes", "--no-probe"])
        self.assertEqual(rc, 1, log)
        self.assertEqual(len(calls), 1)
        self.assertIn("hold the radio's codec", log)
        self.assertNotIn("left running", log)

    def test_uncommitted_says_keep_it_on_and_run_again(self):
        # the install stopped after its first write and stubtool's own tries (keep_installing) did not finish it:
        # one call, no second writer here; the message says the radio has no firmware, to keep it on and to rerun
        class DumpError(Exception):
            pass

        class UncommittedError(DumpError):
            pass
        calls = []

        def main(argv, raise_errors=False):
            calls.append(argv[1])
            raise UncommittedError("the install stopped at step 2 of 7 (cable pulled)")
        self.fake.main = main
        rc, log = run_cli(["flash", self.image(), "--board", stubroute.BOARDS[0], "--route", "stub", "--port", "/dev/x",
                           "--yes", "--no-probe"])
        self.assertEqual(rc, 1, log)
        self.assertEqual(calls, ["--rfoundry-enter"])
        self.assertIn("step 2 of 7", log)
        self.assertIn("NOT INSTALLED", log)
        self.assertIn("Keep it on and connected", log)
        self.assertIn("run the same rfoundry flash command again", log)

    def test_refusals(self):
        rc, log = run_cli(["flash", self.image(), "--board", F4_BOARDS[0], "--route", "stub", "--simulate", "blank"])
        self.assertNotEqual(rc, 0)
        self.assertIn("simulate", log)
        rc, log = run_cli(["flash", self.image(), "--board", F4_BOARDS[0], "--route", "stub", "--dry-run"])
        self.assertEqual(rc, 0, log)
        self.assertIn("dry run", log)
        self.assertEqual(self.fake.calls, [])
        self.assertIn(HID_BOARD, stubroute.BOARDS)
        self.assertTrue(all(boards.BOARDS[b].stub["tool"] == "f4stub" for b in stubroute.BOARDS))


class RealStubtool(unittest.TestCase):
    """stub/stubtool.py itself, loaded as rfoundry loads it (serialflash.tool), on a port where nothing answers:
    rfoundry_enter tries a stub an earlier run left running, then the NoAnswer reaches stubroute"""

    def test_no_answer_is_told_apart(self):
        from rfoundry import serialflash
        stub_dir = os.path.join(serialflash._ROOT, "stub")
        if stub_dir not in sys.path:
            sys.path.insert(0, stub_dir)		# as stubroute.run does
        stubtool = serialflash.tool("stubtool")
        import f4stub
        self.assertIs(f4stub.stubtool, stubtool)	# one copy: f4stub's errors are the classes stubtool catches

        class Silent:
            timeout = 0.1

            def write(self, b):
                return len(b)

            def read(self, n=1):
                return b""

            def reset_input_buffer(self):
                pass

            def flush(self):
                pass

            def close(self):
                pass

        class Clock:		# dl_request waits by the clock: a fast one, so the test doesn't
            t = 0.0

            def monotonic(self):
                self.t += 0.25
                return self.t

            def sleep(self, s):
                self.t += s

            def __getattr__(self, name):
                import time
                return getattr(time, name)
        fake_serial = type(sys)("serial")
        fake_serial.serial_for_url = lambda *a, **k: Silent()
        attached, helloed = [], []

        def attach(radio):
            attached.append(radio)
            raise f4stub.F4Error("the stub does not answer on this port")

        def hello(radio, *a, **k):
            helloed.append(radio)
            raise stubtool.DumpError("silent")
        logs = []
        tmp = tempfile.mkdtemp()
        img = os.path.join(tmp, "x.bin")
        with mock.patch.dict(sys.modules, {"serial": fake_serial}), \
                mock.patch.object(stubtool, "time", Clock()), mock.patch.object(f4stub, "time", Clock()), \
                mock.patch.object(f4stub.F4Radio, "attach", attach), mock.patch.object(f4stub.F4Radio, "hello", hello), \
                contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            rc = stubroute.run(cli.boards.get(stubroute.BOARDS[0]), b"\x00" * 1024, "/dev/x", log=logs.append,
                               stubtool=stubtool)
        self.assertEqual(rc, 1)
        # rfoundry_enter tried a stub an earlier run left running: one HELLO on the port, never the port search
        self.assertEqual((len(helloed), len(attached)), (1, 0), logs)
        self.assertTrue(any("doesn't answer" in m or "no answer" in m for m in logs), logs)
        os.rmdir(tmp)


if __name__ == "__main__":
    unittest.main()
