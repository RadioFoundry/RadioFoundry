#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Find an STM32F4 board's pins from the host, over the debug link's SoC register access (docs/spec/debuglink.md
3.24), on a radio running a RadioFoundry image that drives only its USB pins.

  stm32_gpio_probe.py snapshot              every port's mode, pull, input and output state
  stm32_gpio_probe.py watch                 print each input pin that changes level (press keys, turn knobs)
  stm32_gpio_probe.py keys [NAME...]        name each key in turn: the pins that change while it is pressed
  stm32_gpio_probe.py pull PIN up|down      hold one pin's internal pull for --seconds, then restore it
  stm32_gpio_probe.py scan                  each input pin in turn: pull-up, then pull-down, then restored
  stm32_gpio_probe.py strobe                with one key held: drive each free pin low in turn, report what follows
  stm32_gpio_probe.py drive                 each free pin in turn driven high, then low, then let go (find an LED)
  stm32_gpio_probe.py adc                   ADC1's 16 external channels, read over and over (turn a knob, find a pot)

Only pins in input mode are ever touched, and only through their internal pull resistors (about 40 kOhm, RM0090
"I/O port characteristics"): strong enough to switch a transistor or a MOSFET gate (a backlight, an LED), too weak to
fight another chip's output, so nothing is driven against anything. Output, alternate function and analog pins are
reported and left alone. Every pin's pull is put back as it was found, also on Ctrl-C.

strobe and drive are the commands that drive a pin, and only a free pin, one that follows both of its pulls (nothing
else drives it, so the output fights nothing). strobe drives each low for --seconds; It finds a key matrix's strobe lines: with a key held,
the pin whose low level shows up on another input is that key's strobe, and the input its return line.

