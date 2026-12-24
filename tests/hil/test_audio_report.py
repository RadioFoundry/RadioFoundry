# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The voice report's check for noise under the voice (audio_report.matched) on synthetic recordings, no radio: hiss
mixed into received speech fills the source's pauses and must be found; clean speech and silence must pass."""
from rfoundry_hil import skip

try:
    import numpy as np
except ImportError:
    skip("bench", "numpy is not installed", module=True)

import audio_report as R  # noqa: E402

FS = 16000


def source(seed=1):
    """Ten 0.4 s words of band-limited noise, 0.4 s apart: a stand-in for the countdown"""
    rng = np.random.default_rng(seed)
    x = np.zeros(int(8 * FS))
    for k in range(10):
        a = int((0.2 + 0.8 * k) * FS)
        w = R.band(rng.standard_normal(int(0.4 * FS)), FS, 300, 3000) * np.hanning(int(0.4 * FS))
        x[a:a + len(w)] = 0.2 * w / np.abs(w).max()
    return x


def recorded(src, hiss_db=None, gain=1.0, seed=2):
    """The source 1 s into a 10 s recording over a quiet room, with broadband hiss hiss_db under the words"""
    rng = np.random.default_rng(seed)
    y = 1e-4 * rng.standard_normal(10 * FS)
    y[FS:FS + len(src)] += gain * src
    if hiss_db is not None:
        y[FS:FS + len(src)] += 0.2 * 10 ** (hiss_db / 20) * rng.standard_normal(len(src))
    return y


def match(y, src):
    r = R.report(y, FS, ref=(src, FS))
    return r.ref["match"]


def test_clean_speech_passes():
    src = source()
    m = match(recorded(src), src)
    assert m["pause_db"] > R.NOISE_UNDER_DB and not m["noise"], m


def test_hiss_under_the_voice_is_found():
    src = source()
    m = match(recorded(src, hiss_db=-12), src)
    assert m["noise"], m


def test_silence_is_no_noise():
    src = source()
    m = match(recorded(src, gain=0.0), src)
    assert m is None or not m["noise"], m
