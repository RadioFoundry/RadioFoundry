# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""rfoundry_debug's command line, without a radio: each `radio` op cmd_radio handles is one the parser accepts, so a
new op can't be written, documented and still be refused before it reaches the radio. tools/ci.sh runs it."""
import contextlib
import inspect
import io
import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import rfoundry_debug  # noqa: E402

HANDLED = sorted(set(re.findall(r'\bop == "([a-z0-9-]+)"', inspect.getsource(rfoundry_debug.cmd_radio))))


def test_cmd_radio_handles_ops():
    assert "hunt" in HANDLED and len(HANDLED) > 10, HANDLED


@pytest.mark.parametrize("op", HANDLED)
def test_radio_op_accepted(op):
    err = io.StringIO()
    with contextlib.redirect_stderr(err), contextlib.redirect_stdout(io.StringIO()):
        try:  # the parser exits on a refused op; past it, opening the port fails (an exit or a return code)
            rfoundry_debug.main(["--port", "/dev/rfoundry-no-such-port", "radio", op])
        except SystemExit:
            pass
    assert "invalid choice" not in err.getvalue(), err.getvalue()
