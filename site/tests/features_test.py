# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The feature list the flasher's chooser is built from (site/rfoundrysite/repo.py): what each switch needs.

    python3 site/tests/features_test.py
"""
import os
import re
import subprocess
import sys
import unittest
from types import SimpleNamespace

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
from rfoundrysite import repo  # noqa: E402
from rfoundrysite.build import Site  # noqa: E402


class Dependencies(unittest.TestCase):
	def test_or_after_a_parenthesis_is_an_any(self):
		# "needs CONFIG_APRS_AFSK=y (with FM) or CONFIG_DMR=y (APRS over DMR)" is one of two, not both
		deps = repo.dependencies('$(error CONFIG_APRS=y needs CONFIG_APRS_AFSK=y (with FM) or CONFIG_DMR=y (APRS over DMR))')
		self.assertEqual(deps["APRS"], {"all": [], "any": ["APRS_AFSK", "DMR"]})

	def test_no_group_needs_itself_in_a_cycle(self):
		# the chooser draws a feature under the one it needs; a cycle left a whole branch out of the list (#723)
		feats = {f["name"]: f for f in repo.features()}
		for name, f in feats.items():
			seen, todo = set(), list(f["needs"]["all"])
			while todo:
				n = todo.pop()
				if n == name:
					self.fail("%s needs itself through %s" % (name, sorted(seen)))
				if n not in seen and n in feats:
					seen.add(n)
					todo += feats[n]["needs"]["all"]


class BoardNeeds(unittest.TestCase):
	def test_pairs(self):
		names = ("A", "B", "C")
		self.assertEqual(repo.board_needs("b", "A:B A:C", names), {"A": ["B", "C"]})
		self.assertEqual(repo.board_needs("b", "", names), {})
		for bad in ("A", "A:X", "X:B"):
			with self.assertRaises(repo.SourceError):
				repo.board_needs("b", bad, names)

	def test_the_build_holds_to_it(self):
		# the page's pairing and the build's own check agree: M17 voice selects 144 MHz, which needs the monitor
		def run(board, *args):
			return subprocess.run(["make", "-s", "BOARD=" + board, "print-config", *args], cwd=repo.ROOT,
					      capture_output=True, text=True)
		voice = ("CONFIG_M17=y", "CONFIG_M17_VOICE=y")
		self.assertIn("THERMAL=y", run("dm1701", *voice).stdout.split())
		self.assertIn("THERMAL=n", run("dm1701").stdout.split())
		for board, args in (("dm1701", voice), ("dm1701", ("STM32_SYSCLK_MHZ=144",)), ("mduv380", ("STM32_SYSCLK_MHZ=144",))):
			r = run(board, "CONFIG_THERMAL=n", *args)
			self.assertNotEqual(r.returncode, 0)
			self.assertIn("STM32_SYSCLK_MHZ=144 needs CONFIG_THERMAL=y", r.stderr)


class Reported(unittest.TestCase):
	def test_names_the_switches_a_radio_reports(self):
		# read from core/hostlink/build_info.c: empty, no radio with older firmware is recognized
		names = repo.reported_features()
		for n in ("FM", "DMR", "HOTSPOT_SPLIT", "SNMP", "HOSTLINK"):
			self.assertIn(n, names)
		self.assertNotIn("DMR_DATA_CORE", names)

	def test_names_every_switch_in_the_file(self):
		# the modes are outside features[], where a list of that block alone misses them: a radio without one of them
		# would look like it might have it
		names = repo.reported_features()
		for n in ("P25", "P25_TRUNK", "NXDN", "YSF"):
			self.assertIn(n, names)
		with open(repo.path("core", "hostlink", "build_info.c"), encoding="utf-8") as f:
			guards = set(re.findall(r"\bCONFIG_([A-Z0-9_]+)", f.read()))
		self.assertEqual(sorted(guards & set(repo.feature_names()) - set(names)), [])


class RadioBands(unittest.TestCase):
	def test_receive_only_bands_omit_unwritten_features(self):
		site = SimpleNamespace(t=lambda _lang, key: {
			"radio.bands_am": "Air band AM",
			"radio.bands_bcast": "Broadcast FM",
		}[key])

		self.assertEqual(
			Site.bands(site, "en", {
				"bands": "136-174 / 400-480 MHz",
				"unsupported": {},
				"not_written": {"AM_RX": "not wired yet"},
			}),
			"136-174 / 400-480 MHz · Broadcast FM",
		)


if __name__ == "__main__":
	unittest.main()