Skipped by default: the debug port (PA13, PA14), the OTG_FS USB pins (PA11, PA12) and the oscillator pins (PC14,
PC15, PH0, PH1). --skip adds more (a board's known lines), --only limits a scan to some.

A pull can still switch something on that matters (a transmitter enable among them). Keep an antenna or a dummy load
on the radio while scanning, and keep each step short (--seconds)."""
import argparse
import os
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rfoundry_debug  # noqa: E402

GPIO_BASE, GPIO_STRIDE = 0x40020000, 0x400		# GPIOA, then one port every 1 KB (RM0090 memory map)
PORTS = "ABCDEFGHI"
MODER, PUPDR, IDR, ODR, BSRR = 0x00, 0x0C, 0x10, 0x14, 0x18
MODES = ("in", "out", "af", "analog")
PULLS = ("none", "up", "down", "reserved")
SKIP = ("PA11", "PA12", "PA13", "PA14", "PC14", "PC15", "PH0", "PH1")


def pin_name(port, n):
    return "P%s%d" % (port, n)


def parse_pin(s):
    s = s.upper()
    if len(s) < 3 or s[0] != "P" or s[1] not in PORTS or not s[2:].isdigit() or int(s[2:]) > 15:
        raise argparse.ArgumentTypeError("%r: a pin is PA0..PI15" % s)
    return s[1], int(s[2:])


def base(port):
    return GPIO_BASE + GPIO_STRIDE * PORTS.index(port)


class Probe:
    def __init__(self, link, ports):
        self.link, self.ports = link, ports

    def reg(self, port, off, value=None):
        return self.link.soc_reg(base(port) + off, value)

    def state(self, port):
        moder, pupdr, idr, odr = (self.reg(port, o) for o in (MODER, PUPDR, IDR, ODR))
        return [(MODES[(moder >> 2 * n) & 3], PULLS[(pupdr >> 2 * n) & 3], (idr >> n) & 1, (odr >> n) & 1)
                for n in range(16)]

    def inputs(self):
        """Each port's input levels, the skipped pins (USB traffic, the debug port) masked to 0."""
        mask = {p: 0xFFFF for p in self.ports}
        for s in SKIP:
            p, n = parse_pin(s)
            if p in mask:
                mask[p] &= ~(1 << n)
        return {p: self.reg(p, IDR) & mask[p] for p in self.ports}

    def set_pull(self, port, n, pull):
        """Set one pin's pull (an index into PULLS); returns the old one. Read-modify-write of PUPDR only."""
        v = self.reg(port, PUPDR)
        old = (v >> 2 * n) & 3
        self.reg(port, PUPDR, (v & ~(3 << 2 * n)) | (pull << 2 * n))
        return old


def present_ports(link):
    """The ports this part has: a missing port's registers read back as zero and ignore writes, so only the ports
    the debug link answers for with a nonzero mode or input register, plus A to E (every STM32F4 package has them)."""
    out = []
    for p in PORTS:
        try:
            moder, idr = link.soc_reg(base(p) + MODER), link.soc_reg(base(p) + IDR)
        except rfoundry_debug.DebugLinkError:
            continue
        if p in "ABCDE" or moder or idr:
            out.append(p)
    return out


def cmd_snapshot(pr, args):
    for p in pr.ports:
        st = pr.state(p)
        cells = []
        for n, (m, pu, i, o) in enumerate(st):
            c = "%-5s%-3s %-6s in=%d" % (pin_name(p, n), m, pu, i)
            if m == "out":
                c += " out=%d" % o
            cells.append(c)
        for k in range(0, 16, 4):
            print("   ".join(cells[k:k + 4]))
        print()
    return 0


def cmd_watch(pr, args):
    print("watching %s; press keys now (Ctrl-C stops)" % ", ".join("P" + p for p in pr.ports))
    last = pr.inputs()
    t0 = time.monotonic()
    try:
        while True:
            now = pr.inputs()
            for p in pr.ports:
                ch = last[p] ^ now[p]
                for n in range(16):
                    if ch >> n & 1:
                        print("%7.2f s  %-5s %d -> %d" % (time.monotonic() - t0, pin_name(p, n), last[p] >> n & 1,
                                                         now[p] >> n & 1))
            last = now
            time.sleep(args.interval)
    except KeyboardInterrupt:
        print()
    return 0


KEYS = ("PTT", "SK1", "SK2", "top key", "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "*", "#", "MENU", "BACK",
        "up", "down")


def cmd_keys(pr, args):
    names = args.names or KEYS
    print("Each key in turn: press it, hold it about a second, release it, then press Enter here ('s' Enter skips "
          "it, 'q' Enter stops). A pin shows in [brackets] as soon as it changes; a key that shows nothing is on a "
          "keypad line the radio isn't driving yet.")
    found = []
    for name in names:
        changed, stop = {}, threading.Event()

        def poll():
            base = pr.inputs()
            while not stop.is_set():
                now = pr.inputs()
                for p in pr.ports:
                    ch = base[p] ^ now[p]
                    for n in range(16):
                        if ch >> n & 1 and pin_name(p, n) not in changed:
                            changed[pin_name(p, n)] = "%d->%d" % (base[p] >> n & 1, now[p] >> n & 1)
                            sys.stdout.write("[%s %s] " % (pin_name(p, n), changed[pin_name(p, n)]))
                            sys.stdout.flush()
                time.sleep(args.interval)

        t = threading.Thread(target=poll, daemon=True)
        t.start()
        try:
            ans = input("  %-8s: " % name).strip().lower()
        except (KeyboardInterrupt, EOFError):
            ans = "q"
        stop.set()
        t.join()
        if ans == "q":
            break
        if ans == "s":
            continue
        pins = ", ".join("%s %s" % kv for kv in sorted(changed.items())) or "nothing changed"
        print("           %s" % pins)
        found.append((name, pins))
    print("\nsummary")
    for name, pins in found:
        print("  %-8s %s" % (name, pins))
    return 0


def free_pin(pr, port, n):
    """True when both pulls win on an input pin (nothing else drives it); its pull is restored."""
    old = pr.set_pull(port, n, PULLS.index("up"))
    try:
        time.sleep(0.005)
        up = pr.reg(port, IDR) >> n & 1
        pr.set_pull(port, n, PULLS.index("down"))
        time.sleep(0.005)
        down = pr.reg(port, IDR) >> n & 1
    finally:
        pr.set_pull(port, n, old)
    return up == 1 and down == 0


def drive_low(pr, port, n, seconds):
    """Drive one pin low for some seconds, then put its mode back (an input: nothing is left driven)."""
    moder = pr.reg(port, MODER)
    pr.reg(port, BSRR, 1 << (n + 16))		# the output latch low first, so the pin never goes high
    pr.reg(port, MODER, (moder & ~(3 << 2 * n)) | (1 << 2 * n))
    try:
        time.sleep(seconds)
        return pr.inputs()
    finally:
        pr.reg(port, MODER, (pr.reg(port, MODER) & ~(3 << 2 * n)) | (moder & (3 << 2 * n)))


def cmd_strobe(pr, args):
    skip = {parse_pin(s) for s in SKIP} | set(args.skip or ())
    cands = []
    for p in pr.ports:
        for n, (m, pu, i, o) in enumerate(pr.state(p)):
            if m == "in" and (p, n) not in skip and free_pin(pr, p, n):
                cands.append((p, n))
    print("%d free pins to drive low, one at a time for %.2f s each: %s"
          % (len(cands), args.seconds, " ".join(pin_name(p, n) for p, n in cands)))
    if not args.yes:
        input("Hold the key down now and keep holding it, then press Enter ")
    hits = []
    for p, n in cands:
        before = pr.inputs()
        after = drive_low(pr, p, n, args.seconds)
        fell = [pin_name(q, k) for q in pr.ports for k in range(16)
                if (q, k) != (p, n) and before[q] >> k & 1 and not after[q] >> k & 1]
        if fell:
            print("  %-5s low -> %s" % (pin_name(p, n), ", ".join(fell)))
            hits.append((pin_name(p, n), fell))
    print("done; every pin is back as an input" + ("" if hits else ": nothing followed any pin"))
    return 0


def drive_level(pr, port, n, high, seconds, during=None):
    """Drive one pin to a level for some seconds, then put its mode back (an input again). during(): called once the
    level has settled, while it is still driven; its result is returned."""
    moder = pr.reg(port, MODER)
    pr.reg(port, BSRR, 1 << (n if high else n + 16))	# the output latch first, so the pin starts at that level
    pr.reg(port, MODER, (moder & ~(3 << 2 * n)) | (1 << 2 * n))
    try:
        time.sleep(seconds)
        return during() if during else None
    finally:
        pr.reg(port, MODER, (pr.reg(port, MODER) & ~(3 << 2 * n)) | (moder & (3 << 2 * n)))


def cmd_drive(pr, args):
    skip = {parse_pin(s) for s in SKIP} | set(args.skip or ())
    cands = []
    for p in pr.ports:
        for n, (m, pu, i, o) in enumerate(pr.state(p)):
            if m == "in" and (p, n) not in skip and free_pin(pr, p, n):
                cands.append((p, n))
    print("%d free pins, each driven high then low for %.1f s: %s"
          % (len(cands), args.seconds, " ".join(pin_name(p, n) for p, n in cands)))
    chans = [ADC_PINS.index("P%s%d" % pin) for pin in (args.adc or ())]
    cands = [c for c in cands if "P%s%d" % c not in ("P%s%d" % pin for pin in (args.adc or ()))]
    if not args.yes:
        input("Antenna or dummy load on? Watch the radio, then press Enter ")
    usable, saved = None, None
    if chans:
        usable = [ch in chans for ch in range(16)]
        saved = adc_setup(pr.link)
    try:
        def sample():
            return [adc_read(pr.link, ch, usable) for ch in chans]
        rest = sample() if chans else None
        if chans:
            print("ADC at rest: " + "  ".join("%s=%d" % (ADC_PINS[ch], v) for ch, v in zip(chans, rest)))
        for p, n in cands:
            for high in (True, False):
                got = drive_level(pr, p, n, high, args.seconds, sample if chans else None)
                line = "%-5s %s" % (pin_name(p, n), "HIGH" if high else "low ")
                if chans:
                    line += "   " + "  ".join("%s=%4d%s" % (ADC_PINS[ch], v, " <--" if abs(v - r) > 300 else "")
                                             for ch, v, r in zip(chans, got, rest))
                print(line)
                sys.stdout.flush()
    finally:
        if chans:
            pr.link.soc_reg(ADC1 + ADC_CR2, 0)
            pr.link.soc_reg(ADC_CCR, saved[1])
            pr.link.soc_reg(RCC_APB2ENR, saved[0])
    print("done; every pin is back as an input")
    return 0


# ADC1 (RM0090 13): channels 0-15 are PA0-PA7, PB0, PB1, PC0-PC5. A pin reaches the converter only in analog mode (in
# input mode every channel reads near 0), so each conversion puts its pin in analog mode and back: that only takes the
# pin's digital input buffer away for a moment. A pin that isn't a plain input (an output, an alternate function) or
# that the firmware is using (--skip) isn't touched and shows as -
ADC1, ADC_CCR, RCC_APB2ENR = 0x40012000, 0x40012304, 0x40023844
ADC_SR, ADC_CR2, ADC_SMPR1, ADC_SMPR2, ADC_SQR1, ADC_SQR3, ADC_DR = 0x00, 0x08, 0x0C, 0x10, 0x2C, 0x34, 0x4C
ADC_PINS = ["PA%d" % i for i in range(8)] + ["PB0", "PB1"] + ["PC%d" % i for i in range(6)]


def adc_setup(link):
    """ADC1 on, clocked at PCLK2 / 4, every channel at the longest sample time; returns what to restore."""
    saved = (link.soc_reg(RCC_APB2ENR), link.soc_reg(ADC_CCR))
    link.soc_reg(RCC_APB2ENR, saved[0] | (1 << 8))
    link.soc_reg(ADC_CCR, (saved[1] & ~(3 << 16)) | (1 << 16))
    link.soc_reg(ADC1 + ADC_SMPR1, 0x07FFFFFF)
    link.soc_reg(ADC1 + ADC_SMPR2, 0x3FFFFFFF)
    link.soc_reg(ADC1 + ADC_SQR1, 0)			# one conversion
    link.soc_reg(ADC1 + ADC_CR2, 1)			# ADON
    time.sleep(0.01)
    adc_convert(link, 17)				# a first conversion to throw away: it reads low (measured)
    return saved


def adc_convert(link, ch):
    link.soc_reg(ADC1 + ADC_SQR3, ch)
    link.soc_reg(ADC1 + ADC_CR2, 1 | (1 << 30))	# SWSTART
    for _ in range(50):
        if link.soc_reg(ADC1 + ADC_SR) & 2:		# EOC
            return link.soc_reg(ADC1 + ADC_DR) & 0xFFF
    return -1


def adc_read(link, ch, usable):
    """One conversion of channel ch with its pin in analog mode for the moment, or None when the pin isn't usable."""
    if not usable[ch]:
        return None
    port, n = parse_pin(ADC_PINS[ch])
    b = base(port)
    moder = link.soc_reg(b + MODER)
    link.soc_reg(b + MODER, moder | (3 << 2 * n))		# analog
    try:
        return adc_convert(link, ch)
    finally:
        link.soc_reg(b + MODER, moder)


def cmd_adc(pr, args):
    link = pr.link
    skip = set(args.skip or ())
    usable = []
    for name in ADC_PINS:
        port, n = parse_pin(name)
        mode = (link.soc_reg(base(port) + MODER) >> 2 * n) & 3
        usable.append(mode == 0 and (port, n) not in skip)
    saved = adc_setup(link)
    lo, hi = [4095] * 16, [0] * 16
    print("channel:  " + " ".join("%5s" % n for n in ADC_PINS))
    print("(values 0-4095 of 3.3 V; turn the knob now; Ctrl-C stops)")
    try:
        while True:
            v = [adc_read(link, ch, usable) for ch in range(16)]
            for ch in range(16):
                if v[ch] is not None:
                    lo[ch], hi[ch] = min(lo[ch], v[ch]), max(hi[ch], v[ch])
            print("          " + " ".join("%5s" % ("-" if x is None else x) for x in v))
            time.sleep(args.interval)
    except KeyboardInterrupt:
        print()
    finally:
        link.soc_reg(ADC1 + ADC_CR2, 0)
        link.soc_reg(ADC_CCR, saved[1])
        link.soc_reg(RCC_APB2ENR, saved[0])
    print("range seen (a channel that moved a lot is the knob):")
    for ch in range(16):
        if not usable[ch]:
            print("  %-4s ch%-2d  not read (in use or not an input)" % (ADC_PINS[ch], ch))
            continue
        print("  %-4s ch%-2d  %4d .. %4d  (%+5d, %.2f .. %.2f V)%s"
              % (ADC_PINS[ch], ch, lo[ch], hi[ch], hi[ch] - lo[ch], lo[ch] * 3.3 / 4095, hi[ch] * 3.3 / 4095,
                 "   <--" if hi[ch] - lo[ch] > 400 else ""))
    return 0


def eligible(pr, args):
    skip = {parse_pin(s) for s in SKIP} | set(args.skip or ())
    only = set(args.only or ())
    out = []
    for p in pr.ports:
        for n, (m, pu, i, o) in enumerate(pr.state(p)):
            if (p, n) in skip or (only and (p, n) not in only):
                continue
            if m != "in":
                print("leave %-5s (%s mode)" % (pin_name(p, n), m))
                continue
            out.append((p, n, pu, i))
    return out


def hold(pr, port, n, pull, seconds):
    """Hold a pull on one pin for some seconds; the old pull goes back even on Ctrl-C."""
    old = pr.set_pull(port, n, PULLS.index(pull))
    try:
        time.sleep(seconds)
        level = pr.reg(port, IDR) >> n & 1
    finally:
        pr.set_pull(port, n, old)
    return level


def cmd_pull(pr, args):
    p, n = args.pin
    m, pu, i, o = pr.state(p)[n]
    if m != "in":
        print("%s is in %s mode: left alone (only input pins are pulled)" % (pin_name(p, n), m))
        return 1
    print("%s: pull %s for %.1f s (was %s, input %d)" % (pin_name(p, n), args.direction, args.seconds, pu, i))
    level = hold(pr, p, n, args.direction, args.seconds)
    print("%s: read %d with the pull; pull %s restored" % (pin_name(p, n), level, pu))
    return 0


def cmd_scan(pr, args):
    pins = eligible(pr, args)
    print("%d input pins; each is pulled up, then down, for %.1f s. Watch the radio (backlight, LEDs, screen, "
          "speaker); Ctrl-C stops and restores the pin in hand." % (len(pins), args.seconds))
    if not args.yes:
        input("Antenna or dummy load on? Press Enter to start ")
    for p, n, pu, i in pins:
        for pull in ("up", "down"):
            sys.stdout.write("%-5s pull %-4s (was %s, input %d) ... " % (pin_name(p, n), pull, pu, i))
            sys.stdout.flush()
            level = hold(pr, p, n, pull, args.seconds)
            follows = (level == 1) == (pull == "up")
            print("reads %d%s" % (level, "" if follows else "  (held by something else)"))
    print("done; every pull is back as found")
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", help="the debug link's serial port (default: found by USB id)")
    ap.add_argument("--ports", help="GPIO ports to use, e.g. ABCDE (default: every port present)")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("snapshot")
    w = sub.add_parser("watch")
    w.add_argument("--interval", type=float, default=0.05, help="seconds between reads (default 0.05)")
    k = sub.add_parser("keys")
    k.add_argument("names", nargs="*", help="the keys to ask for, in order (default: a handheld's usual keys)")
    k.add_argument("--interval", type=float, default=0.02, help="seconds between reads (default 0.02)")
    pl = sub.add_parser("pull")
    pl.add_argument("pin", type=parse_pin)
    pl.add_argument("direction", choices=("up", "down"))
    pl.add_argument("--seconds", type=float, default=3.0)
    st = sub.add_parser("strobe")
    st.add_argument("--seconds", type=float, default=0.15, help="how long each pin is held low (default 0.15)")
    st.add_argument("--skip", type=parse_pin, nargs="+", help="more pins to leave alone")
    st.add_argument("--yes", "-y", action="store_true", help="don't wait for Enter before starting")
    dr = sub.add_parser("drive")
    dr.add_argument("--seconds", type=float, default=0.5, help="how long each level is held (default 0.5)")
    dr.add_argument("--skip", type=parse_pin, nargs="+", help="more pins to leave alone (a board's known lines)")
    dr.add_argument("--yes", "-y", action="store_true", help="don't ask before starting")
    dr.add_argument("--adc", type=parse_pin, nargs="+",
                    help="analog pins to read while each pin is driven (a jump marks the pin that powers them)")
    ad = sub.add_parser("adc")
    ad.add_argument("--interval", type=float, default=0.5, help="seconds between rounds (default 0.5)")
    ad.add_argument("--skip", type=parse_pin, nargs="+", help="pins the firmware is using (a keypad strobe)")
    sc = sub.add_parser("scan")
    sc.add_argument("--seconds", type=float, default=1.5, help="how long each pull is held (default 1.5)")
    sc.add_argument("--skip", type=parse_pin, nargs="+", help="more pins to leave alone")
    sc.add_argument("--only", type=parse_pin, nargs="+", help="scan only these pins")
    sc.add_argument("--yes", "-y", action="store_true", help="don't ask before starting")
    args = ap.parse_args(argv)

    link = rfoundry_debug.DebugLink(args.port)
    ports = list(args.ports.upper()) if args.ports else present_ports(link)
    pr = Probe(link, ports)
    return {"snapshot": cmd_snapshot, "watch": cmd_watch, "keys": cmd_keys, "pull": cmd_pull,
            "scan": cmd_scan, "strobe": cmd_strobe,
            "drive": cmd_drive, "adc": cmd_adc}[args.cmd](pr, args)


if __name__ == "__main__":
    sys.exit(main())
