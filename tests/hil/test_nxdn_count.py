# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""What the NXDN off-air tests count (test_nxdn.py check_call, tools/bench/nxdntool.py summary), on calls made and
decoded on the host by the firmware's own code. No radio: these run anywhere with a C compiler, and tools/ci.sh runs
them."""
import json
import random

import pytest

import nxdntool
from test_nxdn import check_call

RAN, UNIT, GROUP = 5, 1234, 77
# A frame's parts, in symbols (docs/spec/nxdn.md): sync and LICH, SACCH, two FACCH1
HEAD, SACCH, FRAME = 18, 30, 192


class Call:
    """A 3 s call as symbols, one a byte, between two stretches of idle symbols"""
    def __init__(self, tmp_path, rate="4800", voice_frames=140, src=UNIT):
        self.rate, self.opts = rate, ["--9600"] if rate == "9600" else []
        self.path, exp = tmp_path / f"call{src}.syms", tmp_path / f"call{src}.json"
        nxdntool.run(["gen", self.path, exp, "--unpacked", "--ran", RAN, "--src", src, "--group", GROUP,
                      "--voice-frames", voice_frames, "--random-voice", 1, "--lead", 200, "--tail", 600] + self.opts)
        self.syms = bytearray(self.path.read_bytes())
        self.at = [f["at"] for f in json.loads(exp.read_text())["frames"]]
        self.rng = random.Random(1)

    def rand_syms(self, n):
        return bytes(self.rng.randrange(4) for _ in range(n))

    def noise(self, at, n):
        self.syms[at:at + n] = self.rand_syms(n)

    def spoil_sacch(self, frame):
        self.noise(self.at[frame] + HEAD, SACCH)

    def junk_after(self):
        """Static the decoder takes for a frame: a sync and a LICH that says two FACCH1, then noise"""
        at = len(self.syms)
        self.syms += self.syms[self.at[0]:self.at[0] + HEAD] + bytes(FRAME - HEAD + 600)
        self.noise(at + HEAD, FRAME - HEAD + 600)

    def junk_before(self, frames=3, apart=3.5):
        """The same static before the call, a frame apart, the last of it starting `apart` frames before the header"""
        head = self.syms[self.at[0]:self.at[0] + HEAD]
        lead = b"".join(head + self.rand_syms(FRAME - HEAD) for _ in range(frames))
        lead += self.rand_syms(int(FRAME * (apart - 1)))
        self.syms[self.at[0]:self.at[0]] = lead
        self.at = [a + len(lead) for a in self.at]

    def then(self, other):
        """Another call straight after this one's last voice frame, its release lost"""
        cut = len(self.at) - 1
        self.syms[self.at[cut]:] = other.syms[other.at[0]:]
        self.at = self.at[:cut] + [a - other.at[0] + self.at[cut] for a in other.at]

    def summary(self):
        self.path.write_bytes(self.syms)
        lines = nxdntool.run(["decode", self.path, "--unpacked"] + self.opts)
        m = nxdntool.summary(lines)
        print(nxdntool.summary_text(m))
        # Every failure the call layer counted is in one of the two places
        assert len(m["call_fails"]) + m["outside_fails"] == m["crc_fail"]
        assert m["call_frames"] + m["outside_frames"] == m["frames"]
        return m


@pytest.fixture
def call(tmp_path):
    return Call(tmp_path)


def check(m, rate="4800"):
    check_call(m, rate, RAN, UNIT, GROUP)


def test_clean_call(call):
    m = call.summary()
    check(m)
    assert m["call_frames"] == len(call.at) and m["crc_fail"] == 0 and m["outside_frames"] == 0


def test_static_after_the_call_passes(call):
    call.junk_after()
    m = call.summary()
    assert m["outside_fails"] >= 3      # over the limit, were it counted
    assert m["call_frames"] == len(call.at) and m["call_fails"] == []
    check(m)


def test_one_failure_in_the_call_passes(call):
    call.spoil_sacch(9)
    call.junk_after()
    m = call.summary()
    assert [f.split(" (")[0] for f in m["call_fails"]] == [f"SACCH in frame 10 of {len(call.at)}"]
    check(m)


def test_two_failures_in_the_call_fail(call):
    call.spoil_sacch(9)
    call.spoil_sacch(20)
    m = call.summary()
    assert len(m["call_fails"]) == 2
    with pytest.raises(AssertionError, match="CRC failures in the call: SACCH in frame 10 .*SACCH in frame 21 "):
        check(m)


