#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The host tool (stub/f4stub.py) against the stub's real protocol engine (f4stubSim, built from stub/common/stubeng.c
and stub/stm32f4/f4stub_board.c): the board records, installs on a simulated DM-1701 and MD-380 flash and on f4stub's test
profile (other SPI wiring), a read-back and the refusals, the SPI flash's security registers (one locked), all over the
stub's wire protocol. With --gd32 SIM or --at32 SIM, the same tool against the GD32F30x or AT32F43x stub's engine
(gd32stubSim / at32stubSim, with stub/<target>/..._board.c): every board on that target configured, installed, read back
and refused. The profiles
come from the board registry, whose check holds them to the boards' sources (tools/boards.py). Run by
`make -C tests/host`."""
import os
import select
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "stub"))
import f4stub  # noqa: E402
import stubtool  # noqa: E402


class PipePort:
    """A serial-port look-alike over the simulator's stdin / stdout."""

    def __init__(self, proc):
        self.proc = proc
        self.timeout = 0.02
        self.fd = proc.stdout.fileno()

    def write(self, b):
        self.proc.stdin.write(b)
        self.proc.stdin.flush()

    def read(self, n):
        r, _, _ = select.select([self.fd], [], [], self.timeout)
        return os.read(self.fd, n) if r else b""

    def reset_input_buffer(self):
        while select.select([self.fd], [], [], 0)[0]:
            if not os.read(self.fd, 65536):
                break

    def flush(self):
        pass

    def close(self):
        pass


def run(sim, flash, job, want_spi=False, board="dm1701"):
    with tempfile.TemporaryDirectory(prefix="rfoundry-f4wire-") as d:
        fin, fout = os.path.join(d, "in.bin"), os.path.join(d, "out.bin")
        open(fin, "wb").write(flash)
        proc = subprocess.Popen([sim, fin, fout], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE)
        radio = f4stub.F4Radio(PipePort(proc), log=lambda *a: None,
                               target=f4stub.BOARDS[board]["target"] if board in f4stub.BOARDS else None)
        # The simulator may still be starting on a loaded machine, and hello() allows 0.5 s once
        for attempt in range(20):
            try:
                radio.hello()
                break
            except stubtool.DumpError:
                if attempt == 19:
                    raise
        if board:
            radio.configure(board)
        result = job(radio, d)
        proc.stdin.close()
        log = proc.stderr.read().decode()
        proc.wait(10)
        out = open(fout, "rb").read()
        if want_spi == "sreg":
            out = (out, open(fout + ".sreg", "rb").read())
        elif want_spi:
            out = (out, open(fout + ".spi", "rb").read())
        return out, result, log


# A 4 KB block of 0xFF with a few bytes set (a NAND block's markers): the case LZ4 serves
MARKED = bytes(0x5A if i in (0, 1, 2048, 4095) else 0xFF for i in range(4096))

# A peripheral address PEEK must refuse on each short-record target: its flash controller
CONTROLLER = {"gd32f30x": 0x40022000, "at32f43x": 0x40023C00}


