# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The feature list the flasher's chooser is built from (site/rfoundrysite/repo.py): what each switch needs.

    python3 site/tests/features_test.py
"""
import glob
import os
import re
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

	def test_no_switch_follows_a_language_pack(self):
		# The page turns a pack on alone (LANG_<CODE>, with LANG_DEFAULT_<CODE>) and the build service sets every other
		# switch, so one that only defaults to the pack stays off: CJK_GLYPHS did, and Chinese drew as boxes (#936)
		packs = {f["name"] for f in repo.features() if re.fullmatch(r"LANG_[A-Z]{2,3}", f["name"])}
		names = {f["name"] for f in repo.features()}
		defaults = [(f["name"], f["default"]) for f in repo.features()]
		for pat in ("boards/*/config.mk", "platform/*/config.mk", "config/variants/*.mk", "config/features.mk"):
			for mk in glob.glob(os.path.join(repo.ROOT, pat)):
				with open(mk) as fh:
					defaults += re.findall(r"^\s*CONFIG_(\w+)\s*[?:+]?=(.*)$", fh.read(), re.M)
		with open(os.path.join(repo.ROOT, "core", "config.h")) as fh:
			defaults += [d for d in re.findall(r"^\s*#\s*define\s+CONFIG_(\w+)\s+(.*)$", fh.read(), re.M) if d[0] in names]
		# the packs' own checks and LANG_DEFAULT_<CODE>'s guard read a pack by design
		defaults = [(n, d) for n, d in defaults if n not in packs and not n.startswith("LANG_DEFAULT_")]
		for name, default in defaults:
			used = packs & set(re.findall(r"CONFIG_(\w+)", default))
			self.assertFalse(used, "%s defaults from %s" % (name, sorted(used)))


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
		for n in ("P25", "P25_TRUNK", "NXDN", "YSF", "DPMR"):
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
