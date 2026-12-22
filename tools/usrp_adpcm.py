#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The USRP IMA / DVI ADPCM frame (type 5, docs/spec/usrp-adpcm.md 5): the codec, the header and the frame, for
usrp_client.py and the HIL tests. Python 3, no packages.

    usrp_adpcm.py --self-test     the codec against the spec's vectors
"""
import math
import struct
import sys


HEADER = 32
SAMPLES = 160
PCM_LEN = HEADER + 2 * SAMPLES	# 352
ADPCM_STATE = 4
ADPCM_LEN = HEADER + ADPCM_STATE + SAMPLES // 2	# 116
TYPE_PCM, TYPE_ADPCM = 0, 5

STEP = [7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
        107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
        876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871,
        5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623,
        27086, 29794, 32767]
INDEX = [-1, -1, -1, -1, 2, 4, 6, 8]


class Coder:
    """IMA / DVI ADPCM state: the predictor and the step index, which encoder and decoder keep in step."""

    def __init__(self, predictor=0, index=0):
        self.predictor, self.index = predictor, min(max(index, 0), 88)

    def update(self, code):
        step = STEP[self.index]
        diff = step >> 3
        if code & 4:
            diff += step
        if code & 2:
            diff += step >> 1
        if code & 1:
            diff += step >> 2
        p = self.predictor - diff if code & 8 else self.predictor + diff
        self.predictor = max(-32768, min(32767, p))
        self.index = max(0, min(88, self.index + INDEX[code & 7]))
        return self.predictor

    def code(self, s):
        diff = s - self.predictor
        code = 0
        if diff < 0:
            code, diff = 8, -diff
        step = STEP[self.index]
        for bit in (4, 2, 1):
            if diff >= step:
                code |= bit
                diff -= step
            step >>= 1
        self.update(code)
        return code

    def encode(self, pcm):
        """An even number of samples into half as many bytes, the earlier sample in the low nibble."""
        return bytes(self.code(pcm[i]) | (self.code(pcm[i + 1]) << 4) for i in range(0, len(pcm) - 1, 2))

    def decode(self, data):
        out = []
        for b in data:
            out.append(self.update(b & 15))
            out.append(self.update(b >> 4))
        return out


def header(seq, keyup, typ, rest=(0, 0, 0)):
    """rest: memory, talkgroup, mpxid as received (the reserved word is 0)."""
    memory, talkgroup, mpxid = rest
    return b"USRP" + struct.pack(">7I", seq & 0xFFFFFFFF, memory, 1 if keyup else 0, talkgroup, typ, mpxid, 0)


def parse(d):
    """(seq, keyup, type, (memory, talkgroup, mpxid), payload), or None for a datagram that isn't USRP."""
    if len(d) < HEADER or d[:4] != b"USRP":
        return None
    seq, memory, keyup, talkgroup, typ, mpxid, _ = struct.unpack(">7I", d[4:HEADER])
    return seq, keyup != 0, typ, (memory, talkgroup, mpxid), d[HEADER:]


def adpcm_frame(seq, keyup, pcm, coder, rest=(0, 0, 0)):
    """One type 5 datagram: the coder state the frame starts from, then the codes. pcm None = silence from rest."""
    if pcm is None or not any(pcm):
        coder.predictor, coder.index = 0, 0
        pcm = [0] * SAMPLES
    state = struct.pack("<hBB", coder.predictor, coder.index, 0)
    return header(seq, keyup, TYPE_ADPCM, rest) + state + coder.encode(pcm)


def adpcm_samples(payload):
    predictor, index = struct.unpack_from("<hB", payload, 0)
    return Coder(predictor, index).decode(payload[ADPCM_STATE:ADPCM_STATE + SAMPLES // 2])



def self_test():
    # The spec's vector (docs/spec/usrp-adpcm.md 5): a 1 kHz sine, amplitude 8000, phase 0.3 rad, coded from rest
    pcm = [int(round(8000 * math.sin(2 * math.pi * 1000 * n / 8000 + 0.3))) for n in range(2 * SAMPLES)]
    assert pcm[:4] == [2364, 7076, 7643, 3732], pcm[:4]
    c = Coder()
    f1 = adpcm_frame(0, True, pcm[:SAMPLES], c)
    f2 = adpcm_frame(1, True, pcm[SAMPLES:], c)
    assert len(f1) == ADPCM_LEN and f1[HEADER:HEADER + 4] == bytes(4), f1[HEADER:HEADER + 4].hex()
    assert f1[36:44].hex() == "7777ffcf77a0ab28", f1[36:44].hex()
    assert (c.predictor, c.index) == (-3996, 68), (c.predictor, c.index)
    assert f2[HEADER:HEADER + 4].hex() == "e1f14200" and f2[36:44].hex() == "35b0ad2825a0bc38", f2[32:44].hex()
    assert adpcm_samples(f1[HEADER:])[-1] == -3615
    # A frame decodes on its own: frame 2 alone equals frame 2 after frame 1
    seq = Coder()
    seq.decode(f1[36:])
    assert adpcm_samples(f2[HEADER:]) == seq.decode(f2[36:])
    # Silence is coded from rest and decodes to zeros
    z = adpcm_frame(2, False, None, c)
    assert z[HEADER:HEADER + 4] == bytes(4) and adpcm_samples(z[HEADER:]) == [0] * SAMPLES
    print("usrp_adpcm: self-test passed")


if __name__ == "__main__":
    if sys.argv[1:] != ["--self-test"]:
        sys.exit(__doc__)
    self_test()
