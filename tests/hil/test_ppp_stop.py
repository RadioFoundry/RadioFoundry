# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""tools/rfoundry_ppp.sh --stop against stand-in pppd processes (perl, its command line set to pppd's). No radio, no
root: tools/ci.sh runs these. --stop found nothing on a host without pgrep, hung up every link it had started, and
returned before pppd had ended the link."""
import os
import shutil
import signal
import subprocess
import time

import pytest

import rfoundry_hil as H

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
SCRIPT = os.path.join(ROOT, "tools", "rfoundry_ppp.sh")

pytestmark = H.skip_if(shutil.which("perl") is None, "bench", "needs perl for the stand-in pppd")


class Fake:
    def __init__(self, pid):
        self.pid = pid

    def alive(self):
        try:
            os.kill(self.pid, 0)
            return True
        except ProcessLookupError:
            return False

    def wait(self, s):
        end = time.monotonic() + s
        while self.alive() and time.monotonic() < end:
            time.sleep(0.05)

    def kill(self):
        if self.alive():
            os.kill(self.pid, signal.SIGKILL)


def fake_pppd(port, term_s=0.0):
    """A detached process (as pppd's updetach leaves it) whose command line is the script's pppd line for port; it
    ends term_s after SIGTERM"""
    code = ('my $c = fork; if ($c) { print "$c\\n"; exit 0 } close STDOUT; close STDERR; '
            '$SIG{TERM} = sub { select(undef, undef, undef, %f); exit 0 }; $0 = "/usr/sbin/pppd %s 115200 noauth '
            'local nocrtscts noipdefault nodefaultroute novj noccp lcp-echo-interval 10 lcp-echo-failure 3 unit 7 '
            'updetach"; sleep 60 while 1' % (term_s, port))
    out = subprocess.run(["perl", "-e", code], capture_output=True, text=True, timeout=10).stdout
    f = Fake(int(out.split()[0]))
    for _ in range(50):
        if port in subprocess.run(["ps", "-p", str(f.pid), "-o", "args="], capture_output=True, text=True).stdout:
            return f
        time.sleep(0.05)
    f.kill()
    pytest.fail("stand-in pppd never showed its command line")


def stop(*args, path=None):
    env = dict(os.environ)
    if path is not None:
        env["PATH"] = path
    return subprocess.run(["/bin/sh", SCRIPT, "--stop"] + list(args), capture_output=True, text=True, env=env,
                          timeout=30)


@pytest.fixture
def procs():
    ps = []
    yield ps
    for p in ps:
        p.kill()


def test_stop_without_pgrep(procs, tmp_path):
    # A PATH with the usual tools but no pgrep (hosts with ppp and without procps)
    for tool in ("ps", "awk", "sleep", "sed", "grep", "id", "cat"):
        w = shutil.which(tool)
        if w:
            os.symlink(w, tmp_path / tool)
    procs.append(fake_pppd("/dev/rfq-a"))
    r = stop("/dev/rfq-a", path=str(tmp_path))
    procs[0].wait(5)
    assert r.returncode == 0 and "hung up" in r.stdout and not procs[0].alive()


def test_stop_names_the_port(procs):
    procs.append(fake_pppd("/dev/rfq-a"))
    procs.append(fake_pppd("/dev/rfq-b"))
    r = stop("/dev/rfq-a")
    assert r.returncode == 0 and "hung up" in r.stdout
    procs[0].wait(5)
    procs[1].wait(1)  # time for a SIGTERM to land
    assert not procs[0].alive() and procs[1].alive()


def test_stop_waits_for_pppd(procs):
    procs.append(fake_pppd("/dev/rfq-a", term_s=1.0))
    r = stop("/dev/rfq-a")
    assert r.returncode == 0 and not procs[0].alive()


def test_stop_with_nothing_running():
    r = stop("/dev/rfq-none")
    assert r.returncode == 1 and "no ppp7 running" in r.stdout