def short_main(sim, target):
    """Every board whose platform builds the target's stub (GD32F30x, AT32F43x), through that stub's real engine"""
    t = f4stub.TARGETS[target]
    fails = []

    def check(c, what):
        if not c:
            fails.append(what)
            print("FAIL: " + what)

    boards = sorted(k for k, b in f4stub.BOARDS.items() if b["target"] == target)
    for bid in boards:
        b = f4stub.BOARDS[bid]
        base, end = b["boot_end"], b["owned"][-1][1]
        o, e = base - 0x08000000, end - 0x08000000
        first = f4stub.sector_of(t.sectors(1024), base)[0]
        flash = bytearray((i * 5 + 3 + (i >> 11)) & 0xFF for i in range(0x100000))
        flash[0x3000:0x4000] = MARKED     # in the bootloader, which every board reads back below
        flash[o:o + 4] = (0x20017FF0).to_bytes(4, "little")
        app = bytearray((i * 3 + (i >> 9)) & 0xFF for i in range(250000))
        app[:4] = (0x20017FF0).to_bytes(4, "little")
        if b.get("first_stage"):    # an install image: the stage's head, its reset inside the stage
            size, sig = b["first_stage"]
            app[:len(sig)] = sig
            app[4:8] = (base + 0x101).to_bytes(4, "little")

        out, res, log = run(sim, bytes(flash), lambda r, d: r.write_image(bid, [(base, bytes(app))], backup_dir=d),
                            board=bid)
        erases = [int(x.split()[1]) for x in log.splitlines() if x.startswith("erase")]
        nsec = (end - base) // t.sectors(1024)[0][2]
        check("config %d %08X" % (b["id"], base) in log, "%s: record decoded by the stub (%r)" % (bid, log.splitlines()[:1]))
        check(res == (nsec, 0), "%s: install through the real engine %s" % (bid, res))
        check(erases[:1] == [first] and sorted(erases) == list(range(first, first + nsec)),
              "%s: the commit sector %d first, then the owned sectors (%d erases)" % (bid, first, len(erases)))
        check(out[:o] == bytes(flash[:o]), "%s: bootloader untouched" % bid)
        check(out[e:] == bytes(flash[e:]), "%s: the flash after the application untouched" % bid)
        check(out[o:o + len(app)] == bytes(app) and out[o + len(app):e].count(0xFF) == e - o - len(app),
              "%s: image in place, the rest erased" % bid)

        # An update behind the first stage the radio holds: the engine takes the record whose flash starts at the
        # application, erases nothing below it, and draws through the stage between the writes
        if b.get("first_stage"):
            at, nstage = base + size, size // t.sectors(1024)[0][2]
            head = bytearray(app[:size])
            head[0x40:0x44] = b"BGF1"
            one = bytearray(app[size:])
            one[:4] = (0x20010000).to_bytes(4, "little")
            two = bytearray(one)
            two[0x3010] ^= 0xFF
            had = bytearray(flash)
            had[o:e] = b"\xff" * (e - o)
            had[o:o + size + len(one)] = head + one

            def update(r, d):
                return r.write_image(bid, [(base, bytes(head + two))], backup_dir=d), r.app_base

            out, (res, left), log = run(sim, bytes(had), update, board=bid)
            lines = [x.split() for x in log.splitlines()]
            erases = [int(x[1]) for x in lines if x[0] == "erase"]
            bars = [int(x[-1], 16) for x in lines if x[0] == "draw" and x[2] == "06"]
            check(res[0] == 2 and erases == [first + nstage, first + nstage + 3],
                  "%s: an update behind the same stage erases only the application's sectors (%s, %s)" % (bid, res, erases))
            check(out[o:o + size + len(two)] == bytes(head + two) and left == base, "%s: the update in place" % bid)
            check(bars == [100] and sum(x[0] == "draw" for x in lines) == 2, "%s: drawn through the stage (%s)" % (bid, bars))

            def below(r, d):
                r.write_from(bid, at)
                got = []
                for op, payload in ((f4stub.OP_ERASE, bytes([first]) + t.magic.to_bytes(4, "big")),
                                    (f4stub.OP_PROGRAM, (at - 4).to_bytes(4, "big") + b"\x00" * 4)):
                    try:
                        r.request(op, payload, retries=0)
                        got.append("ok")
                    except stubtool.DumpError as ex:
                        got.append(str(ex))
                return got

            out, got, log = run(sim, bytes(had), below, board=bid)
            check(all("status 0x0F" in g for g in got) and out == bytes(had),
                  "%s: with the record at the application the engine refuses a write to the stage (%s)" % (bid, got))

        def reads(r, d):
            got = r.read_flash(0x08000000, 0x10000)
            bad = []
            mg = t.magic.to_bytes(4, "big")
            for op, payload in ((f4stub.OP_ERASE, bytes([first - 1]) + mg),             # the bootloader's last sector
                                (f4stub.OP_ERASE, bytes([first + 3]) + mg),             # interlock: the app is committed
                                (f4stub.OP_ERASE, bytes([first]) + f4stub.MAGIC.to_bytes(4, "big")),   # the F4 magic
                                (f4stub.OP_PROGRAM, (0x08000000).to_bytes(4, "big") + b"\x00" * 4),
                                (f4stub.OP_PROGRAM, (end - 4).to_bytes(4, "big") + b"\x00" * 4),   # interlock again
                                (f4stub.OP_PEEK, CONTROLLER[target].to_bytes(4, "big") + (4).to_bytes(2, "big"))):
                try:
                    r.request(op, payload, retries=0)
                    bad.append(op)
                except stubtool.DumpError:
                    pass
            refused = None
            try:
                r.erase(first - 1)                  # the tool's own refusal: the board's protected bootloader
            except f4stub.F4Error as ex:
                refused = str(ex)
            return got, bad, refused, r.packed

        out, (got, bad, refused, packed), log = run(sim, bytes(flash), reads, board=bid)
        check(got == bytes(flash[:0x10000]), "%s: read-back of the bootloader" % bid)
        check(packed > 0, "%s: READ blocks LZ4-compressed by the engine and decoded (%d)" % (bid, packed))
        check(bad == [], "%s: the engine refuses bootloader erase and program, the interlock, the other magic, a "
              "peripheral peek (%s)" % (bid, bad))
        check(refused is not None and "protected" in refused, "%s: the tool refuses the bootloader first (%s)" % (bid, refused))
        check(out == bytes(flash) and "erase" not in log, "%s: nothing changed by the refused requests" % bid)

        # unconfigured: the engine refuses every write itself
        def raw_writes(r, d):
            got = []
            mg = t.magic.to_bytes(4, "big")
            for op, payload in ((f4stub.OP_ERASE, bytes([first]) + mg),
                                (f4stub.OP_PROGRAM, (base + 0x1000).to_bytes(4, "big") + b"\x00" * 4)):
                try:
                    r.request(op, payload, retries=0)
                    got.append("ok")
                except stubtool.DumpError as ex:
                    got.append(str(ex))
            return got, r.board, r.app_base, r.target

        out, (got, bd, ab, tg), log = run(sim, bytes(flash), raw_writes, board=None)
        check(tg == target and bd is None and ab == 0, "%s: HELLO names the %s stub, unconfigured" % (bid, t.label))
        check(len(got) == 2 and all("status 0x11" in g for g in got), "%s: unconfigured: writes refused %s" % (bid, got))

        # a board of the other target: the tool refuses before CONFIG
        def other(r, d):
            try:
                r.configure("dm1701")
                return "configured"
            except f4stub.F4Error as ex:
                return str(ex)

        out, why, log = run(sim, bytes(flash), other, board=None)
        check("config" not in log and "%s stub runs" % t.label in why, "%s: an STM32F4 board refused (%s)" % (bid, why))

    print("f4stub_wire_check --%s %s (%d board%s, %d failure%s)" % (
        target[:4], "PASSED" if not fails else "FAILED", len(boards), "" if len(boards) == 1 else "s", len(fails),
        "" if len(fails) == 1 else "s"))
    return 0 if not fails else 1


