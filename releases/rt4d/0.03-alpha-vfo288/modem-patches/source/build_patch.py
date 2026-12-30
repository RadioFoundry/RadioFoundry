#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build a patched HF6853 (BK7252) baseband image for the Radtel RT-4D.

The vendor app image is a user-supplied dependency and is NOT in this tree.
Build the patch for the HF6853/DMR version your radio is running:

  V1.2.0.24 (package DMR Upgrade Tool 251010):
    FM100B_V1.2.0.24_20251010.bin
    python3 boards/rt4d/hf6853/build_patch.py /path/to/FM100B_V1.2.0.24_20251010.bin

  V1.2.0.32 (package DMR Upgrade Tool 260204; pairs with AT32 V3.25):
    FM100B_V1.2.0.32_20260130.bin
    python3 boards/rt4d/hf6853/build_patch.py /path/to/FM100B_V1.2.0.32_20260130.bin

The input hash selects the version profile. Output is written as
build/rt4d/hf6853/hf6853_patch_<version>.bin, a 1,527,808-byte flashable
application image for the stock OEM DMR Upgrade Tool. Never flash a patch
built for one HF6853 version onto a radio running another version.

Hooks are four 4-byte branch patches at the RX state-machine entry, TX
modulator loop, stock B5 dispatcher and audio capture staging loop. The
RX/TX/feeder/audio-capture/P25 Phase 2 H-CPM TX caves are assembled from the
same sources for each profile; only the hook offsets, helper addresses, RAM
globals and B5 stock-start argument differ per version.

Both profiles pin a SHA-256 digest of the assembled cave blobs (rx, tx,
feeder, audio, p2tx in that order). `python3 build_patch.py --check` assembles
and verifies the caves and their size limits without the vendor image.

