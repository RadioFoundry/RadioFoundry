#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""FOTA signatures (docs/spec/fota.md, Signatures): RSA-2048, exponent 65537, PKCS#1 v1.5 over the SHA-256 of a 64-byte
manifest that names the image the radio must end up with.

  fota_sign.py keygen KEY.pem                      a new private key (keep it off any shared machine)
  fota_sign.py pubkey KEY.pem [SPARE.pem] -o F.c   the radio's key list for a build (make FOTA_KEYS=F.c)
  fota_sign.py sign --key KEY.pem IMAGE.bin        IMAGE.bin.rfsig: the manifest and its signature (320 bytes)

fota_push.py sends the .rfsig beside its image (--sig), or signs on the fly (--key). No package needed: keys are PEM
(PKCS#8 or PKCS#1), read here; keygen uses the `cryptography` package, else the openssl command."""
import argparse
import base64
import hashlib
import os
import re
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "rfoundry"))
from rfoundry import stamp  # noqa: E402

ALG_RSA2048 = 1
MAN_VERSION = 1
MAN_DOWNGRADE = 0x01
NO_STAMP = 0xFFFFFFFF
MANIFEST = struct.Struct("<BBBBIII16s32s")
RSA_BYTES = 256
SLOTS = 2  # FOTA_KEY_SLOTS
APP_HDR_OFFSET = 0x400
APP_HDR = struct.Struct("<IHHIIIHH16s")
APP_MAGIC = 0x48414652  # "RFAH"
APP_UNSIGNED = 0x0002  # flags: the app takes unsigned updates (core/fota/fota_format.h)
KEYS_C = os.path.join(HERE, "..", "..", "core", "fota", "fota_keys.c")
# The DigestInfo of SHA-256 (RFC 8017 9.2 note 1)
DIGEST_INFO = bytes.fromhex("3031300d060960864801650304020105000420")


class SignError(Exception):
    pass


def signed_hash(image, off):
    """SHA-256 of the image with the stamp's model bytes (16..31 of the record) as zeros"""
    if off == NO_STAMP:
        return hashlib.sha256(image).digest()
    return hashlib.sha256(image[:off + 16] + bytes(16) + image[off + 32:]).digest()


def manifest(image, slot=0, downgrade=False):
    """The 64-byte manifest of an application image (core/fota/fota_format.h fota_manifest_t)"""
    if len(image) < APP_HDR_OFFSET + APP_HDR.size:
        raise SignError("no app header: pass the application image built with CONFIG_FOTA")
    f = APP_HDR.unpack_from(image, APP_HDR_OFFSET)
    if f[0] != APP_MAGIC or f[4] - f[3] != len(image):
        raise SignError("no app header at 0x400, or its length isn't the image's")
    off = stamp.find(image)
    off = NO_STAMP if off is None else off
    return MANIFEST.pack(MAN_VERSION, ALG_RSA2048, slot, MAN_DOWNGRADE if downgrade else 0, f[5], len(image), off,
                         f[8], signed_hash(image, off))


def der(b, at=0):
    """(tag, value, next offset) of the DER element at b[at]"""
    tag, ln = b[at], b[at + 1]
    at += 2
    if ln & 0x80:
        k = ln & 0x7F
        ln = int.from_bytes(b[at:at + k], "big")
        at += k
    return tag, b[at:at + ln], at + ln


def der_seq(b):
    """The elements of a DER SEQUENCE's value"""
    out, at = [], 0
    while at < len(b):
        tag, v, at = der(b, at)
        out.append((tag, v))
    return out


def load_key(path):
    """(n, d) of an unencrypted PEM RSA private key: PKCS#8 ("PRIVATE KEY") or PKCS#1 ("RSA PRIVATE KEY")"""
    text = open(path).read()
    if "ENCRYPTED" in text:
        raise SignError(f"{path}: an encrypted key; give the unencrypted PEM")
    body = "".join(ln for ln in text.splitlines() if ln and not ln.startswith("-----"))
    try:
        _, top, _ = der(base64.b64decode(body))
        items = der_seq(top)
        if items[1][0] == 0x30:     # PKCS#8: version, algorithm, the PKCS#1 key in an OCTET STRING
            _, top, _ = der(items[2][1])
            items = der_seq(top)
        n, e, d = (int.from_bytes(items[k][1], "big") for k in (1, 2, 3))
    except (IndexError, ValueError) as ex:
        raise SignError(f"{path}: not a PEM RSA private key ({ex})")
    if n.bit_length() != 2048 or e != 65537:
        raise SignError(f"{path}: not an RSA-2048 key with exponent 65537")
    return n, d


def sign_bytes(msg, n, d):
    """PKCS#1 v1.5 signature of SHA-256(msg)"""
    t = DIGEST_INFO + hashlib.sha256(msg).digest()
    em = b"\x00\x01" + b"\xff" * (RSA_BYTES - 3 - len(t)) + b"\x00" + t
    return pow(int.from_bytes(em, "big"), d, n).to_bytes(RSA_BYTES, "big")


