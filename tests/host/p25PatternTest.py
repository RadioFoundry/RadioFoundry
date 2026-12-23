# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Check the bench tool's packed air symbols against TIA-102.CAAA-F and ITU-T O.153."""
import hashlib
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

TOOL = Path(__file__).resolve().parents[2] / "tools/bench/p25tool.py"


class Patterns(unittest.TestCase):
    def generate(self, name, *opts):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "pattern.dibits"
            subprocess.run([sys.executable, TOOL, "pattern", out, name, *opts], check=True, stdout=subprocess.PIPE)
            return out.read_bytes()

    def test_voice(self):
        # Hashes of the complete modulation tables (1.4.3.7 a, b, d), packed in transmission order.
        for name, digest in (
            ("1011", "91064a76b59ecaf7c301a73c34b6f90c451e487551c51c16134f62720284a497"),
            ("silence", "a3fa41189e60a26d1f1d6c0461aa30e4717f87f63612780c15e399ef31507160"),
            ("busy", "e4d54d92c396bff9ef745e7edf677c68784f4d0c74f10398968293dae57a6864"),
        ):
            with self.subTest(name=name):
                pair = self.generate(name)
                self.assertEqual(hashlib.sha256(pair).hexdigest(), digest)
                self.assertEqual(self.generate(name, "--repeats", "3"), pair * 3)

    def test_v52(self):
        data = self.generate("v52")
        self.assertEqual(len(data), 511)
        bits = "".join(f"{b:08b}" for b in data)
        self.assertEqual(bits, bits[:511] * 8)
        self.assertTrue(bits.startswith("1" * 9))
        self.assertEqual(bits[:511].count("1"), 256)
        self.assertTrue(all(int(bits[i]) == int(bits[i-5]) ^ int(bits[i-9]) for i in range(9, len(bits))))
        self.assertEqual(self.generate("o153", "--repeats", "2"), data * 2)

    def test_transmitter(self):
        # 1.4.4.4 through 1.4.4.6, including the first symbols after a generator block boundary.
        for name, cycle in (("symbol-rate", "5f"), ("low-deviation", "a0"), ("fidelity", "5c19ef")):
            with self.subTest(name=name):
                self.assertEqual(self.generate(name, "--repeats", "300"), bytes.fromhex(cycle) * 300)
        self.assertEqual(self.generate("fidelity", "--unpacked"), bytes([1, 1, 3, 0, 0, 1, 2, 1, 3, 2, 3, 3]))

    def test_invalid(self):
        for reps in ("0", "-1", "999999999999999999999"):
            with self.subTest(reps=reps), tempfile.TemporaryDirectory() as tmp:
                out = Path(tmp) / "bad.dibits"
                r = subprocess.run([sys.executable, TOOL, "pattern", out, "1011", "--repeats", reps], capture_output=True)
                self.assertNotEqual(r.returncode, 0)
                self.assertFalse(out.exists())


if __name__ == "__main__":
    unittest.main()
