# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Read only the state of an owner-selected pager session."""

import pytest

from rfoundry_hil import skip


@pytest.mark.feature("pocsag")
def test_pager_session(radio):
    view = radio.view()
    if "pager.active" not in view:
        skip("not_built", "pager trial disabled")
    if view["pager.active"] != "1":
        skip("state", "enter Pager RX manually before this check")
    assert view["state"] == "idle"
    assert int(view["pager.hz"]) > 0
    assert int(view["pager.pages"]) >= 0
