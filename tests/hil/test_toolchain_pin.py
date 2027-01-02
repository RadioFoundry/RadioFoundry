# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""tools/platform_toolchain.sh PLATFORM check CC: the note the Makefile prints when the compiler isn't the platform's
pinned GCC (issue #2526: the DM-1701 image overflowed flash when a distribution's GCC 14 was used in place of the pinned
15.2, and nothing said why). Fake compilers stand in for real ones: each only answers -dumpfullversion."""
import os
import stat
import subprocess

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
SCRIPT = os.path.join(ROOT, "tools", "platform_toolchain.sh")


def fake_gcc(tmp_path, version):
    cc = tmp_path / ("gcc-" + version.replace(".", "_"))
    cc.write_text("#!/bin/sh\n[ \"$1\" = -dumpfullversion ] && echo %s\n" % version)
    cc.chmod(cc.stat().st_mode | stat.S_IXUSR)
    return str(cc)


def check(platform, cc):
    r = subprocess.run(["/bin/sh", SCRIPT, platform, "check", cc], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    return r.stdout.strip()


def test_an_older_gcc_gets_a_note_naming_both_versions(tmp_path):
    note = check("stm32f4", fake_gcc(tmp_path, "13.3.1"))
    assert "13.3" in note and "15.2.rel1" in note and "platform/stm32f4/platform.toml" in note
    assert "may not fit" in note


def test_the_pinned_arm_release_passes_quietly(tmp_path):
    # Arm's 15.2.rel1 reports 15.2.1: the pin's major and minor are what count
    assert check("stm32f4", fake_gcc(tmp_path, "15.2.1")) == ""
    assert check("gd32f30x", fake_gcc(tmp_path, "15.2.1")) == ""


def test_a_newer_gcc_gets_the_note_too(tmp_path):
    assert "16.1" in check("at32f43x", fake_gcc(tmp_path, "16.1.0"))


def test_the_csky_pin_compares_the_same_way(tmp_path):
    assert check("hrc7000", fake_gcc(tmp_path, "15.2.0")) == ""
    assert "14.2" in check("hrc7000", fake_gcc(tmp_path, "14.2.0"))


def test_a_compiler_that_doesnt_run_says_nothing(tmp_path):
    # the build itself reports a missing compiler; the note stays out of the way
    assert check("stm32f4", str(tmp_path / "no-such-gcc")) == ""
