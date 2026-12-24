#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Host tests for tools/ble_bridge.py: write size, pacing, link waits and a TCP round trip, with a fake link."""
import asyncio
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "tools"))
import ble_bridge  # noqa: E402

failures = 0


def check(cond, msg):
    global failures
    if not cond:
        failures += 1
        print("FAIL:", msg)


class FakeLink:
    def __init__(self, bridge, echo=False):
        self.bridge = bridge
        self.connected = True
        self.writes = []
        self.echo = echo
        self.fail_next = False

    async def write(self, data):
        if self.fail_next:
            self.fail_next = False
            raise OSError("link dropped")
        self.writes.append(bytes(data))
        if self.echo:
            self.bridge.from_radio(data)


class Clock:
    """Records the bridge's sleeps instead of waiting."""

    def __init__(self):
        self.sleeps = []

    async def sleep(self, s):
        self.sleeps.append(s)


async def pacing():
    clock = Clock()
    b = ble_bridge.Bridge(gap_s=0.04, sleep=clock.sleep)
    b.link = FakeLink(b)
    data = bytes(range(256)) * 2
    await b.to_radio(data)
    check(all(len(w) <= ble_bridge.WRITE_MAX for w in b.link.writes), "a write longer than 96 bytes")
    check(b"".join(b.link.writes) == data, "the writes don't add up to the data")
    check(len(b.link.writes) == 6, "512 bytes should be 6 writes, got %d" % len(b.link.writes))
    check(clock.sleeps == [0.04] * 6, "a gap after every write: %r" % clock.sleeps)


async def link_wait():
    clock = Clock()
    b = ble_bridge.Bridge(wait_s=1.0, sleep=clock.sleep)
    await b.to_radio(b"x" * 100)  # no link: waits, then drops both writes
    check(b.dropped == 100, "dropped %d bytes, expected 100" % b.dropped)
    check(abs(sum(clock.sleeps) - 2.0) < 0.05, "waited %.1f s for the link, expected 1 s per write" % sum(clock.sleeps))

    b = ble_bridge.Bridge(sleep=Clock().sleep)
    b.link = FakeLink(b)
    b.link.fail_next = True
    await b.to_radio(b"a" * 96 + b"b" * 10)
    check(b.dropped == 96 and b.link.writes == [b"b" * 10], "a failed write drops its part only")


async def round_trip():
    b = ble_bridge.Bridge(gap_s=0)
    b.link = FakeLink(b, echo=True)
    server = await asyncio.start_server(b.serve_client, "127.0.0.1", 0)
    port = server.sockets[0].getsockname()[1]
    r, w = await asyncio.open_connection("127.0.0.1", port)
    msg = bytes(range(200))
    w.write(msg)
    await w.drain()
    got = await asyncio.wait_for(r.readexactly(len(msg)), 2)
    check(got == msg, "the echo came back different")

    r2, w2 = await asyncio.open_connection("127.0.0.1", port)  # a second client replaces the first
    w2.write(b"hello")
    await w2.drain()
    check(await asyncio.wait_for(r2.readexactly(5), 2) == b"hello", "the second client gets the replies")
    check(await asyncio.wait_for(r.read(10), 2) == b"", "the first client is closed")
    w2.close()
    server.close()
    await server.wait_closed()


async def main():
    await pacing()
    await link_wait()
    await round_trip()


asyncio.run(main())
check(ble_bridge.chunks(b"") == [], "no data, no writes")
print("bleBridgeTest: %s" % ("FAILED" if failures else "all passed"))
sys.exit(1 if failures else 0)
