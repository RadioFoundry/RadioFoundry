# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""tools/aprs_gate.py: where the KISS TCP port listens."""
import os
import socket
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
import aprs_gate  # noqa: E402


class KissHost(unittest.TestCase):
    def listen(self, *argv):
        a = aprs_gate.arg_parser().parse_args(["--kiss-tcp", "8001", *argv])
        lst = aprs_gate.kiss_listener(a.kiss_host, 0)   # any free port
        self.addCleanup(lst.close)
        return lst

    def test_this_computer_only_by_default(self):
        self.assertEqual(self.listen().getsockname()[0], "127.0.0.1")

    def test_address_given(self):
        lst = self.listen("--kiss-host", "0.0.0.0")
        self.assertEqual(lst.getsockname()[0], "0.0.0.0")
        socket.create_connection(("127.0.0.1", lst.getsockname()[1]), timeout=5).close()


if __name__ == "__main__":
    unittest.main()
