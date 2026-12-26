# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""tools/rfoundry_ppp.sh --stop: it finds pppd by the command line the script starts it with, and hangs it up."""
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import unittest

SCRIPT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "rfoundry_ppp.sh")


@unittest.skipIf(sys.platform == "win32", "a shell script for Linux and macOS")
class Stop(unittest.TestCase):
    def stop(self, lines, *args):
        """--stop with a ps whose process list is lines ("PID ARGS"), so that no real pppd is touched. Other ps calls
        (the wait for a pid to end) go to the real one."""
        real = shutil.which("ps")
        with tempfile.TemporaryDirectory() as tmp:
            ps = os.path.join(tmp, "ps")
            with open(ps, "w") as f:
                f.write('#!/bin/sh\nif [ "$1" = -A ]; then\ncat <<"EOF"\n%s\nEOF\nelse\nexec %s "$@"\nfi\n' %
                        ("\n".join(lines), real))
            os.chmod(ps, 0o755)
            return subprocess.run(["sh", SCRIPT, "--stop", *args], capture_output=True, text=True,
                                  env=dict(os.environ, PATH=tmp + os.pathsep + os.environ["PATH"]))

    def started_with(self):
        """The command line the script gives pppd."""
        with open(SCRIPT) as f:
            cmd = re.search(r'^"\$PPPD" (.*?[^\\])$', f.read(), re.S | re.M).group(1)
        return " ".join(cmd.replace("\\\n", " ").replace('"$PORT"', "/dev/ttyUSB0").replace("$UNIT", "7").split())

    @staticmethod
    def sleeper():
        """A process that isn't ours to reap (pppd runs under sudo): its pid gone once it ends"""
        out = subprocess.run(["sh", "-c", "sleep 60 >/dev/null 2>&1 & echo $!"], capture_output=True, text=True)
        return int(out.stdout)

    @staticmethod
    def alive(pid):
        try:
            os.kill(pid, 0)
            return True
        except ProcessLookupError:
            return False

    def test_hangs_up(self):
        args = self.started_with()
        pids = [self.sleeper() for _ in range(5)]
        try:
            lines = ["%d pppd %s" % (pids[0], args),
                     "%d /usr/sbin/pppd %s" % (pids[1], args),
                     "%d /usr/sbin/pppd %s" % (pids[2], args.replace("unit 7", "unit 8")),
                     "%d sudo /usr/sbin/pppd %s" % (pids[3], args),
                     "%d /usr/bin/pppd %s" % (pids[4], args.replace("/dev/ttyUSB0", "/dev/ttyUSB1"))]
            r = self.stop(lines, "/dev/ttyUSB0")
            self.assertEqual((r.returncode, r.stdout), (0, "rfoundry_ppp: ppp7 hung up\n"), r.stderr)
            # the two links on the port end; another unit, sudo itself and another port are left
            self.assertEqual([self.alive(p) for p in pids], [False, False, True, True, True])
        finally:
            for p in pids:
                if self.alive(p):
                    os.kill(p, signal.SIGKILL)

    def test_none_running(self):
        r = self.stop(["1 /sbin/init"])
        self.assertEqual((r.returncode, r.stdout), (1, "rfoundry_ppp: no ppp7 running\n"), r.stderr)


if __name__ == "__main__":
    unittest.main()