The vendor image is de-interleaved (32 code + 2 CRC-16/CMS bytes per 34-byte
block), patched, then re-interleaved. No vendor bytes are shipped here.
"""
from __future__ import annotations

import argparse
import hashlib
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[2]
sys.path.insert(0, str(HERE))
from hf6853_deinterleave import detect_file_base, deinterleave  # noqa: E402
from hf6853_reinterleave import reinterleave  # noqa: E402

APP_BYTES = 0x175000
FOOTER_BYTES = 102
CROSS = os.environ.get("CROSS_COMPILE", "arm-none-eabi-")
VMA_BIAS = 0xFFFC

# Profile values are derived from the stock image disassembly. Compact offsets
# are file offsets within the de-interleaved application; ld/as labels use
# runtime addresses (compact + 0x10000) and the link VMA is compact + 0xFFFC,
# matching the ARM BL/branch arithmetic of the OEM image.
PROFILES = {
    "1.2.0.24": {
        "package": "Radtel RT-4D DMR Upgrade Tool 251010",
        "filename": "FM100B_V1.2.0.24_20251010.bin",
        "input_sha256": "e4b679d39c972d07123dad62b6a50830f06bb73f91a4cdafa11ee958ed5cddb4",
        "compact_sha256": "fcb6a3589033bfe4651dc7bf7099a521924620a906737b03a60df24975f8cf62",
        "output_sha256": "956c612c04cd6363ddc3474efab1ec8cab5ee2de105ef61a9ff5916db26ad65a",
        "caves_sha256": "9e6d2d2510e16cd97eb54cd06abb16430e03ea7b1027c08ee11de5f01ed8025d",
        "out_name": "hf6853_patch_1.2.0.24.bin",
        "rx_app": 0xC8A50, "tx_app": 0xCB600, "fd_app": 0xCB800,
        "audio_app": 0xCBB00, "p2_app": 0xCBC80,
        "rx_limit": 0x68E, "tx_limit": 0x200, "fd_limit": 0x300, "audio_limit": 0x300,
        "p2_limit": 0x800,
        "rx_hook": (0x42FB0, bytes.fromhex("f030d8e1"), "RX state machine"),
        "tx_hook": (0x4071C, bytes.fromhex("0010a0e3"), "TX modulator"),
        "b5_hook": (0x24054, bytes.fromhex("18169fe5"), "B5 dispatcher"),
        "audio_hook": (0x2E4B4, bytes.fromhex("060054e1"), "Audio capture staging loop"),
        "defs": {
            "malloc": 0x9F424, "submit_direct": 0x4CB9C, "free_buffer": 0x9F494,
            "stock_b5_resume": 0x34054, "dispatcher_done": 0x33660,
            "HF_RING_BASE": 0x00419858, "HF_RING_WR": 0x0041A93A,
            "HF_CAL_STATE": 0x0041C06B, "HF_B5_START_ARG": 0x1302,
        },
    },
    "1.2.0.32": {
        "package": "Radtel RT-4D DMR Upgrade Tool 260204",
        "filename": "FM100B_V1.2.0.32_20260130.bin",
        "input_sha256": "f8f84eaf8779fad28914204d75732bb48390aec57679a91f61129420d75d7c01",
        "compact_sha256": "d751fe2899febd5b45c151816836307bb46bb623cc512f0f5f7612ce16827e90",
        "output_sha256": "0501bca9746a06aacbdde3fc9c4204466614328d6f69e45b60c117a4a15d6e17",
        "caves_sha256": "010fbe3e67290d22a5fdac3fd01c82ceca0a136478a4e8dd4f43459eb921c7e8",
        "out_name": "hf6853_patch_1.2.0.32.bin",
        "rx_app": 0xC8AC0, "tx_app": 0xCB620, "fd_app": 0xCB820,
        "audio_app": 0xCBB00, "p2_app": 0xCBC80,
        "rx_limit": 0x684, "tx_limit": 0x200, "fd_limit": 0x300, "audio_limit": 0x300,
        "p2_limit": 0x800,
        "rx_hook": (0x4358C, bytes.fromhex("f030d8e1"), "RX state machine"),
        "tx_hook": (0x40CF8, bytes.fromhex("0010a0e3"), "TX modulator"),
        "b5_hook": (0x243B0, bytes.fromhex("dc159fe5"), "B5 dispatcher"),
        "audio_hook": (0x2E9A8, bytes.fromhex("060054e1"), "Audio capture staging loop"),
        "defs": {
            "malloc": 0xA09FC, "submit_direct": 0x4D234, "free_buffer": 0xA0A6C,
            "stock_b5_resume": 0x343B0, "dispatcher_done": 0x339BC,
            "HF_RING_BASE": 0x00418EE8, "HF_RING_WR": 0x00419FCA,
            "HF_CAL_STATE": 0x0041B6FB, "HF_B5_START_ARG": 0x1302,
        },
    },
}


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def asm_link(src: Path, work: Path, name: str, vma: int, defs: dict[str, int]) -> bytes:
    obj = work / f"{name}.o"
    elf = work / f"{name}.elf"
    binf = work / f"{name}.bin"
    run = lambda cmd: subprocess.run(cmd, check=True)
    run([CROSS + "as", "-march=armv5te", str(src), "-o", str(obj)])
    ld = [CROSS + "ld", f"-Ttext={hex(vma)}"]
    for key, value in defs.items():
        ld += ["--defsym", f"{key}={hex(value)}"]
    run(ld + ["-o", str(elf), str(obj)])
    run([CROSS + "objcopy", "-O", "binary", "--only-section=.text", str(elf), str(binf)])
    return binf.read_bytes()


def arm_bl(off: int, target_nominal: int) -> bytes:
    disp = (target_nominal - (off + VMA_BIAS + 8)) >> 2
    return struct.pack("<I", 0xEB000000 | (disp & 0xFFFFFF))


def arm_b(off: int, target_nominal: int) -> bytes:
    disp = (target_nominal - (off + VMA_BIAS + 8)) >> 2
    return struct.pack("<I", 0xEA000000 | (disp & 0xFFFFFF))


def find_profile(raw: bytes) -> tuple[str, dict] | None:
    if len(raw) != APP_BYTES:
        return None
    digest = sha256(raw)
    for version, profile in PROFILES.items():
        if digest == profile["input_sha256"]:
            return version, profile
    return None


def assemble_profile(version: str, profile: dict, work: Path) -> dict[str, bytes]:
    rx_app, tx_app, fd_app = profile["rx_app"], profile["tx_app"], profile["fd_app"]
    audio_app, p2_app = profile["audio_app"], profile["p2_app"]
    defs = profile["defs"]
    tx_defs = dict(defs, P2_CAVE=p2_app + VMA_BIAS)
    return {
        "rx": asm_link(HERE / "rx_stream.s", work, "rx", rx_app + VMA_BIAS, defs),
        "tx": asm_link(HERE / "tx_cave.s", work, "tx", tx_app + VMA_BIAS, tx_defs),
        "feeder": asm_link(HERE / "feeder_cave.s", work, "feeder", fd_app + VMA_BIAS, defs),
        "audio": asm_link(HERE / "audio_capture.s", work, "audio", audio_app + VMA_BIAS, defs),
        "p2": asm_link(HERE / "p2_tx_cave.s", work, "p2tx", p2_app + VMA_BIAS, defs),
    }


def caves_digest(blobs: dict[str, bytes]) -> str:
    h = hashlib.sha256()
    for tag in ("rx", "tx", "feeder", "audio", "p2"):
        h.update(blobs[tag])
    return h.hexdigest()


def check_caves() -> int:
    for version, profile in PROFILES.items():
        with tempfile.TemporaryDirectory(prefix="rt4d_hf6853_") as td:
            blobs = assemble_profile(version, profile, Path(td))
            limits = {"rx": profile["rx_limit"], "tx": profile["tx_limit"],
                      "feeder": profile["fd_limit"], "audio": profile["audio_limit"],
                      "p2": profile["p2_limit"]}
            for tag in ("rx", "tx", "feeder", "audio", "p2"):
                if len(blobs[tag]) > limits[tag]:
                    print(f"error: V{version} {tag} cave is {len(blobs[tag])} bytes, limit {limits[tag]}",
                          file=sys.stderr)
                    return 1
            digest = caves_digest(blobs)
            if digest != profile.get("caves_sha256"):
                print(f"error: V{version} cave digest {digest} != pinned {profile.get('caves_sha256')}",
                      file=sys.stderr)
                return 1
            print(f"V{version}: rx {len(blobs['rx'])}/{limits['rx']} B, tx {len(blobs['tx'])}/{limits['tx']} B, "
                  f"feeder {len(blobs['feeder'])}/{limits['feeder']} B, audio {len(blobs['audio'])}/{limits['audio']} B, "
                  f"p2tx {len(blobs['p2'])}/{limits['p2']} B, caves sha256 {digest}")
    return 0


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("firmware", nargs="?", type=Path,
                    help="Radtel FM100B_V1.2.0.24_20251010.bin or FM100B_V1.2.0.32_20260130.bin")
    ap.add_argument("--out-dir", type=Path, default=HERE.parent / "images",
                    help="output directory (default: build/rt4d/hf6853)")
    ap.add_argument("--check", action="store_true",
                    help="assemble and verify caves, size limits and cave hashes without firmware")
    args = ap.parse_args(argv)

    if args.check:
        return check_caves()
    if args.firmware is None:
        ap.error("give the vendor firmware path, or --check")
    raw = args.firmware.read_bytes()
    found = find_profile(raw)
    digest = sha256(raw)
    if found is None:
        print(f"error: {args.firmware} is not a supported RT-4D baseband image", file=sys.stderr)
        print(f"  observed: {len(raw)} bytes, sha256 {digest}", file=sys.stderr)
        print("Supported user-supplied inputs:", file=sys.stderr)
        for version, p in PROFILES.items():
            print(f"  V{version}: {p['filename']} ({APP_BYTES} bytes, sha256 {p['input_sha256']})", file=sys.stderr)
            print(f"    from {p['package']}; see boards/rt4d/hf6853/README.md", file=sys.stderr)
        return 1
    version, profile = found
    print(f"target           HF6853 V{version} ({profile['package']})")

    file_base = detect_file_base(raw)
    compact, meta = deinterleave(raw, file_base)
    compact_hash = sha256(compact)
    if compact_hash != profile["compact_sha256"]:
        print("error: de-interleaved image hash differs from profile", file=sys.stderr)
        print(f"  expected: {profile['compact_sha256']}", file=sys.stderr)
        print(f"  observed: {compact_hash}", file=sys.stderr)
        return 1
    if reinterleave(compact, FOOTER_BYTES)[0] != raw:
        print("error: de-interleave/re-interleave round-trip failed", file=sys.stderr)
        return 1
    print(f"stock compact    {len(compact)} bytes  sha256 {compact_hash}")

    rx_app, tx_app, fd_app = profile["rx_app"], profile["tx_app"], profile["fd_app"]
    audio_app = profile["audio_app"]
    p2_app = profile["p2_app"]
    rx_vma = rx_app + VMA_BIAS
    tx_vma = tx_app + VMA_BIAS
    fd_vma = fd_app + VMA_BIAS
    audio_vma = audio_app + VMA_BIAS
    p2_vma = p2_app + VMA_BIAS
    caves = (
        (rx_app, "RX", profile["rx_limit"]),
        (tx_app, "TX", profile["tx_limit"]),
        (fd_app, "FEEDER", profile["fd_limit"]),
        (audio_app, "AUDIO", profile["audio_limit"]),
        (p2_app, "P2TX", profile["p2_limit"]),
    )

    with tempfile.TemporaryDirectory(prefix="rt4d_hf6853_") as td:
        work = Path(td)
        defs = profile["defs"]
        raw_blobs = assemble_profile(version, profile, work)
        if caves_digest(raw_blobs) != profile.get("caves_sha256"):
            print(f"error: cave digest {caves_digest(raw_blobs)} != pinned {profile.get('caves_sha256')}",
                  file=sys.stderr)
            return 1
        for tag, limit in (("rx", profile["rx_limit"]), ("tx", profile["tx_limit"]),
                           ("feeder", profile["fd_limit"]), ("audio", profile["audio_limit"]),
                           ("p2", profile["p2_limit"])):
            if len(raw_blobs[tag]) > limit:
                print(f"error: {tag.upper()} cave is {len(raw_blobs[tag])} bytes, limit {limit}",
                      file=sys.stderr)
                return 1
        rx, tx, fd, audio, p2 = (raw_blobs["rx"], raw_blobs["tx"], raw_blobs["feeder"],
                                 raw_blobs["audio"], raw_blobs["p2"])
        blobs = {"RX": rx, "TX": tx, "FEEDER": fd, "AUDIO": audio, "P2TX": p2}
        for _, tag, limit in caves:
            if len(blobs[tag]) > limit:
                print(f"error: {tag} cave is {len(blobs[tag])} bytes, limit {limit}", file=sys.stderr)
                return 1

        app = bytearray(compact)
        hook_specs = (profile["rx_hook"], profile["tx_hook"], profile["b5_hook"],
                      profile["audio_hook"])
        for off, original, label in hook_specs:
            if app[off:off + 4] != original:
                print(f"error: unexpected {label} bytes at app 0x{off:x}", file=sys.stderr)
                return 1
        rx_off, _, _ = profile["rx_hook"]
        tx_off, _, _ = profile["tx_hook"]
        b5_off, _, _ = profile["b5_hook"]
        audio_off, _, _ = profile["audio_hook"]
        app[rx_off:rx_off + 4] = arm_bl(rx_off, rx_vma)
        app[tx_off:tx_off + 4] = arm_bl(tx_off, tx_vma)
        app[b5_off:b5_off + 4] = arm_b(b5_off, fd_vma)
        app[audio_off:audio_off + 4] = arm_bl(audio_off, audio_vma)
        for base, tag, _ in caves:
            blob = blobs[tag]
            if app[base:base + len(blob)] != b"\0" * len(blob):
                print(f"error: {tag} cave target 0x{base:x} is not empty", file=sys.stderr)
                return 1
            app[base:base + len(blob)] = blob

        flash, rmeta = reinterleave(bytes(app), FOOTER_BYTES)
        if len(flash) != APP_BYTES:
            print(f"error: output is {len(flash)} bytes, expected {APP_BYTES}", file=sys.stderr)
            return 1
        out_hash = sha256(flash)
        expected = profile.get("output_sha256")
        if expected and out_hash != expected:
            print("error: patched image hash differs from the tested build", file=sys.stderr)
            print(f"  expected: {expected}", file=sys.stderr)
            print(f"  observed: {out_hash}", file=sys.stderr)
            return 1
        if not expected:
            print(f"note             output sha256 {out_hash} is not pinned yet (vendor image not in-tree); "
                  "cave bytes are pinned by caves_sha256")
        args.out_dir.mkdir(parents=True, exist_ok=True)
        out = args.out_dir / profile["out_name"]
        out.write_bytes(flash)
        print(f"caves            RX {len(rx)} B @0x{rx_app:x}, TX {len(tx)} B @0x{tx_app:x}, feeder {len(fd)} B @0x{fd_app:x}, audio {len(audio)} B @0x{audio_app:x}, P2TX {len(p2)} B @0x{p2_app:x}")
        print(f"patch blocks     {rmeta['blocks']} (32 + 2 CRC-16/CMS), erased {rmeta['erased_blocks']}")
        print(f"output           {out} ({len(flash)} bytes)")
        print(f"output sha256    {out_hash}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main(sys.argv[1:]))
    except subprocess.CalledProcessError as exc:
        print(f"error: tool failed: {' '.join(exc.cmd)}", file=sys.stderr)
        raise SystemExit(exc.returncode or 1)
