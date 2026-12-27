#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""serial_loader: write a firmware image through a radio's own update loader (update mode at power-on), over the
programming cable. The protocol is docs/spec/hardware-dm32.md 13.2. Every radio that speaks it is a board with
[flash.bootloader] id in its board.toml (the ID string its loader answers, also the magic of its firmware files);
--model picks one.

    serial_loader.py --model M rfoundry_M_codec.bin            a raw application image (linked for the board's app base)
    serial_loader.py FILE                                  a vendor firmware file (its ID names the radio; the 256-byte
                                                           header is stripped)
    serial_loader.py --stock FILE                          back to the stock firmware (same code path)
    serial_loader.py --model M IMAGE --wrap OUT            IMAGE as a vendor firmware file, for the vendor's updater
    serial_loader.py FILE --unwrap OUT                     the raw image inside a vendor firmware file
    serial_loader.py --model M IMAGE --port /dev/ttyUSB0 --dry-run   check the image and print the plan, touch nothing
    serial_loader.py --list-ports                          the USB-serial cables found
    serial_loader.py --probe                               identify the loader on the cable, write nothing
    serial_loader.py --self-test                           against a simulated loader, no radio

Update mode: the key combination is the board's [flash.bootloader] keys, printed before each flash. The loader below
the application is never written, so update mode stays available whatever is flashed.

Needs Python 3.8+ and pyserial (pip install pyserial). Runs on macOS, Linux and Windows.
"""
import argparse
import hashlib
import os
import struct
import sys
import time

# the board registry (tools/boards.py generates it): which radios speak this protocol, and their flash maps
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "rfoundry"))
from rfoundry import boards as rfoundryboards  # noqa: E402
from rfoundry import protect  # noqa: E402  (protected flash regions, board.toml [[flash.protect]])

SLOT_MAGIC = 0x43524444                 # "DDRC", first word of the slot header
FILE_END = b"END"                       # a vendor firmware file: the loader ID (board.toml [flash.bootloader] id),
                                        # 0xFF padding, END at 0xFD, then the image
FILE_HEADER = 0x100
BAUD = 115200
BLOCK = 1024
HEADER_BLOCK = 128

class Model:
    """What differs between the radios that share this loader: the ID the radio answers at step 3 (also the magic of
    its firmware files), the key combination, what the radio shows in update mode, and its flash map (from the board
    registry: the application base, the end of flash, RadioFoundry's codec slot)."""

    def __init__(self, id, name, magic, keys, sign, app_base, flash_end, slot, rom_base=None, protect=()):
        self.id = id
        self.name = name
        self.magic = magic
        self.keys = keys
        self.sign = sign			# what the radio shows in update mode ("" if not known)
        self.app_base = app_base
        self.flash_end = flash_end
        self.slot = slot			# RadioFoundry's codec slot address, or None
        self.rom_base = app_base if rom_base is None else rom_base	# where the program flash starts
        self.protect = list(protect)		# the board's [[flash.protect]]

    def check_erase(self):
        """Step 7 makes the loader erase the whole application area, app_base to the end of flash, whatever the image's
        size: refused when a protected region lies in it (no radio this loader serves has one there today)."""
        try:
            protect.check_absolute(self.protect, self.rom_base, self.app_base, self.flash_end,
                                   "let the loader erase")
        except protect.ProtectedError as e:
            raise FlashError(str(e))

    @property
    def app_max(self):
        return self.flash_end - self.app_base	# everything the loader may write

    @property
    def codec_slot(self):
        return self.slot is not None

    @property
    def tag(self):
        return self.magic.decode("ascii")


MODELS = {b.id: Model(b.id, b.model, b.loader_id.encode("ascii"), b.loader_keys, b.loader_sign, b.app_base,
                      b.flash_end, b.codec_slot[0] if b.codec_slot else None, b.rom_base, b.protect)
          for b in rfoundryboards.BOARDS.values() if b.loader_id}

ACK, CRC_REQ, SOH, STX, EOT, CAN, START, ABORT = 0x06, 0x43, 0x01, 0x02, 0x04, 0x18, 0x31, 0x41
STEP_TIMEOUT = 2.0                      # steps 1-6 and every 1 KB block
ERASE_TIMEOUT = 30.0                    # step 7: the radio erases the application area (up to about 15 s)
RETRIES = 4                             # resends of a block the radio didn't take, while the loader still answers
RUNS = 4                                # writes from the erase on, when the loader ended the transfer
QUIET = 1.0                             # silence after which the loader no longer waits for the rest of a block
OPEN_SETTLE = 0.5                       # after opening the port, before step 1 (SerialPort)
STRAY_MAX = 8                           # bytes read past at step 1 before 0x52 is sent again
STRAY_WAIT = 0.3                        # for each further byte after a stray one
LATE_ACK_WAIT = 0.2                     # after step 1, for late answers to a repeated 0x52, which are dropped

# USB-serial bridges used in programming cables: (VID, PID, name)
USB_SERIAL = [
    (0x1A86, 0x7523, "CH340"), (0x1A86, 0x5523, "CH341"), (0x1A86, 0x55D4, "CH9102"),
    (0x0403, 0x6001, "FTDI FT232R"), (0x0403, 0x6015, "FTDI FT231X"), (0x0403, 0x6010, "FTDI FT2232"),
    (0x0403, 0x6014, "FTDI FT232H"), (0x10C4, 0xEA60, "CP210x"), (0x067B, 0x2303, "PL2303"),
    (0x2100, 0x9E5D, "FTDI (RT Systems USB-K4Y)"), (0x1209, 0x7388, "AIOC"),
]

def update_mode_hint(model=None):
    """model None (a probe, the radio not known yet): every radio's key combination."""
    if model is None:
        return ("is the radio in update mode? Switch it off and hold its keys while switching it on (%s). Check the "
                "cable is pushed fully into the radio" % "; ".join("%s: %s" % (m.name, m.keys) for m in MODELS.values()))
    return ("is the radio in update mode? Switch it off, hold %s and switch it on%s. Check the cable is pushed fully "
            "into the radio" % (model.keys, ": " + model.sign[0].lower() + model.sign[1:] if model.sign else ""))


class FlashError(Exception):
    pass


class TransferLost(FlashError):
    """A block that ended the transfer. The loader takes a new one without a power cycle."""
    def __init__(self, block, why):
        super().__init__("step 8, block %d: %s. The application area is erased now: the radio won't start until a "
                         "flash completes. Enter update mode again and rerun" % (block, why))
        self.block, self.why = block, why


# ---------------------------------------------------------------------------------------------------------------
# pure logic

def crc16_xmodem(data, crc=0):
    """CRC-16/XMODEM: polynomial 0x1021, initial value 0, no reflection, no final XOR."""
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) if crc & 0x8000 else crc << 1
            crc &= 0xFFFF
    return crc


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def model_of(data):
    """The radio a vendor firmware file is for (its loader ID at the start), or None for a raw image."""
    return next((m for m in MODELS.values() if data.startswith(m.magic)), None)


def wrap(raw, model):
    """A vendor firmware file for model from a raw application image: what the vendor's own updater and CPS accept."""
    header = bytearray(b"\xff" * FILE_HEADER)
    header[:len(model.magic)] = model.magic
    header[FILE_HEADER - len(FILE_END):] = FILE_END
    return bytes(header) + raw


def unwrap(data, model):
    """(raw application image, 'vendor' or 'raw') from a file's bytes."""
    magic = model.magic
    if data.startswith(magic):
        if len(data) <= FILE_HEADER or data[FILE_HEADER - len(FILE_END):FILE_HEADER] != FILE_END:
            raise FlashError("starts with %s but the 256-byte header has no END at 0xFD: damaged file" % model.tag)
        return data[FILE_HEADER:], "vendor"
    for other in MODELS.values():
        if other is not model and data.startswith(other.magic):
            raise FlashError("a firmware file for the %s (%s), not the %s" % (other.name, other.tag, model.name))
    if data[:3] == b"BFU":
        raise FlashError("a Baofeng file of another version (%r), not %s" % (data[:9], model.tag))
    if data.startswith(b"\x7fELF"):
        raise FlashError("this is an ELF file: use the .bin")
    return data, "raw"


def check_image(raw, model):
    """Problems that stop a flash (raises) and facts worth printing (returned as lines)."""
    if not raw:
        raise FlashError("the image is empty")
    model.check_erase()
    if len(raw) > model.app_max:
        raise FlashError("the image is %d bytes: it does not fit 0x%08X..0x%08X (%d bytes)"
                         % (len(raw), model.app_base, model.flash_end, model.app_max))
    if raw[:16] == b"\xff" * 16 or raw[:16] == bytes(16):
        raise FlashError("the image starts with 16 blank bytes: not an application")
    notes = ["%d bytes, 0x%08X..0x%08X, %d blocks of 1 KB, sha256 %s"
             % (len(raw), model.app_base, model.app_base + len(raw), blocks_needed(len(raw)), sha256(raw))]
    if model.codec_slot and has_codec_slot(raw, model):
        notes.append("RadioFoundry codec slot at 0x%08X: present (DMR voice)" % model.slot)
    return notes


def has_codec_slot(raw, model):
    if not model.codec_slot:
        return False
    off = model.slot - model.app_base
    return len(raw) >= off + 4 and struct.unpack_from("<I", raw, off)[0] == SLOT_MAGIC


def blocks_needed(size):
    return (size + BLOCK - 1) // BLOCK


def header_block(name, size):
    """Step 7's 128-byte block: name, NUL, decimal size in ASCII, zero padded (the radio uses neither)."""
    n = os.path.basename(name).encode("ascii", "replace")[:HEADER_BLOCK - 16]
    body = n + b"\0" + str(size).encode("ascii")
    return body + bytes(HEADER_BLOCK - len(body))


def data_frame(n, chunk):
    """Step 8's frame after the 0x02 / 0x43 exchange: block number, its complement, 1024 bytes, CRC (big endian)."""
    chunk = chunk + bytes(BLOCK - len(chunk))
    return bytes([n & 0xFF, 0xFF - (n & 0xFF)]) + chunk + struct.pack(">H", crc16_xmodem(chunk))


def hexs(b):
    return " ".join("%02X" % x for x in b) if b else "nothing"


# ---------------------------------------------------------------------------------------------------------------
# the protocol

class Flasher:
    """Runs 13.2 over `port`: any object with write(bytes), read(n) returning what arrived (possibly nothing) within
    its own short timeout, and reset_input_buffer()."""

    def __init__(self, port, log=print, progress=None, step_timeout=STEP_TIMEOUT, erase_timeout=ERASE_TIMEOUT,
                 retries=RETRIES, runs=RUNS, quiet=QUIET, model=None):	# model None: probe() only
        self.model = model
        self.port = port
        self.log = log
        self.progress = progress
        self.step_timeout = step_timeout
        self.erase_timeout = erase_timeout
        self.retries = retries
        self.runs = runs
        self.quiet = quiet

    def read_exact(self, n, timeout):
        end = time.monotonic() + timeout
        out = b""
        while len(out) < n:
            chunk = self.port.read(n - len(out))
            if chunk:
                out += chunk
            elif time.monotonic() >= end:
                break
        return out

    def exchange(self, step, send, want, timeout=None, what=""):
        if send:
            self.port.write(send)
        got = self.read_exact(len(want), self.step_timeout if timeout is None else timeout)
        if got == want:
            return
        if not got:
            raise FlashError("step %d%s: no answer within %.0f s: %s"
                             % (step, what, self.step_timeout if timeout is None else timeout, update_mode_hint(self.model)))
        raise FlashError("step %d%s: the radio answered %s, expected %s" % (step, what, hexs(got), hexs(want)))

    def handshake(self):
        self.port.reset_input_buffer()
        # step 1, a few times: the radio may still be starting when the user presses Enter
        # A byte other than 06 at step 1 used to end the flash at once. On a PL2303 programming cable a stray byte has
        # answered step 1 even after the open's settle (00 three times, then 10, after the radio's own firmware had
        # been talking on the line): line noise, not the loader, and since the loader answers only once per power-on
        # each such stop cost a power cycle. So a few stray bytes are read past and 0x52 is sent again, within the
        # same three tries; nothing in the radio changes before the erase at step 7, so a repeat costs nothing. A
        # radio that answers only with other bytes (its firmware is running) still gets the hint below
        stray = b""
        for attempt in range(3):
            self.port.write(bytes([0x52]))
            got = self.read_exact(1, self.step_timeout)
            n = 0
            while got and got != bytes([ACK]) and n < STRAY_MAX:
                stray += got
                n += 1
                got = self.read_exact(1, STRAY_WAIT)
            if got == bytes([ACK]):
                break
        else:
            if stray:
                raise FlashError("step 1: the radio answered %s, never 06. If the screen is on, the radio runs its "
                                 "firmware, not the bootloader: %s" % (hexs(stray[:16]), update_mode_hint(self.model)))
            raise FlashError("step 1: no answer: " + update_mode_hint(self.model))
        # A repeated 0x52 can be answered late, and that 06 would be read as step 2's answer (seen: 06 06 06 where
        # 4D 01 09 was due, and the power-on lost). Wait for any late answers and drop them
        time.sleep(LATE_ACK_WAIT)
        self.port.reset_input_buffer()
        self.exchange(2, bytes([0x4D, 0, 0, 0, 1]), bytes([0x4D, 0x01, 0x09]))
        self.exchange(3, bytes([ACK]), self.model.magic, what=" (model)")
        self.exchange(4, bytes([0x45, 0, 0, 0, 0]), bytes([ACK]))

    def probe(self):
        """Steps 1-3 only, the loader's identification (13.2): (step 2 answer, step 3 answer) as received, whatever
        they are. Stops before step 4; nothing in the radio changes before the erase at step 7. For checking whether
        another HR_C7000 radio's update loader speaks this protocol and which model string it reports."""
        self.port.reset_input_buffer()
        for attempt in range(3):
            self.port.write(bytes([0x52]))
            got = self.read_exact(1, self.step_timeout)
            if got:
                break
        if got != bytes([ACK]):
            raise FlashError("step 1: %s: not this loader protocol, or not in update mode"
                             % ("answered " + hexs(got) if got else "no answer"))
        self.port.write(bytes([0x4D, 0, 0, 0, 1]))
        step2 = self.read_exact(3, self.step_timeout)
        self.port.write(bytes([ACK]))
        step3 = self.read_exact(32, self.step_timeout)  # up to 32 bytes, as many as arrive (one loader sends 9)
        return step2, step3

    def send_header(self, name, size):
        blk = header_block(name, size)
        self.log("   step 7: header sent, the radio erases the application area (up to about 15 s) ...")
        t0 = time.monotonic()
        self.exchange(7, bytes([0x00, 0xFF]) + blk + struct.pack(">H", crc16_xmodem(blk)), bytes([ACK, CRC_REQ]),
                      timeout=self.erase_timeout, what=" (erase)")
        self.log("   erased in %.1f s" % (time.monotonic() - t0))

    def settle(self):
        """Wait until the loader has been silent for `quiet` seconds, and drop what came."""
        end = time.monotonic() + 5 * self.quiet
        last = time.monotonic()
        while time.monotonic() - last < self.quiet and time.monotonic() < end:
            if self.port.read(64):
                last = time.monotonic()
        self.port.reset_input_buffer()

    def send_block(self, n, chunk):
        """One block. A damaged one is refused with 18, and the loader ends the transfer. A repeat of a block the loader
        has already ends the transfer too, without an answer. While the transfer is open the loader answers 43 to any
        byte, so no 43 to 02 means that it is over."""
        frame = data_frame(n, chunk)
        last = None
        for attempt in range(1 + self.retries):
            if attempt:
                self.log("   block %d: %s, sending it again (%d of %d)" % (n, last, attempt, self.retries))
                self.settle()       # the loader may still wait for the rest of the block
            self.port.write(bytes([STX]))
            got = self.read_exact(1, self.step_timeout)
            if got != bytes([CRC_REQ]):
                raise TransferLost(n, "answered %s to 02 instead of 43" % hexs(got))
            self.port.write(frame)
            got = self.read_exact(1, self.step_timeout)
            if got == bytes([ACK]):
                return
            last = "refused (18)" if got == bytes([CAN]) else "answered %s" % hexs(got)
            if got == bytes([CAN]):
                raise TransferLost(n, last)
        raise TransferLost(n, "%s after %d tries" % (last, 1 + self.retries))

    def transfer(self, raw, name):
        """Steps 5-9."""
        total = blocks_needed(len(raw))
        self.exchange(5, bytes([START]), bytes([CRC_REQ]))
        self.exchange(6, bytes([SOH]), bytes([CRC_REQ]))
        self.send_header(name, len(raw))
        for i in range(total):
            self.send_block((i + 1) & 0xFF, raw[i * BLOCK:(i + 1) * BLOCK])
            if self.progress:
                self.progress(i + 1, total)
        self.port.write(bytes([EOT]))
        self.read_exact(1, 0.5)     # the radio may answer before it restarts; not required

    def flash(self, raw, name="firmware.bin"):
        self.model.check_erase()		# before the radio is even asked: step 7 erases everything
        self.handshake()
        self.log("   bootloader found (%s)" % self.model.tag)
        first = None
        for run in range(1, self.runs + 1):
            try:
                self.transfer(raw, name)
                break
            except TransferLost as e:
                first = first or e
                if run == self.runs:
                    raise
                self.log("   block %d: %s: starting the write again from the erase (%d of %d)"
                         % (e.block, e.why, run, self.runs - 1))
            except FlashError as e:     # the radio restarted, or an answer of the new transfer got lost
                if not first:
                    raise
                if run == self.runs:
                    raise TransferLost(first.block, "%s, then %s" % (first.why, e))
            self.settle()
            self.port.write(bytes([ABORT]))     # ends a transfer that is still open; the loader ignores it otherwise
            self.settle()
        self.log("   done: the radio restarts")


# ---------------------------------------------------------------------------------------------------------------
# serial ports

def list_cables():
    """[(device, description)] of the USB-serial bridges known from the radios' programming cables."""
    try:
        from serial.tools import list_ports
    except ImportError:
        raise FlashError("pyserial is missing: pip install pyserial")
    out = []
    for p in list_ports.comports():
        for vid, pid, name in USB_SERIAL:
            if p.vid == vid and p.pid == pid:
                out.append((p.device, "%s %04X:%04X %s" % (name, vid, pid, p.description or "")))
    return out


def find_port(port=None):
    """The port to use: `port` if given, else the only known USB-serial cable."""
    if port:
        return port
    cables = list_cables()
    if len(cables) == 1:
        return cables[0][0]
    if not cables:
        raise FlashError("no USB-serial programming cable found (CH340, FTDI, CP210x, PL2303): plug it in, or give "
                         "--port (serial_loader.py --list-ports shows what was found)")
    raise FlashError("several USB-serial cables found (%s): give --port" % ", ".join(c[0] for c in cables))


class SerialPort:
    def __init__(self, device):
        try:
            import serial
        except ImportError:
            raise FlashError("pyserial is missing: pip install pyserial")
        try:
            self.s = serial.Serial(device, BAUD, bytesize=8, parity="N", stopbits=1, timeout=0.05,
                                   write_timeout=5)
        except serial.SerialException as e:
            raise FlashError("can't open %s: %s (close the CPS, qdmr and any terminal using it)" % (device, e))
        try:    # an FTDI cable passes received bytes on after 1 ms, not 16 (Linux only)
            self.s.set_low_latency_mode(True)
        except (AttributeError, NotImplementedError, OSError, ValueError):
            pass
        # Let the line settle before step 1. On a PL2303 programming cable a 0x52 sent straight after the open was
        # answered 00 twice, and the loader answers only once per power-on, so each try cost a power cycle; the same
        # 0x52 sent 0.5 s after the open was answered 06. Opening the port most likely glitches the line into a byte
        # the loader takes as step 1. Whatever arrived meanwhile is not an answer to anything we sent
        time.sleep(OPEN_SETTLE)
        self.s.reset_input_buffer()

    def write(self, b):
        self.s.write(b)
        self.s.flush()

    def read(self, n):
        return self.s.read(n)

    def reset_input_buffer(self):
        self.s.reset_input_buffer()

    def close(self):
        self.s.close()


# ---------------------------------------------------------------------------------------------------------------
# simulated bootloader (self-test)

class FakeBootloader:
    """The radio side of 13.2 as a serial port object. Checks every step, the header CRC, each block's number (with
    the 0xFF -> 0x00 wrap), complement and CRC, and keeps what was written. Faults: `corrupt` = block numbers whose
    first transfer arrives damaged, `silent` = never answers, `bad_step2` = a wrong model answer,
    `erase_reads` = empty reads before the erase answer, `model` = the step 3 answer. A damaged block (18 18), a block
    number other than the next (no answer) and 41 end the transfer; the loader then waits for a new one (31)."""

    MENU = 11

    def __init__(self, model, corrupt=(), silent=False, bad_step2=False, erase_reads=5):
        self.magic = model.magic
        self.inbuf = bytearray()
        self.out = bytearray()
        self.state = 1
        self.corrupt = set(corrupt)
        self.silent = silent
        self.bad_step2 = bad_step2
        self.erase_reads = erase_reads
        self.delay = 0
        self.expect_n = 1
        self.blocks = []
        self.header = None
        self.refused = 0
        self.restarts = 0       # transfers started after one that failed
        self.done = False
        self.errors = []

    def reset_input_buffer(self):
        self.out.clear()

    def read(self, n):
        if self.delay:
            self.delay -= 1
            return b""
        r = bytes(self.out[:n])
        del self.out[:n]
        return r

    def write(self, b):
        if self.silent:
            return
        self.inbuf += b
        while self.step():
            pass

    def take(self, want):
        if len(self.inbuf) < len(want) or bytes(self.inbuf[:len(want)]) != want:
            return False
        del self.inbuf[:len(want)]
        return True

    def step(self):
        s, ib = self.state, self.inbuf
        if not ib:
            return False
        fixed = {1: (b"\x52", b"\x06"), 2: (b"\x4D\x00\x00\x00\x01", b"\x4D\x01\x09"), 3: (b"\x06", self.magic),
                 4: (b"\x45\x00\x00\x00\x00", b"\x06"), 5: (b"\x31", b"\x43"), 6: (b"\x01", b"\x43")}
        if s in fixed:
            want, answer = fixed[s]
            if len(ib) < len(want):
                return False
            if not self.take(want):
                self.errors.append("step %d: got %s" % (s, hexs(bytes(ib[:len(want)]))))
                ib.clear()
                return False
            if s == 2 and self.bad_step2:
                answer = b"\x4D\x01\x08"
            self.out += answer
            self.state += 1
            return True
        if s == 7:
            if len(ib) < 2 + HEADER_BLOCK + 2:
                return False
            frame = bytes(ib[:2 + HEADER_BLOCK + 2])
            del ib[:len(frame)]
            blk = frame[2:2 + HEADER_BLOCK]
            if frame[:2] != b"\x00\xFF" or struct.unpack(">H", frame[-2:])[0] != crc16_xmodem(blk):
                self.errors.append("header block")
                return self.end(bytes([CAN, CAN]))
            name, rest = blk.split(b"\0", 1)
            self.header = (name.decode("ascii"), int(rest.split(b"\0")[0]))
            self.blocks, self.expect_n = [], 1
            self.delay = self.erase_reads
            self.out += bytes([ACK, CRC_REQ])
            self.state = 8
            return True
        if s == self.MENU:      # no transfer open: only a new one's start is taken
            c = ib.pop(0)
            if c == START:
                self.out.append(CRC_REQ)
                self.state = 6
                self.restarts += 1
            return True
        if s == 8:              # a transfer is open: 43 to any byte, then what the byte says
            c = ib.pop(0)
            self.out.append(CRC_REQ)
            if c == STX:
                self.state = 9
            elif c == EOT:
                self.done = True
                self.state = 10
            elif c == ABORT:
                return self.end(bytes([CAN, CAN]))
            else:
                self.errors.append("expected 02 or 04, got %02X" % c)
            return True
        if s == 9:              # one data frame
            if len(ib) < 2 + BLOCK + 2:
                return False
            frame = bytearray(ib[:2 + BLOCK + 2])
            del ib[:len(frame)]
            n = frame[0]
            if n in self.corrupt:
                self.corrupt.discard(n)
                frame[10] ^= 0x40           # line noise on the first transfer
            data = bytes(frame[2:2 + BLOCK])
            self.state = 8
            if frame[1] != 0xFF - n:
                return True                 # dropped without an answer
            if n != (self.expect_n & 0xFF):
                return self.end(b"")
            if struct.unpack(">H", bytes(frame[-2:]))[0] != crc16_xmodem(data):
                self.refused += 1
                return self.end(bytes([CAN, CAN]))
            self.blocks.append(data)
            self.expect_n += 1
            self.out.append(ACK)
            return True
        ib.clear()
        return False

    def end(self, answer):
        """The transfer is over: back to waiting for a new one."""
        self.out += answer
        self.state = self.MENU
        return True

    def image(self):
        return b"".join(self.blocks)[:self.header[1]] if self.header else b""


def self_test():
    fails = []

    def check(cond, what):
        if not cond:
            fails.append(what)
            print("FAIL: " + what)

    quiet = lambda *a: None
    # two radios of the registry on this loader: one with RadioFoundry's codec slot, and another one
    M0 = next(m for m in MODELS.values() if m.slot and m.sign)
    F = lambda *a, **k: Flasher(*a, **dict({"model": M0}, **k))
    FB = lambda **k: FakeBootloader(**dict({"model": M0}, **k))
    check(crc16_xmodem(b"123456789") == 0x31C3, "CRC-16/XMODEM check value")
    check(crc16_xmodem(b"") == 0, "CRC of nothing")
    hb = header_block("/x/rfoundry_dm32_codec.bin", 870000)
    check(len(hb) == 128 and hb.startswith(b"rfoundry_dm32_codec.bin\x00870000\x00"), "header block %r" % hb[:32])
    f = data_frame(256, b"\x01\x02")
    check(f[:2] == b"\x00\xFF" and len(f) == 1028 and f[4:1026] == bytes(1022), "block number wraps, zero padding")

    raw = bytes((i * 31 + (i >> 10)) & 0xFF for i in range(300 * 1024 + 517))    # 301 blocks: numbers wrap
    packed = wrap(raw, M0)
    check(unwrap(packed, M0) == (raw, "vendor"), "vendor header stripped")
    check(unwrap(raw, M0) == (raw, "raw"), "raw image kept")
    for bad, what in ((packed[:0xFD] + b"XYZ" + raw, "header without END"), (b"\x7fELF" + bytes(100), "ELF"),
                      (b"BFUV31-V1" + bytes(300), "other Baofeng version")):
        try:
            unwrap(bad, M0)
            check(False, "refuses " + what)
        except FlashError:
            pass
    for bad, what in ((b"", "empty"), (b"\x01" * (M0.app_max + 1), "too big"), (b"\xff" * 4096, "blank")):
        try:
            check_image(bad, M0)
            check(False, "check_image refuses " + what)
        except FlashError:
            pass
    check(len(check_image(b"\x01" * M0.app_max, M0)) == 1, "an image filling the area fits")
    m18 = next(m for m in MODELS.values() if m is not M0)	# another radio on the same loader
    packed18 = wrap(raw, m18)
    check(unwrap(packed18, m18) == (raw, "vendor"), "%s file header stripped" % m18.name)
    for data, model, what in ((packed18, M0, "a %s file for the %s" % (m18.name, M0.name)),
                              (packed, m18, "a %s file for the %s" % (M0.name, m18.name))):
        try:
            unwrap(data, model)
            check(False, "refuses " + what)
        except FlashError as e:
            check("not the" in str(e), "message names both radios: %s" % e)
    slot = bytearray(b"\x01" * (M0.slot - M0.app_base)) + struct.pack("<I", SLOT_MAGIC) + bytes(100)
    check(has_codec_slot(bytes(slot), M0) and not has_codec_slot(raw, M0), "codec slot detection")

    fake = FB(corrupt={3, 255, 0})
    seen = []
    F(fake, log=quiet, progress=lambda d, t: seen.append(d), step_timeout=0.2, quiet=0.02).flash(raw, "rfoundry.bin")
    check(not fake.errors, "bootloader saw errors: %s" % fake.errors)
    fake18 = FB(model=m18)
    F(fake18, log=quiet, step_timeout=0.2, model=m18).flash(raw[:5000], "rfoundry18.bin")
    check(not fake18.errors and fake18.image() == raw[:5000], "%s flash through its own ID" % m18.name)
    try:
        F(FB(), log=quiet, step_timeout=0.2, model=m18).flash(raw[:1024])
        check(False, "a %s answering a %s flash stops" % (M0.name, m18.name))
    except FlashError as e:
        check("step 3 (model)" in str(e), "wrong model stops at step 3: %s" % e)
    check(m18.keys in update_mode_hint(m18) and M0.sign[1:] in update_mode_hint(M0), "update mode hints per radio")
    check(fake.header == ("rfoundry.bin", len(raw)), "header name and size %r" % (fake.header,))
    check(fake.image() == raw, "image written byte for byte (block numbers 1..255, 0, 1..)")
    check(len(fake.blocks) == 301 and fake.refused == fake.restarts == 3,
          "three damaged blocks, each followed by a new write (%d, %d)" % (fake.refused, fake.restarts))
    check(fake.done and seen[-1] == 301, "EOT sent, progress to the end")

    fake_always = FB()
    fake_always.corrupt = type("Always", (set,), {"discard": lambda self, x: None})({2})
    try:
        F(fake_always, log=quiet, step_timeout=0.2, quiet=0.02, runs=3).flash(raw[:4096])
        check(False, "a block refused every time stops the flash")
    except FlashError as e:
        check("block 2" in str(e) and fake_always.refused == 3, "message names the block: %s" % e)

    for fk, want in ((FB(silent=True), "update mode"), (FB(bad_step2=True), "step 2")):
        try:
            F(fk, log=quiet, step_timeout=0.05).flash(raw[:1024])
            check(False, "fails: " + want)
        except FlashError as e:
            check(want in str(e), "error mentions %r: %s" % (want, e))

    fake = FB()
    s2, s3 = F(fake, log=quiet, step_timeout=0.05).probe()
    check(s2 == b"\x4D\x01\x09" and s3 == M0.magic, "probe reads the loader's identification: %s %r" % (hexs(s2), s3))
    check(fake.state == 4 and not fake.blocks and fake.header is None, "probe stops before step 4")
    check(model_of(packed18) is m18 and model_of(raw) is None, "a vendor file names its radio, a raw image none")
    check(unwrap(wrap(raw, M0), M0)[0] == raw, "wrap and unwrap round trip")
    other = Model("other", "another radio", b"OTHER-LDR", "?", "", M0.app_base, M0.flash_end, None)
    s2, s3 = F(FB(model=other), log=quiet, step_timeout=0.05).probe()
    check(s3 == b"OTHER-LDR", "probe reports another model string: %r" % s3)
    try:
        F(FB(silent=True), log=quiet, step_timeout=0.05).probe()
        check(False, "probe of a silent radio fails")
    except FlashError as e:
        check("step 1" in str(e), "silent probe names step 1: %s" % e)

    # a protected region in the area step 7 erases: refused before the radio is asked anything
    cal = {"mem": "progmem", "start": M0.flash_end - M0.rom_base - 0x1000, "end": M0.flash_end - M0.rom_base,
           "what": "test (x.md 1)"}
    guarded = Model("guarded", "a radio", M0.magic, "?", "", M0.app_base, M0.flash_end, None, M0.rom_base, [cal])
    fake = FB(model=guarded)
    for what, call in (("check_image", lambda: check_image(raw, guarded)),
                       ("flash", lambda: F(fake, model=guarded, log=quiet, step_timeout=0.05).flash(raw[:1024]))):
        try:
            call()
            check(False, "%s refuses a protected region in the erased area" % what)
        except FlashError as e:
            check("protected region" in str(e) and fake.state == 1 and not fake.inbuf,
                  "%s refuses a protected region in the erased area, nothing sent (%s)" % (what, e))
    fake = FB(erase_reads=10 ** 9)
    try:
        F(fake, log=quiet, step_timeout=0.05, erase_timeout=0.2).flash(raw[:1024])
        check(False, "erase timeout")
    except FlashError as e:
        check("step 7" in str(e), "erase timeout names step 7: %s" % e)

    print("serial_loader self-test %s (%d failure%s)" % ("PASSED" if not fails else "FAILED", len(fails),
                                                    "" if len(fails) == 1 else "s"))
    return 0 if not fails else 1


# ---------------------------------------------------------------------------------------------------------------

def load(path, model):
    """(raw image, kind) from a file, checked."""
    with open(path, "rb") as f:
        data = f.read()
    raw, kind = unwrap(data, model)
    return raw, kind


def progress_bar(done, total):
    sys.stdout.write("\r   writing %d/%d blocks (%d%%)" % (done, total, done * 100 // total))
    sys.stdout.flush()
    if done == total:
        sys.stdout.write("\n")


def run(image_path, model, port=None, dry_run=False, yes=False, log=print, stock=False):
    """Check, announce update mode, flash. Raises FlashError. Used by dm32_migrate.py too."""
    raw, kind = load(image_path, model)
    log("image %s: %s" % (image_path, "vendor %s file, header stripped" % model.tag if kind == "vendor" else
                          "raw application image"))
    for line in check_image(raw, model):
        log("   " + line)
    if stock and has_codec_slot(raw, model):
        log("   ! --stock, but this is a RadioFoundry image (it has the RadioFoundry codec slot)")
    if not stock and model.codec_slot and not has_codec_slot(raw, model):
        log("   no RadioFoundry codec slot: fine for a stock file; a RadioFoundry image without it has no DMR voice "
            "(tools/hrc7000_codec.py merges it)")
    if dry_run:
        try:
            dev = find_port(port)
        except FlashError as e:
            dev = "(%s)" % e
        log("[dry run] would use %s at 115200 8N1, wait for update mode and write %d blocks" %
            (dev, blocks_needed(len(raw))))
        return raw
    dev = find_port(port)
    log("cable: %s" % dev)
    log("")
    log("   Radio: switch it OFF. Hold %s and switch it on while" % model.keys)
    log("   holding both. %s Release the keys. Keep the cable in." %
        ("%s: that is update mode." % model.sign if model.sign else "The radio stays dark or shows no normal "
         "start-up: that is update mode."))
    if not yes:
        if not sys.stdin.isatty():
            raise FlashError("needs you at the radio: run in a terminal, or pass --yes")
        input("   Press Enter when the radio is in update mode (Ctrl-C stops; nothing is written yet) ")
    sp = SerialPort(dev)
    try:
        Flasher(sp, log=log, progress=progress_bar, model=model).flash(raw, os.path.basename(image_path))
    finally:
        sp.close()
    log("If the radio does not start: remove and refit the battery, then switch it on. Update mode still works")
    log("(%s at power-on) to flash again or go back to stock." % model.keys)
    return raw


def probe(port=None, log=print):
    """--probe: identify the update loader of the radio on the cable, write nothing."""
    dev = find_port(port)
    log("cable: %s. The radio must be in its update mode already (%s)"
        % (dev, "; ".join("%s: %s at power-on" % (m.name, m.keys) for m in MODELS.values())))
    sp = SerialPort(dev)
    try:
        s2, s3 = Flasher(sp, log=log).probe()
    finally:
        sp.close()
    log("   step 2 answer: %s (the loaders known so far answer 4D 01 09)" % (hexs(s2) if s2 else "none"))
    log("   step 3 answer: %r (%s)" % (s3, next(("the %s's loader" % m.name for m in MODELS.values() if m.magic == s3),
                                              "not a known loader ID: " + ", ".join(m.tag for m in MODELS.values()))))
    log("   stopped before step 4: nothing was written. Switch the radio off to leave update mode")
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description="Flash a radio through its own update loader (update mode at power-on) "
                                             "over the programming cable.",
                                 epilog=__doc__.split("\n\n", 1)[1], formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("image", nargs="?", help="raw application image or a _BFUV32.bin file")
    ap.add_argument("--model", choices=sorted(MODELS),
                    help="the radio (needed for a raw image; a vendor file names its own)")
    ap.add_argument("--wrap", metavar="OUT", help="write IMAGE as the radio's vendor firmware file to OUT (for the "
                    "vendor's updater), flash nothing")
    ap.add_argument("--unwrap", metavar="OUT", help="write the raw application image of the vendor file IMAGE to OUT")
    ap.add_argument("--stock", metavar="FILE", help="flash Baofeng's stock firmware file back (recovery)")
    ap.add_argument("--port", help="serial port of the programming cable (default: the only CH340/FTDI/CP210x/PL2303)")
    ap.add_argument("--dry-run", action="store_true", help="check the image and print the plan; touch nothing")
    ap.add_argument("--yes", "-y", action="store_true", help="don't wait for Enter before flashing")
    ap.add_argument("--list-ports", action="store_true", help="list the USB-serial cables found")
    ap.add_argument("--probe", action="store_true", help="only identify the loader (steps 1-3): print what it "
                    "answers, write nothing. For another HR_C7000 radio in its update mode")
    ap.add_argument("--self-test", action="store_true", help="run against a simulated bootloader")
    a = ap.parse_args(argv)
    if a.self_test:
        return self_test()
    try:
        if a.list_ports:
            cables = list_cables()
            for dev, desc in cables:
                print("%s  %s" % (dev, desc))
            if not cables:
                print("no USB-serial cable found")
            return 0
        if a.probe:
            return probe(a.port)
        path = a.stock or a.image
        if not path or (a.stock and a.image):
            ap.error("give one image, or --stock FILE")
        with open(path, "rb") as f:
            named = model_of(f.read(64))
        if a.model and named and named is not MODELS[a.model]:
            raise FlashError("%s is a firmware file for the %s, not the %s" % (path, named.name, MODELS[a.model].name))
        model = MODELS[a.model] if a.model else named
        if model is None:
            ap.error("which radio? %s is a raw image: give --model (%s)" % (path, ", ".join(sorted(MODELS))))
        if a.wrap or a.unwrap:
            with open(path, "rb") as f:
                data = f.read()
            raw, kind = unwrap(data, model)
            if a.unwrap and kind != "vendor":
                raise FlashError("%s is not a %s file" % (path, model.tag))
            with open(a.wrap or a.unwrap, "wb") as f:
                f.write(wrap(raw, model) if a.wrap else raw)
            print("wrote %s" % (a.wrap or a.unwrap))
            return 0
        run(path, model, a.port, a.dry_run, a.yes, stock=bool(a.stock))
        return 0
    except FlashError as e:
        print("serial_loader: %s" % e, file=sys.stderr)
        return 1
    except OSError as e:
        print("serial_loader: %s" % e, file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("\nserial_loader: stopped", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