def main():
    for flag, target in (("--gd32", "gd32f30x"), ("--at32", "at32f43x")):
        if sys.argv[1:2] == [flag]:
            return short_main(sys.argv[2] if len(sys.argv) > 2 else os.path.join(HERE, flag[2:] + "stubSim"), target)
    sim = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "f4stubSim")
    fails = []

    def check(c, what):
        if not c:
            fails.append(what)
            print("FAIL: " + what)

    boot = bytes((i * 7 + 1) & 0xFF for i in range(0xC000))
    flash = bytearray(boot + bytes((i * 5 + 3) & 0xFF for i in range(0x100000 - 0xC000)))
    flash[0xC000:0xC004] = (0x2001FFFC).to_bytes(4, "little")
    app = bytearray((i * 3 + (i >> 9)) & 0xFF for i in range(250000))
    app[:4] = (0x2001FFFC).to_bytes(4, "little")
    codec = bytes((i * 11) & 0xFF for i in range(0x40000))

    out, res, log = run(sim, bytes(flash), lambda r, d: r.write_image("dm1701", [(0x0800C000, bytes(app))], backup_dir=d))
    erases = [int(x.split()[1]) for x in log.splitlines() if x.startswith("erase")]
    check(res == (7, 0), "dm1701 install through the real engine %s" % (res,))
    check(erases[0] == 3 and sorted(erases) == [3, 4, 5, 6, 7, 8, 9], "dm1701 erases %s" % erases)
    check(out[:0xC000] == boot, "dm1701 bootloader untouched")
    check(out[0xC0000:] == bytes(flash[0xC0000:]), "dm1701 codec sectors untouched")
    check(out[0xC000:0xC000 + len(app)] == bytes(app) and out[0xC000 + len(app):0xC0000].count(0xFF) == 0xC0000 - 0xC000 - len(app),
          "dm1701 image in place, the rest of sectors 3-9 erased")
    check(not [x for x in log.splitlines() if x.startswith("draw")], "dm1701 no first stage: nothing drawn")
    # A first stage at the application base (its table's magic at + 0x40, boot/boot_gfx.h): the stub draws through
    # it the whole install, the commit sector's table back right after its erase
    staged = bytearray(app)
    staged[0x40:0x44] = b"BGF1"
    had = bytearray(flash)
    had[0xC040:0xC044] = b"BGF1"
    out, res, log = run(sim, bytes(had), lambda r, d: r.write_image("dm1701", [(0x0800C000, bytes(staged))], backup_dir=d))
    draws = [x.split()[1:] for x in log.splitlines() if x.startswith("draw")]
    bars = [int(x[2], 16) for x in draws[1:] if x[0] == "2" and x[1] == "06"]
    check(res == (7, 0) and out[0xC000:0xC000 + len(staged)] == bytes(staged), "first stage install %s" % (res,))
    check(draws[0][1:4] == ["01", "03", "04"] and len(bars) == len(draws) - 1 and bars == sorted(bars) and
          bars[-1:] == [100],
          "first stage: the updating screen, then the bar to 100 %s" % draws)
    # a build merged with the codec: sectors 10 and 11 written too
    out, res, log = run(sim, bytes(flash), lambda r, d: r.write_image("dm1701", [(0x0800C000, bytes(app)),
                                                                                 (0x080C0000, codec)], backup_dir=d))
    erases = [int(x.split()[1]) for x in log.splitlines() if x.startswith("erase")]
    check(sorted(erases) == [3, 4, 5, 6, 7, 8, 9, 10, 11] and out[0xC0000:] == codec, "dm1701 merged image %s" % erases)

    md_app = bytearray((i * 13 + 1) & 0xFF for i in range(0x080E0000 - 0x0800C000 - 4))
    md_app[:4] = (0x2001FFFC).to_bytes(4, "little")
    out, res, log = run(sim, bytes(flash), lambda r, d: r.write_image("md380", [(0x0800C000, bytes(md_app))], backup_dir=d),
                        board="md380")
    check(res[0] == 8, "md380 install: sectors 3-10 %s" % (res,))
    check(out[0xE0000:] == bytes(flash[0xE0000:]), "md380 codec sector 11 untouched")
    check(out[0xC000:0xC000 + len(md_app)] == bytes(md_app), "md380 image in place")

    def reads(r, d):
        got = r.read_flash(0x08000000, 0x10000)
        packed.append(r.packed)
        peek = r.peek(0x08000010, 16)
        bad = []
        for op, payload in ((f4stub.OP_ERASE, bytes([1]) + f4stub.MAGIC.to_bytes(4, "big")),
                            (f4stub.OP_ERASE, bytes([7]) + f4stub.MAGIC.to_bytes(4, "big")),
                            (f4stub.OP_PROGRAM, (0x08000000).to_bytes(4, "big") + b"\x00" * 4),
                            (f4stub.OP_PEEK, (0x40023C00).to_bytes(4, "big") + (4).to_bytes(2, "big"))):
            try:
                r.request(op, payload, retries=0)
                bad.append(op)
            except stubtool.DumpError:
                pass
        return got, peek, bad

    packed = []
    out, (got, peek, bad), log = run(sim, bytes(flash), reads)
    check(packed == [0], "the STM32F4 stub answers READ raw (%s)" % packed)
    check(got == bytes(flash[:0x10000]) and peek == bytes(flash[0x10:0x20]), "read-back and peek of the bootloader")
    check(bad == [], "refusals: bootloader erase, interlocked erase, bootloader program, peripheral peek (%s)" % bad)
    check(out == bytes(flash) and "erase" not in log, "nothing changed by the refused requests")

    # The SPI flash through the real engine: read it, write a changed copy (only the changed sectors), read it again
    spi = bytes((i * 13 + (i >> 12)) & 0xFF for i in range(0x100000))
    new = bytearray(spi)
    new[0x21000:0x21020] = b"\x00" * 32
    new[0xF0000:0xF1000] = b"\xff" * 4096

    def spi_job(r, d):
        first = r.read_flash(0, 0x40000, f4stub.MEM_SPI)
        res = r.spi_write(bytes(new), 0)
        return first, res, r.verify_file(bytes(new), 0, f4stub.MEM_SPI)

    out, (first, res, bad), log = run(sim, bytes(flash), spi_job, want_spi=True)
    out, spi_out = out
    check(first == spi[:0x40000], "SPI flash read through the real engine")
    check(res == (2, 254) and log.count("xerase") == 2, "SPI write: 2 sectors written %s" % (res,))
    check(spi_out == bytes(new) and bad == [], "SPI flash holds the new copy")
    check(out == bytes(flash), "internal flash untouched by SPI work")

    # The security registers through the real engine: read with the CRC, register 1 rewritten (only it), register 3
    # locked (LB3): the tool refuses it before sending, and the engine refuses it when asked anyway
    sregs = bytes((i * 29 + 7) & 0xFF for i in range(768))
    new = bytearray(sregs)
    new[5] ^= 0xFF

    def sreg_job(r, d):
        # the engine's side of a register write: on a board whose registers aren't protected regions (a real board's
        # factory calibration is, and the tool refuses it first: f4stub.py --self-test)
        keep = f4stub.BOARDS[r.board].get("protect", [])
        f4stub.BOARDS[r.board]["protect"] = []
        try:
            return sreg_steps(r, d)
        finally:
            f4stub.BOARDS[r.board]["protect"] = keep

    def sreg_steps(r, d):
        sr2, first = r.sreg_read_all()
        written = r.sreg_write(bytes(new), d)
        locked = bytearray(new)
        locked[600] ^= 0xFF
        try:
            r.sreg_write(bytes(locked), d)
            tool = "written"
        except f4stub.F4Error:
            tool = "refused"
        try:
            r.request(f4stub.OP_SWRITE, bytes([3]) + f4stub.MAGIC.to_bytes(4, "big") + bytes(256), retries=0)
            stub = "written"
        except stubtool.DumpError as e:
            stub = str(e)
        return sr2, first, written, tool, stub

    out, (sr2, first, written, tool, stub), log = run(sim, bytes(flash), sreg_job, want_spi="sreg")
    out, sreg_out = out
    check(sr2 == 0x22 and f4stub.F4Radio.sreg_locks(sr2) == [False, False, True], "status register 2: LB3 %02X" % sr2)
    check(first == sregs, "security registers read through the real engine")
    check(written == [1] and log.count("sreg ") == 1 and sreg_out == bytes(new), "only register 1 written %s" % written)
    check(tool == "refused" and "status 0x0F" in stub, "locked register 3: the tool and the engine refuse (%s)" % stub)

    # Other wiring (f4stub's test profile): its board record reaches the engine (SPI2, mode 3, chip select PB12), then
    # an install in sectors 3-7
    f4stub.BOARDS[f4stub.TEST_BOARD] = f4stub.test_board()
    out, res, log = run(sim, bytes(flash), lambda r, d: r.write_image(f4stub.TEST_BOARD, [(0x0800C000, bytes(md_app[:0x74000 - 4]))],
                                                                      backup_dir=d), board=f4stub.TEST_BOARD)
    del f4stub.BOARDS[f4stub.TEST_BOARD]
    check("config 254 2 3 1C" in log, "test profile record decoded by the stub: %r" % log.splitlines()[:1])
    check(res[0] == 5 and out[0x80000:] == bytes(flash[0x80000:]) and out[:0xC000] == boot,
          "test profile install: sectors 3-7, bootloader and codec sectors untouched %s" % (res,))

    # Unconfigured: the engine refuses every write itself (the tool's own check bypassed)
    def raw_writes(r, d):
        got = []
        for op, payload in ((f4stub.OP_ERASE, bytes([5]) + f4stub.MAGIC.to_bytes(4, "big")),
                            (f4stub.OP_PROGRAM, (0x08060000).to_bytes(4, "big") + b"\x00" * 4),
                            (f4stub.OP_XERASE, (0x3000).to_bytes(4, "big") + f4stub.MAGIC.to_bytes(4, "big"))):
            try:
                r.request(op, payload, retries=0)
                got.append("ok")
            except stubtool.DumpError as e:
                got.append(str(e))
        return got, r.board, r.app_base

    out, (got, bd, base), log = run(sim, bytes(flash), raw_writes, board=None)
    check(len(got) == 3 and all("status 0x11" in g for g in got), "unconfigured: every write refused %s" % got)
    check(bd is None and base == 0 and out == bytes(flash), "unconfigured: no board, no app base, nothing changed")

    # The registry holds the profiles to the boards' sources (tools/boards.py check); here only the record's id
    for bid, prof in f4stub.BOARDS.items():
        check(f4stub.config_record(bid)[0] == prof["id"], "%s: record board id" % bid)
    check(len({b["id"] for b in f4stub.BOARDS.values()}) == len(f4stub.BOARDS), "board ids are unique")

    print("f4stub_wire_check %s (%d failure%s)" % ("PASSED" if not fails else "FAILED", len(fails),
                                                   "" if len(fails) == 1 else "s"))
    return 0 if not fails else 1


if __name__ == "__main__":
    sys.exit(main())
