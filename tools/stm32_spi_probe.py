#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Find an STM32F4 board's SPI NOR flash from the host: bit-bang JEDEC Read ID (0x9F) over the debug link's SoC register
access (docs/spec/debuglink.md 3.24) on each candidate bus and chip select, on a radio running a RadioFoundry image that
leaves those pins alone.

  stm32_spi_probe.py                       every bus in BUSES with every free pin as chip select
  stm32_spi_probe.py --bus PB3,PB4,PB5     one bus: SCK,MISO,MOSI
  stm32_spi_probe.py --cs PE2 PE6          only these chip selects

0x9F only reads: the flash answers its JEDEC ID (manufacturer, memory type, capacity) and changes nothing. A pin that
isn't the flash's select sees a few microseconds low, and a device that isn't the flash sees a read of an unknown
register at most. The bus pins go to outputs (SCK, MOSI) and an input with a pull-up (MISO) only for the transfer, and
every pin is put back as it was found (mode, pull, output level).

Chip select candidates are the free pins (both internal pulls win: nothing else drives them, stm32_gpio_probe.py) unless
--cs names them. --held adds the pins something outside the MCU holds high (a select usually has a pull-up): driving
one low briefly could fight another chip's output, so they are opt-in."""
import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rfoundry_debug  # noqa: E402
import stm32_gpio_probe as g  # noqa: E402

# SCK, MISO, MOSI: the STM32F405's SPI1-SPI3 pin choices (datasheet alternate functions), bit-banged as plain GPIO
BUSES = [
    ("SPI1/3", "PB3", "PB4", "PB5"),
    ("SPI1", "PA5", "PB4", "PA7"),
    ("SPI1", "PA5", "PB4", "PB5"),
    ("SPI1", "PB3", "PB4", "PA7"),
    ("SPI2", "PB13", "PB14", "PB15"),
    ("SPI2", "PB10", "PC2", "PC3"),
    ("SPI2", "PB13", "PC2", "PC3"),
    ("SPI3", "PC10", "PC11", "PC12"),
]


class Pins:
    """Saves the registers of every port it touches and puts them back."""

    def __init__(self, link):
        self.link, self.saved = link, {}

    def save(self, port):
        if port not in self.saved:
            b = g.base(port)
            self.saved[port] = tuple(self.link.soc_reg(b + o) for o in (g.MODER, g.PUPDR, g.ODR))

    def restore(self):
        for port, (moder, pupdr, odr) in self.saved.items():
            b = g.base(port)
            self.link.soc_reg(b + g.ODR, odr)
            self.link.soc_reg(b + g.PUPDR, pupdr)
            self.link.soc_reg(b + g.MODER, moder)
        self.saved = {}

    def mode(self, pin, m, pull=0):
        port, n = pin
        self.save(port)
        b = g.base(port)
        self.link.soc_reg(b + g.PUPDR, (self.link.soc_reg(b + g.PUPDR) & ~(3 << 2 * n)) | (pull << 2 * n))
        self.link.soc_reg(b + g.MODER, (self.link.soc_reg(b + g.MODER) & ~(3 << 2 * n)) | (m << 2 * n))

    def write(self, pin, level):
        port, n = pin
        self.link.soc_reg(g.base(port) + g.BSRR, 1 << (n if level else n + 16))

    def read(self, pin):
        port, n = pin
        return self.link.soc_reg(g.base(port) + g.IDR) >> n & 1


def read_id(pins, sck, miso, mosi, cs):
    """JEDEC Read ID in SPI mode 0 (data out while SCK is low, sampled on the rising edge): three bytes."""
    pins.write(cs, True)
    pins.write(sck, False)
    pins.mode(cs, 1)
    pins.mode(sck, 1)
    pins.mode(mosi, 1)
    pins.mode(miso, 0, 1)		# input, pull-up: a bus nobody drives reads FF
    pins.write(cs, False)
    out = []
    try:
        for byte_out in (0x9F, 0, 0, 0):
            v = 0
            for bit in range(7, -1, -1):
                pins.write(mosi, bool(byte_out >> bit & 1))
                pins.write(sck, True)
                v = (v << 1) | pins.read(miso)
                pins.write(sck, False)
            out.append(v)
    finally:
        pins.write(cs, True)
    return out[1:]


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", help="the debug link's serial port (default: found by USB id)")
    ap.add_argument("--bus", help="SCK,MISO,MOSI, e.g. PB3,PB4,PB5 (default: every bus in BUSES)")
    ap.add_argument("--cs", type=g.parse_pin, nargs="+", help="chip select candidates (default: the free pins)")
    ap.add_argument("--held", action="store_true", help="also try pins held high from outside the MCU")
    ap.add_argument("--skip", type=g.parse_pin, nargs="+", help="pins to leave alone (a board's known lines)")
    args = ap.parse_args(argv)

    link = rfoundry_debug.DebugLink(args.port)
    pr = g.Probe(link, [p for p in "ABCDE"])
    skip = {g.parse_pin(s) for s in g.SKIP} | set(args.skip or ())
    buses = [("given",) + tuple(args.bus.upper().split(","))] if args.bus else BUSES
    found = []
    for name, *bus in buses:
        bus_pins = [g.parse_pin(p) for p in bus]
        if any(p in skip for p in bus_pins):
            print("%-6s %s: a pin is in --skip, not tried" % (name, ",".join(bus)))
            continue
        if args.cs:
            cands = [c for c in args.cs if c not in bus_pins]
        else:
            cands = []
            for port in pr.ports:
                for n, (m, pu, i, o) in enumerate(pr.state(port)):
                    pin = (port, n)
                    if m != "in" or pin in skip or pin in bus_pins:
                        continue
                    if g.free_pin(pr, port, n) or (args.held and i == 1):
                        cands.append(pin)
        print("%-6s SCK %s MISO %s MOSI %s: %d chip selects" % (name, bus[0], bus[1], bus[2], len(cands)))
        for cs in cands:
            pins = Pins(link)
            try:
                jedec = read_id(pins, *bus_pins, cs)
            finally:
                pins.restore()
            if jedec not in ([0xFF] * 3, [0x00] * 3):
                print("  CS %-5s -> %s" % (g.pin_name(*cs), " ".join("%02X" % b for b in jedec)))
                found.append((name, bus, g.pin_name(*cs), jedec))
    print("\nanswers (EF 40 18 is a Winbond W25Q128JV):" if found else "\nno chip select got an answer")
    for name, bus, cs, jedec in found:
        print("  SCK %s MISO %s MOSI %s CS %s: %s" % (bus[0], bus[1], bus[2], cs, " ".join("%02X" % b for b in jedec)))
    return 0 if found else 1


if __name__ == "__main__":
    sys.exit(main())
