# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""On-demand pager builds the installer can offer for a given board and power option."""
from pathlib import Path
import tomllib


def profiles(board):
    data = tomllib.loads((Path(__file__).resolve().parents[1] / "boards" / board / "board.toml").read_text(encoding="utf-8"))
    result = []
    options = {o["name"]: {v["id"] for v in o["values"]} for o in data.get("build_options", [])}
    for profile in data.get("ci", {}).get("extra", []):
        if not profile.get("web_pager"):
            continue
        flags = dict(arg.split("=", 1) for arg in profile["make"])
        values = {k: flags.pop(k, None) for k in options}
        if (flags.pop("CONFIG_POCSAG", None) != "y" or any(values[k] not in options[k] for k in values)
                or any(not k.startswith("CONFIG_") or v != "n" for k, v in flags.items())):
            raise ValueError("invalid web pager profile: " + board)
        result.append({"options": values, "off": [k[7:] for k in flags]})
    return result
