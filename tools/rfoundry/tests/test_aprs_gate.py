# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""tools/aprs_gate.py: where the KISS TCP port listens, and what a client or a server must not end."""
import contextlib
import io
import os
import signal
import socket
import struct
import subprocess
import sys
import time
import unittest
from unittest import mock

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
import aprs_gate  # noqa: E402


class KissHost(unittest.TestCase):
    def listen(self, *argv):
        a = aprs_gate.arg_parser().parse_args(["--kiss-tcp", "8001", *argv])
        lst = aprs_gate.kiss_listener(a.kiss_host or "127.0.0.1", 0)   # any free port
        self.addCleanup(lst.close)
        return lst

    def test_this_computer_only_by_default(self):
        self.assertEqual(self.listen().getsockname()[0], "127.0.0.1")

    def test_address_given(self):
        lst = self.listen("--kiss-host", "0.0.0.0")
        self.assertEqual(lst.getsockname()[0], "0.0.0.0")
        socket.create_connection(("127.0.0.1", lst.getsockname()[1]), timeout=5).close()

    def test_not_an_address(self):
        # An unset variable in a script gives "", which bind() takes for every network
        for bad in ("", " ", "0", "<broadcast>", "example"):
            err = io.StringIO()
            with self.subTest(bad), contextlib.redirect_stderr(err), self.assertRaises(SystemExit):
                aprs_gate.arg_parser().parse_args(["--kiss-tcp", "8001", "--kiss-host", bad])
            self.assertIn("--kiss-host", err.getvalue())

    def refused(self, *argv):
        err = io.StringIO()
        with contextlib.redirect_stderr(err), mock.patch.object(aprs_gate, "Radio", side_effect=AssertionError), \
                self.assertRaises(SystemExit):
            aprs_gate.main(["--port", "udp:127.0.0.1", "--no-is", *argv])
        return err.getvalue()

    def test_host_needs_the_port(self):
        self.assertIn("--kiss-tcp", self.refused("--kiss-host", "0.0.0.0"))

    def test_address_of_another_computer(self):
        with self.assertRaises(SystemExit) as e:    # TEST-NET-1: never ours
            aprs_gate.main(["--port", "udp:127.0.0.1", "--no-is", "--kiss-tcp", "8001", "--kiss-host", "192.0.2.1"])
        self.assertIn("192.0.2.1", str(e.exception))


class Decoder(unittest.TestCase):
    def test_long_frame_dropped(self):
        dec = aprs_gate.KissDecoder()
        longest = b"x" * (aprs_gate.KISS_FRAME_MAX - 1)
        self.assertEqual(dec.feed(aprs_gate.kiss_encode(0, longest)), [(0, longest)])
        self.assertEqual(dec.feed(aprs_gate.kiss_encode(0, longest + b"x")), [])
        self.assertEqual(dec.feed(b"\xc0" + b"x" * 70000), [])
        self.assertLessEqual(len(dec.buf), aprs_gate.KISS_FRAME_MAX)
        self.assertEqual(dec.feed(aprs_gate.kiss_encode(0, b"next")), [(0, b"next")])


@unittest.skipIf(os.name == "nt", "stops the gate with a POSIX signal")
class Running(unittest.TestCase):
    """The gate as a program, with a radio on UDP."""

    def start(self, *argv):
        self.radio = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.addCleanup(self.radio.close)
        self.radio.bind(("127.0.0.1", 0))
        self.radio.settimeout(10)
        self.gate = subprocess.Popen([sys.executable, aprs_gate.__file__, "--port",
                                      "udp:127.0.0.1:%d" % self.radio.getsockname()[1], *argv],
                                     stderr=subprocess.PIPE, text=True)
        self.addCleanup(self.stop)
        self.gate_addr = self.radio.recvfrom(2048)[1]     # its first keepalive

    def stop(self):
        self.gate.kill()
        self.gate.communicate()

    def start_kiss(self):
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            self.port = s.getsockname()[1]
        self.start("--no-is", "--kiss-tcp", str(self.port))

    def client(self):
        c = socket.create_connection(("127.0.0.1", self.port), timeout=10)
        self.addCleanup(c.close)
        return c

    def from_client(self, c, payload):
        """What the radio gets for a client's frame, the keepalives left out."""
        c.sendall(aprs_gate.kiss_encode(0, payload))
        end = time.monotonic() + 10
        while time.monotonic() < end:
            data = self.radio.recv(65535)
            if data != b"\xc0\xc0":
                return data
        self.fail("only keepalives")

    def test_client_resets_as_a_packet_arrives(self):
        self.start_kiss()
        c = self.client()
        self.from_client(c, b"hello")
        # Both wait for the gate's next look: the radio's packet first, then the reset
        self.gate.send_signal(signal.SIGSTOP)
        self.radio.sendto(aprs_gate.kiss_encode(0, b"heard"), self.gate_addr)
        c.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
        c.close()
        time.sleep(0.2)
        self.gate.send_signal(signal.SIGCONT)
        self.assertEqual(self.from_client(self.client(), b"again"), aprs_gate.kiss_encode(0, b"again"))

    def test_long_frame_from_a_client(self):
        self.start_kiss()
        c = self.client()
        c.sendall(aprs_gate.kiss_encode(0, b"x" * 70000))
        self.assertEqual(self.from_client(c, b"next"), aprs_gate.kiss_encode(0, b"next"))


class Server(unittest.TestCase):
    def test_reconnect_after_a_failed_send(self):
        lst = socket.create_server(("127.0.0.1", 0))
        self.addCleanup(lst.close)
        sel = aprs_gate.selectors.DefaultSelector()
        self.addCleanup(sel.close)
        ais = aprs_gate.AprsIs("127.0.0.1:%d" % lst.getsockname()[1], "NOCALL", -1, "", sel)
        self.addCleanup(ais.close)
        for _ in range(3):
            ais.next_try = 0
            self.assertTrue(ais.connect())
            self.assertEqual([k.data for k in sel.get_map().values()], ["is"])
            ais.sock.shutdown(socket.SHUT_WR)
            ais.send(b"line")
            self.assertIsNone(ais.sock)
            self.assertEqual(len(sel.get_map()), 0)

    def test_login_fails(self):
        s = mock.Mock()
        s.sendall.side_effect = ConnectionResetError
        sel = aprs_gate.selectors.DefaultSelector()
        self.addCleanup(sel.close)
        ais = aprs_gate.AprsIs("127.0.0.1", "NOCALL", -1, "", sel)
        with mock.patch.object(aprs_gate.socket, "create_connection", return_value=s):
            self.assertFalse(ais.connect())
        s.close.assert_called_once()
        self.assertIsNone(ais.sock)


if __name__ == "__main__":
    unittest.main()
