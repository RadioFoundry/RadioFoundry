# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""rfoundry/release.py's answers when GitHub has no such release (issue #2436): a repository that has published none
yet says so and names the ways to install now, instead of "not found ... may also be private"; a tag that isn't there
names the newest one that is. No network: release._get is replaced."""
import os
import sys
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from rfoundry import release  # noqa: E402


def fake_get(answers):
    """release._get stand-in: answers maps a URL to bytes, or to None for GitHub's 404"""
    def get(url, accept="application/octet-stream"):
        if url not in answers:
            raise AssertionError("unexpected request %s" % url)
        if answers[url] is None:
            raise release.NotFound("not found: %s (no such release or file; the repository may also be private)" % url)
        return answers[url]
    return get


API = "https://api.github.com/repos/radiofoundry/radiofoundry/releases"


class NoReleaseYet(unittest.TestCase):
    def test_latest_with_no_releases_says_none_are_published_and_how_to_install(self):
        with mock.patch.object(release, "_get", fake_get({API + "/latest": None, API + "?per_page=1": b"[]"})):
            with self.assertRaises(release.ReleaseError) as e:
                release.release_info("latest")
        text = str(e.exception)
        self.assertIn("has not published a release yet", text)
        self.assertIn("https://radiofoundry.org/flash/", text)	# the web flasher
        self.assertIn("--board", text)				# a local build
        self.assertNotIn("private", text)

    def test_a_tag_with_no_releases_says_the_same(self):
        with mock.patch.object(release, "_get", fake_get({API + "/tags/v26.11": None, API + "?per_page=1": b"[]"})):
            with self.assertRaises(release.ReleaseError) as e:
                release.release_info("v26.11")
        self.assertIn("has not published a release yet", str(e.exception))

    def test_a_missing_tag_names_the_newest_release(self):
        newest = b'[{"tag_name": "v27.1"}]'
        with mock.patch.object(release, "_get", fake_get({API + "/tags/v26.11": None, API + "?per_page=1": newest})):
            with self.assertRaises(release.ReleaseError) as e:
                release.release_info("v26.11")
        text = str(e.exception)
        self.assertIn("v26.11", text)
        self.assertIn("v27.1", text)

    def test_a_published_release_is_returned_as_before(self):
        with mock.patch.object(release, "_get", fake_get({API + "/latest": b'{"tag_name": "v27.1", "assets": []}'})):
            self.assertEqual(release.release_info("latest")["tag_name"], "v27.1")

    def test_other_download_errors_pass_through(self):
        def broken(url, accept="application/octet-stream"):
            raise release.ReleaseError("download of %s failed: timed out" % url)
        with mock.patch.object(release, "_get", broken):
            with self.assertRaises(release.ReleaseError) as e:
                release.release_info("latest")
        self.assertIn("timed out", str(e.exception))


if __name__ == "__main__":
    unittest.main()
