#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Fetch the pinned, optional external Codec 2 dependency for M17 voice.

Codec 2 is LGPL-2.1 and is deliberately NOT stored in this MIT repository or
fetched automatically by normal firmware builds. Run this script explicitly
when building/testing an M17 voice pack, and follow docs/spec/rt4d-multimode-profiles.md
for LGPL notice/source-offer/relinking compliance if you distribute a build.

Default destination: build/deps/codec2 (ignored by git).
"""
from __future__ import annotations

import argparse
import hashlib
import shutil
import sys
import tarfile
import tempfile
import urllib.request
from pathlib import Path

TAG = "1.3.0"
URL = f"https://github.com/drowe67/codec2/archive/refs/tags/{TAG}.tar.gz"
SHA256 = "dce41072b0ae047c2037bdbeb5237e9ca7a7ac2738723a20f8f872f052123ff5"  # tag 1.3.0 tarball
DEFAULT_DEST = Path(__file__).resolve().parents[2] / "build" / "deps" / "codec2"


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def safe_extract(tar_path: Path, dest: Path) -> None:
    dest.mkdir(parents=True, exist_ok=True)
    with tarfile.open(tar_path, "r:gz") as tf:
        members = tf.getmembers()
        if not members:
            raise SystemExit("fetch_codec2: empty archive")
        roots = {m.name.split("/", 1)[0] for m in members}
        if len(roots) != 1:
            raise SystemExit("fetch_codec2: unexpected archive layout")
        root = next(iter(roots))
        for m in members:
            parts = Path(m.name).parts
            if m.name.startswith("/") or ".." in parts:
                raise SystemExit(f"fetch_codec2: unsafe archive member {m.name!r}")
            if not m.isfile() and not m.isdir():
                continue
            rel = Path(*parts[1:]) if len(parts) > 1 else Path()
            out = dest / rel
            if m.isdir():
                out.mkdir(parents=True, exist_ok=True)
            else:
                out.parent.mkdir(parents=True, exist_ok=True)
                src = tf.extractfile(m)
                if src is None:
                    raise SystemExit(f"fetch_codec2: cannot extract {m.name!r}")
                with out.open("wb") as f:
                    shutil.copyfileobj(src, f)
        if root and (dest / "COPYING").is_file():
            print(f"fetch_codec2: license: {dest / 'COPYING'} (LGPL-2.1)")
        else:
            print("fetch_codec2: warning: COPYING not found in extracted archive", file=sys.stderr)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--dest", type=Path, default=DEFAULT_DEST, help="extraction directory (default: build/deps/codec2)")
    ap.add_argument("--force", action="store_true", help="replace an existing destination")
    ap.add_argument("--archive", type=Path, help="use an already downloaded tarball (still SHA-256 checked)")
    args = ap.parse_args()

    if args.dest.exists() and any(args.dest.iterdir()):
        if not args.force:
            print(f"fetch_codec2: destination exists: {args.dest} (use --force to replace)", file=sys.stderr)
            return 1
        shutil.rmtree(args.dest)

    with tempfile.TemporaryDirectory(prefix="codec2-") as td:
        tar_path = args.archive if args.archive else Path(td) / f"codec2-{TAG}.tar.gz"
        if not args.archive:
            print(f"fetch_codec2: downloading Codec 2 {TAG} from {URL}")
            try:
                with urllib.request.urlopen(URL, timeout=60) as resp:
                    tar_path.write_bytes(resp.read())
            except Exception as e:
                print(f"fetch_codec2: download failed: {e}", file=sys.stderr)
                return 1
        digest = sha256_file(tar_path)
        if digest != SHA256:
            print(f"fetch_codec2: SHA-256 mismatch: got {digest}, expected {SHA256}", file=sys.stderr)
            return 1
        safe_extract(tar_path, args.dest)

    print(f"fetch_codec2: OK: {args.dest}")
    print(f"fetch_codec2: export CODEC2_DIR={args.dest}")
    print("fetch_codec2: Codec 2 is LGPL-2.1; keep notices and comply with LGPL when distributing binaries.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
