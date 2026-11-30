#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Builds the RadioFoundry web site from the repository (docs/dev/website.md).

    python3 site/build.py                         build/site/
    python3 site/build.py --out DIR --strict      fail on any warning (CI)
    python3 site/build.py --firmware build/dist   include release images for the web flasher
    python3 site/build.py --docs-release DIR      the Stable release's docs/ (from its tag) at /docs/, main's user
                                                  manual at /nightly/docs/
    python3 site/build.py --serve                 build, serve on http://localhost:8000 (WebUSB needs localhost or
                                                  https) and rebuild when a source changes

Needs markdown-it-py (site/requirements.txt). Without it installed:
    uv run --no-project --with-requirements site/requirements.txt python3 site/build.py
"""
import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from rfoundrysite import repo  # noqa: E402

DEFAULT_REPO = "https://github.com/radiofoundry/radiofoundry"


def serve_build(args):
	"""--serve's build command, the same options without --serve, and the directories outside the repository it
	reads: their changes rebuild too."""
	command = [sys.executable, os.path.abspath(__file__), "--repo-url", args.repo_url, "--beta", args.beta]
	command += ["--ref", args.ref] if args.ref else []
	command += ["--firmware", args.firmware] if args.firmware else []
	command += ["--nightly", args.nightly, "--nightly-date", args.nightly_date] if args.nightly else []
	command += ["--docs-release", args.docs_release] if args.docs_release else []
	command += ["--strict"] if args.strict else []
	watch = [args.firmware] if args.firmware else []
	watch += [os.path.join(args.docs_release, "docs")] if args.docs_release else []	# the only part it reads
	return command, watch


def parser():
	ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
	ap.add_argument("--out", default=repo.path("build", "site"))
	ap.add_argument("--repo-url", default=os.environ.get("RFOUNDRY_REPO_URL", DEFAULT_REPO),
			help="the repository's web address, for links to files outside docs/")
	ap.add_argument("--ref", default=None, help="branch or tag those links point at (default: main)")
	ap.add_argument("--firmware", help="a directory of release images and manifests (tools/release.py --out)")
	ap.add_argument("--beta", default="", help="a pre-release newer than those images, offered as an opt-in version link")
	ap.add_argument("--nightly", default="", help="the full commit hash of the nightly tag, offered as the Nightly channel")
	ap.add_argument("--nightly-date", default="", help="that commit's date (ISO 8601)")
	ap.add_argument("--docs-release", default="", help="a directory holding docs/ of the Stable release (its tag): "
			"its user manual goes at /docs/, main's at /nightly/docs/")
	ap.add_argument("--strict", action="store_true", help="exit 1 when the build warns")
	ap.add_argument("--serve", action="store_true", help="serve the result on localhost and rebuild when a source changes")
	ap.add_argument("--host", default="localhost", help="address for --serve (default: localhost)")
	ap.add_argument("--port", type=int, default=8000)
	return ap


def main(argv=None):
	args = parser().parse_args(argv)
	try:
		import markdown_it, resvg_py  # noqa: F401
	except ImportError:
		print("site/build.py: markdown-it-py or resvg_py is missing. pip install -r site/requirements.txt, or run:\n"
		      "  uv run --no-project --with-requirements site/requirements.txt python3 site/build.py", file=sys.stderr)
		return 2
	if args.serve:
		from rfoundrysite import devserver
		command, watch = serve_build(args)
		return devserver.serve(command, args.out, args.host, args.port, watch)
	from rfoundrysite.build import Site
	from rfoundrysite.channels import parse_nightly
	try:
		site = Site(args.out, args.repo_url, args.ref or "main", firmware=args.firmware, beta=args.beta,
			    nightly=parse_nightly(args.nightly, args.nightly_date), docs_release=args.docs_release or None)
		warnings = site.build()
	except repo.SourceError as e:
		print("site/build.py: %s" % e, file=sys.stderr)
		return 1
	print("site: %s (%d warning%s)" % (args.out, len(warnings), "" if len(warnings) == 1 else "s"))
	if warnings and args.strict:
		return 1
	return 0


if __name__ == "__main__":
	sys.exit(main())