def test_damaged_header_fails(call):
    """The call then starts late, on the frame after it: the header's failures still count"""
    call.noise(call.at[0] + HEAD, FRAME - HEAD)
    m = call.summary()
    assert m["call_frames"] == len(call.at) and len(m["call_fails"]) >= 2
    with pytest.raises(AssertionError, match="CRC failures in the call"):
        check(m)


@pytest.mark.parametrize("rate", ["4800", "9600"])
def test_damaged_header_and_next_frame_fail(tmp_path, rate):
    """The call then starts on its third frame at the earliest: both frames before it still count"""
    call = Call(tmp_path, rate)
    call.noise(call.at[0] + HEAD, FRAME - HEAD)
    call.spoil_sacch(1)
    call.junk_after()
    m = call.summary()
    assert m["call_frames"] == len(call.at) and len(m["call_fails"]) >= 3
    with pytest.raises(AssertionError, match="CRC failures in the call: .* in frame 1 "):
        check(m, rate)


@pytest.mark.parametrize("rate", ["4800", "9600"])
def test_damaged_header_and_lost_frame_fail(tmp_path, rate):
    """The decoder hears nothing where the second frame was, so the call starts late a frame after a gap of two"""
    call = Call(tmp_path, rate)
    call.noise(call.at[0] + HEAD, FRAME - HEAD)
    call.noise(call.at[1], FRAME)
    m = call.summary()
    assert m["call_frames"] == len(call.at) - 1 and len(m["call_fails"]) >= 2 and m["outside_frames"] == 0
    with pytest.raises(AssertionError, match="CRC failures in the call: .* in frame 1 "):
        check(m, rate)


def test_static_before_the_call_passes(call):
    call.junk_before()
    m = call.summary()
    assert m["outside_frames"] >= 3 and m["outside_fails"] >= 3
    assert m["call_frames"] == len(call.at) and m["call_fails"] == []
    check(m)


@pytest.mark.parametrize("rate", ["4800", "9600"])
@pytest.mark.parametrize("apart", [3, 3.5])
def test_static_before_a_damaged_header(tmp_path, rate, apart):
    """Going back from a late start stops at the gap between the static and the header: one of two lost frames or
    more, as static falls anywhere"""
    call = Call(tmp_path, rate)
    call.junk_before(apart=apart)
    call.noise(call.at[0] + HEAD, FRAME - HEAD)
    m = call.summary()
    assert m["outside_frames"] >= 3 and m["outside_fails"] >= 3 and m["call_frames"] == len(call.at)
    with pytest.raises(AssertionError, match="CRC failures in the call: .* in frame 1 "):
        check(m, rate)


def test_next_call_after_a_lost_release(tmp_path):
    """The header that starts the second call ends the first: it counts once, in the second"""
    call, second = Call(tmp_path), Call(tmp_path, src=UNIT + 1)
    first = len(call.at) - 1
    call.then(second)
    m = call.summary()
    assert m["calls"] == 2 and m["call_frames"] == len(call.at) and m["outside_frames"] == 0 and not m["released"]
    in_call, released, _ = nxdntool.split_calls(nxdntool.run(["decode", call.path, "--unpacked"]))
    assert [len(x) for x in in_call] == [first, len(second.at)] and released == [False, True]
    with pytest.raises(AssertionError, match="2 calls"):
        check(m)


@pytest.mark.parametrize("rate", ["4800", "9600"])
def test_half_a_call_fails(tmp_path, rate):
    """A frame at 9600 bit/s lasts half as long, so a whole call there has twice the frames"""
    m = Call(tmp_path, rate).summary()
    check(m, rate)
    m = Call(tmp_path, rate, voice_frames=70).summary()
    assert m["call_fails"] == [] and m["released"]
    with pytest.raises(AssertionError, match="frames in a 3.0 s over"):
        check(m, rate)


@pytest.mark.parametrize("lost", ["damaged", "cut off"])
def test_lost_end_frame_fails(call, lost):
    if lost == "damaged":
        call.noise(call.at[-1] + HEAD, FRAME - HEAD)
    else:
        call.noise(call.at[-1], len(call.syms) - call.at[-1])
    m = call.summary()
    assert not m["released"]
    with pytest.raises(AssertionError, match="release frame was not heard"):
        check(m)
