#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""A radio's Bluetooth Low Energy serial link as a local TCP port (docs/spec/bluetooth.md 6, debuglink.md 8.2).

    ble_bridge.py ADDRESS [--port 7390] [--listen 127.0.0.1] [--gap-ms 40]

Every host tool then reaches the radio's host link with a socket URL, as over the cable:
    rfoundry_debug.py --port socket://127.0.0.1:7390 --timeout 3 version

The module's serial service takes writes on FFE3 and sends on FFE2 notifications. Writes go acknowledged, at most
96 bytes each, with --gap-ms between them: the module acknowledges a write before it has passed it on, so
back-to-back writes are lost. One TCP client at a time (a new one replaces the old); the Bluetooth link reconnects
by itself when it drops. Needs the bleak package (pip install bleak). On Linux pair the module first (bluetoothctl).

--listen 0.0.0.0 serves other hosts on the network: anyone who reaches the port has the radio's host link.
"""
import argparse
import asyncio
import sys
import time

SERVICE_WRITE = "0000ffe3-0000-1000-8000-00805f9b34fb"
SERVICE_NOTIFY = "0000ffe2-0000-1000-8000-00805f9b34fb"
WRITE_MAX = 96  # a longer write is passed on only in part (bluetooth.md 6, Low Energy limits)
GAP_S = 0.040  # the module passes a write on this long after it acknowledged it; less loses writes


def log(*a):
    print(time.strftime("%H:%M:%S"), *a, flush=True)


def chunks(data, size=WRITE_MAX):
    """The writes one TCP read becomes: in order, none longer than size."""
    return [data[i:i + size] for i in range(0, len(data), size)]


class Bridge:
    """Moves bytes between one TCP client and the Bluetooth link. link is anything with an async write(bytes)
    (acknowledged) and a connected flag; the bleak side is in BleLink."""

    def __init__(self, gap_s=GAP_S, wait_s=10.0, sleep=asyncio.sleep):
        self.link = None
        self.writer = None
        self.gap_s = gap_s
        self.wait_s = wait_s
        self.sleep = sleep
        self.lock = asyncio.Lock()
        self.dropped = 0

    def from_radio(self, data):
        w = self.writer
        if w is not None and not w.is_closing():
            w.write(bytes(data))

    async def to_radio(self, data):
        """Send data as paced writes. Waits up to wait_s for the link, then drops what it can't send."""
        for part in chunks(data):
            for _ in range(round(self.wait_s / 0.1)):
                if self.link is not None and self.link.connected:
                    break
                await self.sleep(0.1)
            if self.link is None or not self.link.connected:
                self.dropped += len(part)
                continue
            try:
                async with self.lock:
                    await self.link.write(part)
                    await self.sleep(self.gap_s)
            except Exception as e:  # the link dropped mid-write: the host link's framing drops the cut request
                self.dropped += len(part)
                log("write failed:", e)

    async def serve_client(self, reader, writer):
        if self.writer is not None and not self.writer.is_closing():
            self.writer.close()
        self.writer = writer
        log("client", writer.get_extra_info("peername"))
        try:
            while True:
                data = await reader.read(4096)
                if not data:
                    break
                await self.to_radio(data)
        finally:
            if self.writer is writer:
                self.writer = None
            writer.close()


class BleLink:
    def __init__(self, client):
        self.client = client

    @property
    def connected(self):
        return self.client.is_connected

    async def write(self, data):
        await self.client.write_gatt_char(SERVICE_WRITE, data, response=True)


async def keep_link(bridge, address):
    from bleak import BleakClient
    while True:
        try:
            client = BleakClient(address, timeout=20)
            await client.connect()
            await client.start_notify(SERVICE_NOTIFY, lambda _h, d: bridge.from_radio(d))
            bridge.link = BleLink(client)
            log("link up, MTU", client.mtu_size)
            while client.is_connected:
                await asyncio.sleep(1)
            log("link down")
        except Exception as e:
            log("connect failed:", e)
        bridge.link = None
        await asyncio.sleep(2)


async def run(a):
    bridge = Bridge(gap_s=a.gap_ms / 1000.0)
    asyncio.create_task(keep_link(bridge, a.address))
    server = await asyncio.start_server(bridge.serve_client, a.listen, a.port)
    log("serving socket://%s:%d" % (a.listen, a.port))
    async with server:
        await server.serve_forever()


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("address", help="the module's Bluetooth address (the radio's Bluetooth menu, or a scan)")
    p.add_argument("--port", type=int, default=7390)
    p.add_argument("--listen", default="127.0.0.1", help="address to serve on (default this host only)")
    p.add_argument("--gap-ms", type=float, default=GAP_S * 1000, help="pause after each write (default 40)")
    a = p.parse_args()
    try:
        import bleak  # noqa: F401
    except ImportError:
        sys.exit("ble_bridge: needs the bleak package (pip install bleak)")
    try:
        asyncio.run(run(a))
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