def verify_bytes(msg, sig, n):
    t = DIGEST_INFO + hashlib.sha256(msg).digest()
    em = b"\x00\x01" + b"\xff" * (RSA_BYTES - 3 - len(t)) + b"\x00" + t
    return pow(int.from_bytes(sig, "big"), 65537, n).to_bytes(RSA_BYTES, "big") == em


def sign_image(image, key, slot=0, downgrade=False):
    """The .rfsig of an image: manifest then signature"""
    n, d = load_key(key)
    m = manifest(image, slot, downgrade)
    return m + sign_bytes(m, n, d)


def keys_c(keys):
    """fota_keys.c with the given public moduli in slots 0, 1 (missing ones empty)"""
    rows = []
    for n in keys + [None] * (2 - len(keys)):
        if n is None:
            rows.append("\t{ FOTA_ALG_NONE, { 0 } },")
            continue
        b = n.to_bytes(RSA_BYTES, "big")
        lines = ["\t\t" + ", ".join(f"0x{v:02x}" for v in b[i:i + 12]) + "," for i in range(0, RSA_BYTES, 12)]
        rows.append("\t{ FOTA_ALG_RSA2048, {\n" + "\n".join(lines) + "\n\t} },")
    return ("// SPDX-License-Identifier: MIT\n// Copyright (c) 2026 The RadioFoundry Authors\n"
            "// FOTA keys written by tools/fota/fota_sign.py pubkey (fota_keys.h)\n#include \"fota/fota_keys.h\"\n\n"
            "const fota_key_t fota_keys[FOTA_KEY_SLOTS] = {\n" + "\n".join(rows) + "\n};\n")


def read_keys(path=KEYS_C):
    """The public moduli in a key list (keys_c's file), by slot, None for an empty one"""
    out = []
    for alg, body in re.findall(r"\{\s*FOTA_ALG_(\w+),\s*\{(.*?)\}\s*\}", open(path).read(), re.S):
        b = bytes(int(v, 16) for v in re.findall(r"0x([0-9a-fA-F]{2})\b", body))
        if alg != "NONE" and len(b) != RSA_BYTES:
            raise SignError(f"{path}: slot {len(out)} holds {len(b)} bytes, not an RSA-2048 modulus")
        out.append(None if alg == "NONE" else int.from_bytes(b, "big"))
    if len(out) != SLOTS:
        raise SignError(f"{path}: {len(out)} key slots, not {SLOTS}")
    return out


def app_header(app):
    """The app header's fields (APP_HDR), or None without one"""
    if len(app) < APP_HDR_OFFSET + APP_HDR.size:
        return None
    f = APP_HDR.unpack_from(app, APP_HDR_OFFSET)
    return f if f[0] == APP_MAGIC else None


def build_seq(app):
    """The image's build (its commit's time), None without an app header"""
    f = app_header(app)
    return f and f[5]


def check_release(app, keys):
    """Raises SignError for an application no release may be: one that takes unsigned updates, or that holds another
    key list than keys (read_keys). An image without an app header takes no updates and passes"""
    f = app_header(app)
    if f is None:
        return
    if f[7] & APP_UNSIGNED:
        raise SignError("the image takes unsigned updates (CONFIG_FOTA_UNSIGNED=y): a development build")
    for k, n in enumerate(keys):
        if n is not None and bytes([ALG_RSA2048]) + n.to_bytes(RSA_BYTES, "big") not in app:
            raise SignError(f"the image doesn't hold core/fota/fota_keys.c's key {k}: built with another list (FOTA_KEYS=)")


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("keygen")
    p.add_argument("out")
    p = sub.add_parser("pubkey")
    p.add_argument("keys", nargs="+", help="slot 0, then the spare (slot 1)")
    p.add_argument("-o", "--out", required=True)
    p = sub.add_parser("sign")
    p.add_argument("--key", required=True)
    p.add_argument("--slot", type=int, default=0, choices=range(SLOTS))
    p.add_argument("--downgrade", action="store_true", help="the image may replace a newer build")
    p.add_argument("image")
    p.add_argument("-o", "--out", help="default IMAGE.rfsig")
    args = ap.parse_args(argv)
    try:
        if args.cmd == "keygen":
            try:
                from cryptography.hazmat.primitives import serialization
                from cryptography.hazmat.primitives.asymmetric import rsa
                key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
                pem = key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
                                        serialization.NoEncryption())
            except ImportError:
                pem = subprocess.run(["openssl", "genpkey", "-algorithm", "RSA", "-pkeyopt", "rsa_keygen_bits:2048"],
                                     check=True, capture_output=True).stdout
            fd = os.open(args.out, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
            with os.fdopen(fd, "wb") as f:
                f.write(pem)
        elif args.cmd == "pubkey":
            if len(args.keys) > 2:
                raise SignError("two slots: the release key and the spare")
            open(args.out, "w").write(keys_c([load_key(k)[0] for k in args.keys]))
        else:
            img = open(args.image, "rb").read()
            open(args.out or args.image + ".rfsig", "wb").write(sign_image(img, args.key, args.slot,
                                                                            args.downgrade))
    except (SignError, OSError, ValueError, subprocess.CalledProcessError) as e:
        print(f"fota_sign: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
