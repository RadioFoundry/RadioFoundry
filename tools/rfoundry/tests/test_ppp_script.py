# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""tools/rfoundry_ppp.sh --stop: it finds pppd by the command line the script starts it with, and hangs it up."""
import os
import re
import subprocess
import sys
import tempfile
import unittest

SCRIPT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "rfoundry_ppp.sh")


@unittest.skipIf(sys.platform == "win32", "a shell script for Linux and macOS")
class Stop(unittest.TestCase):
    def stop(self, pid):
        """--stop with a pgrep that prints pid and keeps the pattern asked for, so that no real pppd is touched."""
        with tempfile.TemporaryDirectory() as tmp:
            pgrep = os.path.join(tmp, "pgrep")
            with open(pgrep, "w") as f:
                f.write('#!/bin/sh\nprintf "%%s" "$2" > "%s/pattern"\n%s\n' % (tmp, "echo %d" % pid if pid else "exit 1"))
            os.chmod(pgrep, 0o755)
            r = subprocess.run(["sh", SCRIPT, "--stop"], capture_output=True, text=True,
                               env=dict(os.environ, PATH=tmp + os.pathsep + os.environ["PATH"]))
            with open(os.path.join(tmp, "pattern")) as f:
                return r, f.read()

    def started_with(self):
        """The command line the script gives pppd."""
        with open(SCRIPT) as f:
            cmd = re.search(r'^"\$PPPD" (.*?[^\\])$', f.read(), re.S | re.M).group(1)
        return " ".join(cmd.replace("\\\n", " ").replace('"$PORT"', "/dev/ttyUSB0").replace("$UNIT", "7").split())

    def test_hangs_up(self):
        p = subprocess.Popen(["sleep", "60"])
        try:
            r, pattern = self.stop(p.pid)
            self.assertEqual((r.returncode, r.stdout), (0, "rfoundry_ppp: ppp7 hung up\n"), r.stderr)
            self.assertEqual(p.wait(timeout=10), -15)
        finally:
            p.kill()
            p.wait()
        args = self.started_with()
        for pppd in ("pppd", "/usr/sbin/pppd", "/usr/bin/pppd"):
            self.assertRegex(pppd + " " + args, pattern)
        self.assertNotRegex("/usr/sbin/pppd " + args.replace("unit 7", "unit 8"), pattern)
        self.assertNotRegex("sudo /usr/sbin/pppd " + args, pattern)

    def test_none_running(self):
        r, _ = self.stop(None)
        self.assertEqual((r.returncode, r.stdout), (1, "rfoundry_ppp: no ppp7 running\n"), r.stderr)


if __name__ == "__main__":
    unittest.main()
