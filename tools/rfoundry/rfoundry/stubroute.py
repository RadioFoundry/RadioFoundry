# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The flash stub route for the boards whose platform builds the STM32F4 flash stub: a radio that runs RadioFoundry built with
CONFIG_STUB_ENTRY=y takes the stub into RAM over its USB debug link (stub/stubtool.py --rfoundry-enter), the stub writes the
sectors that differ and restarts the radio (docs/spec/stub-stm32f4.md). No bootloader key press
and no key file. The radio's codec stays: a sector that holds both application and codec bytes is saved first.

rfoundry wraps stubtool instead of speaking the stub protocol again, as serialflash.py does for the HR_C7000 radios.
"""
import os
import sys
import tempfile

from . import boards, serialflash

# The boards whose platform builds the STM32F4 stub (the board registry)
BOARDS = tuple(b.id for b in boards.BOARDS.values() if "stub/stm32f4" in b.platform_stubs)
# The radios behind a vendor update mode whose platform builds the GD32F30x or AT32F43x stub (stub-gd32f30x.md,
# stub-at32f43x.md): the AT-D578UV. cli.py's AnyTone route takes the stub through run() when RadioFoundry runs on the
# radio, else the update mode
VENDOR_BOARDS = tuple(b.id for b in boards.BOARDS.values()
                      if b.family == "anytone-update" and {"stub/gd32f30x", "stub/at32f43x"} & set(b.platform_stubs))


class StubRouteError(Exception):
    pass


def argv(board_id, image_path, port, backup_dir=None, attach=False):
    out = [port, "--attach" if attach else "--rfoundry-enter", "--board", board_id, "--write-app", image_path, "--boot",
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
    """Write `image` (bytes from the board's application base) through the stub. Returns stubtool's exit code; an error
    is logged."""
    if board.id not in BOARDS + VENDOR_BOARDS:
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
        rc, err = _call(stubtool, argv(board.id, path, port, backup_dir))
        if err is not None and _is(err, "NoAnswer"):
            # RadioFoundry didn't answer at all: an earlier run that stopped (the tool killed, the cable pulled) can
            # leave the stub running, which keeps the radio until it is reset. Attach to it and finish the write
            log("stub     RadioFoundry doesn't answer (%s); trying a stub left running by an earlier run" % err)
            rc, err2 = _call(stubtool, argv(board.id, path, port, backup_dir, attach=True))
            if err2 is not None:
                log("stub     no stub finished the write either: %s" % err2)
        elif err is not None and _is(err, "UncommittedError"):
            # The write stopped after the application was erased (a USB drop mid-write, on the bench). The stub may
            # still run on a link that came back: one try to finish there, else the radio waits in its bootloader
            log("stub     %s" % err)
            log("stub     trying to finish the install through the stub, in case it still runs")
            rc, err2 = _call(stubtool, argv(board.id, path, port, backup_dir, attach=True))
            if err2 is not None:
                log("stub     the stub did not finish it: %s" % err2)
                log("stub     NOT INSTALLED: the radio has no committed application and starts in its bootloader (DFU) "
                    "until an install finishes. Run the same rfoundry flash again without --route: with the radio in DFU "
                    "it takes the bootloader route (--stock FILE if it asks for the key or the codec)")
            else:
                log("stub     the stub finished the install")
        elif err is not None:
            log("stub     %s" % err)
        return rc
