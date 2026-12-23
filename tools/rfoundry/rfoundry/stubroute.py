# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The flash stub route for the boards whose platform builds the STM32F4 or the K22F flash stub: a radio that runs RadioFoundry built with
CONFIG_STUB_ENTRY=y takes the stub into RAM over its USB debug link (stub/stubtool.py --rfoundry-enter), the stub writes the
sectors that differ and restarts the radio (docs/spec/stub-stm32f4.md, docs/spec/stub-k22f.md). No bootloader key press
and no key file. The radio's codec stays: a sector that holds both application and codec bytes is saved first.

rfoundry wraps stubtool instead of speaking the stub protocol again, as serialflash.py does for the HR_C7000 radios.
"""
import os
import sys
import tempfile

from . import boards, serialflash

# The boards whose platform builds the STM32F4 or the K22F stub (the board registry); the HR_C7000 stub goes through
# serialflash.py
BOARDS = tuple(b.id for b in boards.BOARDS.values() if {"stub/stm32f4", "stub/k22f"} & set(b.platform_stubs))


class StubRouteError(Exception):
    pass


def argv(board_id, image_path, port, backup_dir=None):
    out = [port, "--rfoundry-enter", "--board", board_id, "--write-app", image_path, "--boot",
           "reset"]
    if backup_dir:
        out += ["--backup-dir", backup_dir]
    return out


def _is(e, name):
    """Whether e is a stubtool error of that class: by name, as stubtool may be loaded more than once (a checkout loads
    it by path, f4stub imports it by name)"""
    return any(c.__name__ == name for c in type(e).__mro__)


def _call(stubtool, args):
    """(exit code, None) from stubtool.main, or (1, the error) for a stubtool error, which main raises here rather than
    print, so the caller knows which it was"""
    try:
        return stubtool.main(args, raise_errors=True), None
    except Exception as e:
        if _is(e, "DumpError") or isinstance(e, OSError):
            return 1, e
        raise


def run(board, image, port=None, backup_dir=None, log=print, stubtool=None):
    """Write `image` (bytes from the board's application base; for a K22F radio a flat image, with the codec merged in when
    it should be written) through the stub. Returns stubtool's exit code; an error is logged."""
    if board.id not in BOARDS:
        raise StubRouteError("the %s has no stub" % board.name)
    if port is None:
        from . import debuglink
        ports = debuglink.find_ports() or debuglink.find_network_radios()	# serial, else a radio in network mode
        if len(ports) != 1:
            raise StubRouteError("give --port: %s" % ("no RadioFoundry debug link found" if not ports else
                                                      "more than one found (%s)" % ", ".join(ports)))
        port = ports[0]
    if stubtool is None:
        stub_dir = os.path.join(serialflash._ROOT, "stub")
        if stub_dir not in sys.path:
            sys.path.insert(0, stub_dir)
        stubtool = serialflash.tool("stubtool")
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "rfoundry_%s.bin" % board.id)
        with open(path, "wb") as f:
            f.write(image)
        log("stub     %s via %s: %d bytes from 0x%X" % (board.name, port, len(image), board.app_base))
        # stubtool checks the link before its first erase, carries an install that stops part way on through the
        # same stub (keep_installing), and takes over a stub an earlier run left running: a rerun of this command
        # finishes the install with no keys and no power cycle
        rc, err = _call(stubtool, argv(board.id, path, port, backup_dir))
        if err is not None and _is(err, "UncommittedError"):
            log("stub     %s" % err)
            log("stub     NOT INSTALLED: the radio has no complete firmware. Keep it on and connected, and run the same "
                "rfoundry flash command again: it carries on through the loader. If the radio was switched off, it "
                "starts in its bootloader (DFU): then run rfoundry flash without --route, which takes the bootloader "
                "route (--stock FILE if it asks for the key or the codec)")
        elif err is not None:
            log("stub     %s" % err)
        return rc
