# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The speakers a radio has besides the one in its body (radio-features.md 4.2a) over the debug link.

SETTING op 24 id 39 (`handset_spk`) switches the hand microphone's speaker on and off; it is RAM only, so the
user's stored setting is untouched and a restart brings it back. The `features` view reports `speaker.have` (the
speakers this radio has, a bit set) and `speaker.outputs` (the ones playing now).

Skipped on a radio with only its own speaker (`speaker.have` absent): the setting answers unavailable there, and the
Settings row is left out.

Nothing here listens: whether the speaker actually sounds needs a person with the microphone at their ear, which is
the manual step on the feature. The test checks that the setting reaches the board and leaves the radio as it was.
"""
import time

import pytest

from rfoundry_hil import skip
from rfoundry_debug import DebugLinkError

SPK_OUT_HANDSET = 1     # hal_radio.h
SETTLE_S = 0.06         # the radio request rate limit


def speaker_view(radio):
    v = radio.link.view(["features"])
    return v.get("speaker.have"), v.get("speaker.outputs")


@pytest.mark.feature("speaker_select")
def test_handset_speaker_setting(radio):
    have, outputs = speaker_view(radio)
    if have is None:
        skip("not_built", "this radio has no speaker besides its own (no hal_radio_t.speaker_select), "
                          "or the firmware has no speaker keys")
    assert int(have) & SPK_OUT_HANDSET, f"speaker.have={have} has no hand mic speaker bit"
    before = int(outputs)
    try:
        radio.link.setting("handset_spk", 1)
        time.sleep(SETTLE_S)
        assert speaker_view(radio)[1] == str(SPK_OUT_HANDSET), "on: the hand mic speaker plays"
        radio.link.setting("handset_spk", 0)
        time.sleep(SETTLE_S)
        assert speaker_view(radio)[1] == "0", "off: the radio's own speaker only"
        # Out of range is refused and the set in force stays
        radio.link.setting("handset_spk", 1)
        time.sleep(SETTLE_S)
        with pytest.raises(DebugLinkError):
            radio.link.setting("handset_spk", 2)
        time.sleep(SETTLE_S)
        assert speaker_view(radio)[1] == str(SPK_OUT_HANDSET), "a refused value leaves the set in force"
    finally:
        radio.link.setting("handset_spk", before)
        time.sleep(SETTLE_S)
    assert speaker_view(radio)[1] == str(before), "the test leaves the radio as it found it"
