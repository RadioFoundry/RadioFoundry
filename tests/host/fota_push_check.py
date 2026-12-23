#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""tools/fota/fota_push.py against the radio's transfer engine and BL2 (fotaXferSim, core/fota): a whole image and a
delta, on a clean link and on one that loses requests and replies, staged in the area and in an external flash, a push stopped halfway and run again (only the
missing chunks go), requests the radio gets damaged (answered with a bad-CRC error, sent again), and the refusals (another radio's image, a delta from an image the radio doesn't run). The images
carry a blank image stamp, which the tool fills with the radio's model. After each install the app region must hold
the new image, stamped. Signed pushes (the simulator holds the test key below in slot 0, fotaTestKeys.c): a full image
and a delta install; a bad signature, an empty key slot, an older build, and an image that isn't the signed one are
refused, and so is every request of signature_checks() that a radio's own checks must stop, whatever the tool would
have sent. Usage: fota_push_check.py ./fotaXferSim"""
import hashlib
import io
import os
import random
import select
import struct
import subprocess
import sys
import tempfile
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "tools"))
sys.path.insert(0, os.path.join(HERE, "..", "..", "tools", "fota"))
sys.path.insert(0, os.path.join(HERE, "..", "..", "tools", "rfoundry"))
import rfoundry_debug as dl  # noqa: E402
import fota_delta  # noqa: E402
import fota_push  # noqa: E402
import fota_sign  # noqa: E402
from rfoundry import stamp  # noqa: E402

SIM = sys.argv[1] if len(sys.argv) > 1 else "./fotaXferSim"
APP_ADDR = 0x0800E000
STAMP_AT = 0x600
MODEL = "TEST-1"  # the model fotaXferSim answers in VERSION
failures = 0
# A test-only RSA-2048 key (fota_sign.py keygen): its modulus is fotaTestKeys.c's slot 0, never in a firmware build
TEST_N = int(
    "f4a31cfc9fba0442a02ff5a15732af3999f4432aaa0941f7c34f6a4f622e6da158bf0ce4f419bf44068d0d67e7cca6ab"
    "269e3a022222c52e2edeffcd893996bff7ac712b71dcfab50d76c7d5714e6b34e2c9524ff59abbc27a337710e6902993"
    "677b519ac1287fb62fd2a96949732af9cc0bacd113028c6521173d41f8683f8466d105ec6c3ea885aa6652c6c96711b6"
    "c0324f46c73cdc1585cdfcb522cbf7b0e36ac2495ecee84146fed6421fae50a3bca4b77b21dead0950d367fdc4fad7d0"
    "8f53ea69323c3aa37f34d3a75ccb85f48f3e8c9163a2bb08ec53899fcf228152a47ad126a631a19da264999415e913d3"
    "2e326ab9c82a545819347675b98e9b95", 16)
TEST_D = int(
    "464124d387c4f8bdd64c893917899852540f63676b9d6cffa56c1de3ab1680a893bf23a33cbd21c215cc55cba60127af"
    "4f1ca4b5a82190eee3fd69d5b1b7b68b3aaa3975def20260df94fb6b589d316fb377c0a3bf799522463297da310fb8c7"
    "47655e0bb1b6a7b68c08885b2c34c531279339293e84580a1fa844ddb8641165e00852af2dbf74fe3030dd2b36ab1140"
    "dd22f7a21869da2d183ddd3105615ba0eb6df643baeece083e7c71c8fab5e6c19e4b846d47e48e6742e47fd9ba073dd5"
    "cb7f17d81dbb57080ce36ebf8fa4125869df9a43d87ae9497ebdda57aa8d27631096584bbe1b29a55f270948413d609a"
    "0c4e8a992f2b04335000d77518f5d4b", 16)


def check(cond, msg):
    global failures
    if not cond:
        failures += 1
        print("FAIL", msg)


class PipePort:
    def __init__(self, proc):
        self.proc = proc
        self.fd = proc.stdout.fileno()

    @property
    def in_waiting(self):
        return 0

    def write(self, b):
        self.proc.stdin.write(b)
        self.proc.stdin.flush()

    def read(self, n=1):
        r, _, _ = select.select([self.fd], [], [], 0.01)
        return os.read(self.fd, 65536) if r else b""

    def close(self):
        pass


KEEPS = fota_push.APP_UNSIGNED | fota_push.APP_BT_LINK  # the ways the simulated radio takes updates


def image(b, seq, board="testboard", flags=1 | KEEPS):
    """b with an app header (core/fota/fota_format.h) and a blank image stamp"""
    b = bytearray(b)
    b[STAMP_AT:STAMP_AT + stamp.SIZE] = stamp.MAGIC + bytes([stamp.VERSION]) + bytes(stamp.SIZE - len(stamp.MAGIC) - 1)
    hdr = struct.pack("<IHHIIIHH16s", fota_push.APP_MAGIC, 1, 48, APP_ADDR, APP_ADDR + len(b), seq, 1, flags, board.encode())
    b[fota_push.APP_HDR_OFFSET:fota_push.APP_HDR_OFFSET + len(hdr)] = hdr
    return bytes(b)


def next_build(r, old, seq, n):
    """A build that keeps most of old: a few edits, some code moved, grown to n"""
    b = bytearray(old)
    for _ in range(20):
        at = r.randrange(0x700, len(b) - 64)
        b[at:at + 16] = r.randbytes(16)
    b[0x8000:0x8000] = r.randbytes(700)
    b = b[:n] if len(b) >= n else b + r.randbytes(n - len(b))
    return image(b, seq)


class Sim:
    def __init__(self, tmp, old, drop=0, damage=0, ext=False, kept=False, only_signed=False):
        self.oldf = os.path.join(tmp, "old.bin")
        self.outf = os.path.join(tmp, "out.bin")
        open(self.oldf, "wb").write(old)
        args = [SIM, self.oldf, self.outf] + ([str(drop), str(damage)] if drop or damage else [])
        env = dict(os.environ, FOTA_SIM_EXT="1" if ext else "0", FOTA_SIM_KEPT="1" if kept else "0",
                   FOTA_SIM_SIGNED="1" if only_signed else "0")
        self.proc = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                     env=env)
        self.link = dl.DebugLink(timeout=0.2, s=PipePort(self.proc))
        self.fota = fota_push.Fota(self.link, window=3, timeout=0.2)

    def finish(self):
        self.proc.stdin.close()
        err = self.proc.stderr.read().decode()
        self.proc.wait(timeout=30)
        return open(self.outf, "rb").read(), err


def quiet(*a):
    pass


def signed(img, slot=0, downgrade=False):
    """img's .rfsig made with the test key"""
    m = bytearray(fota_sign.manifest(img, slot, downgrade))
    return bytes(m) + fota_sign.sign_bytes(bytes(m), TEST_N, TEST_D)


def run(name, old, new, delta, drop=0, model=None, said=None, damage=0, sig=None, ext=False, kept=False,
        only_signed=False):
    """old and new as built (blank stamps); the radio runs old stamped with its model, or with kept as built while its
    model comes from the board's model word. said: what the tool must say it sends"""
    lines = []
    with tempfile.TemporaryDirectory() as tmp:
        s = Sim(tmp, old if kept else stamp.patch(old, MODEL), drop, damage, ext, kept, only_signed)
        try:
            fota_push.push(s.fota, new, old if delta else None, out=lines.append, model=model, sig=sig)
            if said is not None:
                check(any(said in ln for ln in lines), f"{name}: expected '{said}' in {lines}")
        except fota_push.FotaError as e:
            check(False, f"{name}: {e}")
        app, err = s.finish()
        want = stamp.patch(new, model or MODEL)
        check(app[:len(new)] == want, f"{name}: the app region does not hold the new image ({err.strip()})")


def man_with(img, **over):
    """img's manifest with fields replaced (fota_format.h fota_manifest_t)"""
    names = ("version", "alg", "slot", "flags", "build_seq", "len", "stamp", "board", "sha")
    f = dict(zip(names, fota_sign.MANIFEST.unpack(fota_sign.manifest(img))))
    f.update(over)
    return fota_sign.MANIFEST.pack(*(f[k] for k in names))


def signature_checks(old, new):
    """What a radio must refuse by itself: requests made here, not by the tool, each under the test key's signature
    unless it says otherwise"""
    fp = fota_push
    running, new_s = stamp.patch(old, MODEL), stamp.patch(new, MODEL)

    def start(f, obj, man=b"", kind=fp.KIND_FULL):
        return f.request(struct.pack("<BBI", fp.OP_START, kind, len(obj)) + hashlib.sha256(obj).digest() + man)[0]

    def sign(f, sig):
        return f.request(bytes([fp.OP_SIGN]) + sig)[0]

    def key_sign(man):
        return fota_sign.sign_bytes(man, TEST_N, TEST_D)

    def fill(f, obj):
        todo, _ = f.missing(-(-len(obj) // 256))
        f.send_chunks(obj, 256, todo)

    def verify(f):
        st = fp.X_BUSY
        while st == fp.X_BUSY:
            st, _ = f.request(bytes([fp.OP_VERIFY]))
        return st

    with tempfile.TemporaryDirectory() as tmp:
        s = Sim(tmp, running, only_signed=True)
        f = s.fota
        check(not f.info()["unsigned"], "signed only: INFO says so")
        st = start(f, new_s)
        check(st == fp.X_REFUSED, f"signed only: an unsigned START {st}")
        good = man_with(new)
        for what, man, want in (
                ("another board", man_with(new, board=b"otherradio"), fp.X_IMAGE),
                ("another manifest version", man_with(new, version=2), fp.X_BAD_ARG),
                ("another length", man_with(new, len=len(new) - 256), fp.X_BAD_ARG),
                ("a stamp past the end", man_with(new, stamp=len(new) + 4096), fp.X_BAD_ARG),
                ("a stamp cut by the end", man_with(new, stamp=len(new) - 16), fp.X_BAD_ARG)):
            st = start(f, new_s, man)
            check(st == want, f"signed START, {what}: {st}")
        man = man_with(new, alg=2)
        check(start(f, new_s, man) == 0, "signed START, another algorithm")
        st = sign(f, key_sign(man))
        check(st == fp.X_SIG, f"SIGN, another algorithm: {st}")

        # Blocks the key can sign that aren't the one PKCS#1 v1.5 block of this manifest
        check(start(f, new_s, good) == 0, "signed START, blocks")
        t = fota_sign.DIGEST_INFO + hashlib.sha256(good).digest()
        pad = 256 - 3 - len(t)
        blocks = (
            ("short padding, the hash early", b"\0\1" + b"\xff" * 8 + b"\0" + t + bytes(pad - 8)),
            ("a hole in the padding", b"\0\1" + b"\xff" * (pad - 1) + b"\0\0" + t),
            ("block type 2", b"\0\2" + b"\xff" * pad + b"\0" + t),
            ("no DigestInfo", b"\0\1" + b"\xff" * (pad + 19) + b"\0" + t[19:]),
            ("the hash alone", bytes(256 - 32) + t[19:]),
            ("another hash's DigestInfo", b"\0\1" + b"\xff" * pad + b"\0" + t[:14] + b"\2" + t[15:]))
        for what, em in blocks:
            sig = pow(int.from_bytes(em, "big"), TEST_D, TEST_N).to_bytes(256, "big")
            st = sign(f, sig)
            check(st == fp.X_SIG, f"SIGN, {what}: {st}")

        # A good signature plus the modulus is the same number to the arithmetic: only the value below it is taken
        for seq in range(101, 1000):
            man = man_with(new, build_seq=seq)
            big = int.from_bytes(key_sign(man), "big") + TEST_N
            if big < 1 << 2048:
                break
        check(start(f, new_s, man) == 0, "signed START, past the modulus")
        st = sign(f, big.to_bytes(256, "big"))
        check(st == fp.X_SIG, f"SIGN, a signature past the modulus: {st}")

        # The bytes of a transfer don't make up for the signature: DATA and VERIFY wait for this START's
        check(start(f, new_s, good) == 0 and sign(f, key_sign(good)) == 0, "signed START and SIGN")
        fill(f, new_s)
        check(start(f, new_s, man_with(new, build_seq=102)) == 0, "START again, another manifest")
        st = verify(f)
        check(st == fp.X_REFUSED, f"VERIFY on the signature of the START before: {st}")

        # A signed manifest that says another build than the image's header would get past the downgrade rule
        for what, obj, kind, man in (
                ("another build", new_s, fp.KIND_FULL, man_with(new, build_seq=200)),
                ("another length", fota_delta.make(running, new_s), fp.KIND_DELTA, man_with(new, len=len(new) + 1))):
            check(start(f, obj, man, kind) == 0 and sign(f, key_sign(man)) == 0, f"{what}: START and SIGN")
            fill(f, obj)
            st = verify(f)
            check(st == fp.X_SIG, f"VERIFY, the manifest says {what}: {st}")
        st, _ = f.request(struct.pack("<BI", fp.OP_INSTALL, 0x1234))
        check(st == fp.X_REFUSED, f"INSTALL after a failed VERIFY: {st}")
        app, _ = s.finish()
        check(app[:len(old)] == running, "signature checks: the old image stays")

    # A delta whose header names another result than it builds
    with tempfile.TemporaryDirectory() as tmp:
        s = Sim(tmp, running)
        d = bytearray(fota_delta.make(running, new_s))
        d[56] ^= 1
        struct.pack_into("<I", d, 96, zlib.crc32(d[:96]))
        check(start(s.fota, bytes(d), kind=fp.KIND_DELTA) == 0, "delta START")
        fill(s.fota, bytes(d))
        st = verify(s.fota)
        check(st == fp.X_DELTA, f"VERIFY, a delta with another result's hash: {st}")
        s.finish()

    # An older build installs only when its signature allows it
    older = image(new[:0x700] + new[0x700 + 32:] + bytes(32), 99)
    run("signed older build, downgrade allowed", old, older, False, sig=signed(older, downgrade=True), only_signed=True)


def main():
    r = random.Random(7)
    sys.stderr = io.StringIO()  # the progress lines
    old = image(r.randbytes(150000), 100)
    new = next_build(r, old, 101, 160000)
    run("full", old, new, False, said="sending the whole image")
    # A compressible image goes as a delta from nothing; one too big for the area beside its delta goes whole
    text = bytes(r.choice(b"\x00\x00\x00\x01\x02\x10\x20\x40\x80\xff\x08\x48") for _ in range(160000))
    small = image(old[:0x700] + text, 101)
    run("compressed", old, small, False, said="compressed image:")
    run("compressed, lossy link", old, small, False, drop=4, said="compressed image:")
    big = image(old[:0x700] + bytes(r.choice(b"\x00\x01\x02\x03\x10\x20\x40\x80") for _ in range(300000)), 101)
    run("compressed, no room", old, big, False, said="do not fit")
    run("delta", old, new, True)
    # A blank stamp with the model kept elsewhere: the delta is made from the image as built
    run("delta, model kept, stamp blank", old, new, True, kept=True)
    # The swap takes the longer image's pages: a delta that fits beside the new image may not beside the running one
    info = {"unit": 8192, "delta_max": 100 * 8192, "running_len": 0}
    check(fota_push.fits(b"x" * 8192, b"y" * (90 * 8192), info), "fits beside the new image")
    info["running_len"] = 101 * 8192
    check(not fota_push.fits(b"x" * 8192, b"y" * (90 * 8192), info), "not beside a longer running image")
    run("full, lossy link", old, new, False, drop=5)
    run("delta, lossy link", old, new, True, drop=3)
    run("delta, another model", old, new, True, model="OTHER-2")
    # Staged in an external flash: a chunk past a unit still missing one is answered busy and goes again
    run("external, full", old, new, False, ext=True)
    run("external, full, lossy link", old, new, False, drop=5, ext=True)
    run("external, delta, lossy link", old, new, True, drop=3, ext=True)
    run("external, delta, damaged requests", old, new, True, drop=6, damage=7, ext=True)
    # Every op (VERSION, INFO_CHIP, START, DATA, STATUS, VERIFY, INSTALL) meets a damaged request now and then
    for every in (3, 7):
        run(f"full, damaged requests 1/{every}", old, new, False, damage=every)
        run(f"delta, damaged requests 1/{every}", old, new, True, drop=6, damage=every)
    running, new_s = stamp.patch(old, MODEL), stamp.patch(new, MODEL)

    # Signed: the radio checks the image it builds, stamp model as zeros, against the signed manifest
    run("signed full", old, new, False, sig=signed(new))
    run("signed delta, another model", old, new, True, model="OTHER-2", sig=signed(new))
    with tempfile.TemporaryDirectory() as tmp:
        s = Sim(tmp, running)
        check(s.fota.info()["signed"] and s.fota.info()["keys"] == [1, 0], "INFO: signatures, slots")
        bad = bytearray(signed(new))
        bad[100] ^= 1
        older = image(new[:0x700] + new[0x700 + 32:] + bytes(32), 99)
        for what, img, sig, msg in (
                ("a bad signature", new, bytes(bad), "signature is wrong"),
                ("an empty key slot", new, signed(new, slot=1), "signature is wrong"),
                ("an older build", older, signed(older), "older build")):
            try:
                fota_push.push(s.fota, img, out=quiet, sig=sig)
                check(False, f"{what}: pushed")
            except fota_push.FotaError as e:
                check(msg in str(e), f"{what}: {e}")
        # A valid manifest and signature for one image, then other bytes sent: the built image fails its signed hash
        other = bytearray(new_s)
        other[0x9000] ^= 0xFF
        sig = signed(new)
        chunk, chunks, _ = s.fota.start(fota_push.KIND_FULL, bytes(other), sig)
        s.fota.send_chunks(bytes(other), chunk, range(chunks))
        try:
            s.fota.verify()
            check(False, "another image under a signature: verified")
        except fota_push.FotaError as e:
            check("signature is wrong" in str(e), f"another image under a signature: {e}")
        # DATA waits for SIGN
        s.fota.start(fota_push.KIND_FULL, new_s, None)
        st, _ = s.fota.request(struct.pack("<BBI", fota_push.OP_START, 0, len(new_s)) +
                              hashlib.sha256(new_s).digest() + sig[:64])
        check(st == 0, f"signed START {st}")
        st, _ = s.fota.request(struct.pack("<BII", fota_push.OP_DATA, 0, 0) + b"")
        check(st == fota_push.X_REFUSED, f"DATA before SIGN: {st}")
        s.fota.cancel()
        app, _ = s.finish()
        check(app[:len(old)] == running, "signature refusals: the old image stays")

    signature_checks(old, new)

    # Stopped halfway, then the same push again: START resumes and only the missing chunks go
    with tempfile.TemporaryDirectory() as tmp:
        s = Sim(tmp, running)
        info = s.fota.info()
        check(info["board"] == "testboard" and info["build_seq"] == 100 and info["unsigned"], f"info {info}")
        chunk, chunks, have = s.fota.start(fota_push.KIND_FULL, new_s)
        check(have == 0, "fresh start")
        s.fota.send_chunks(new_s, chunk, range(0, chunks, 2))
        _, _, have = s.fota.start(fota_push.KIND_FULL, new_s)
        check(have == (chunks + 1) // 2, f"resume has {have} of {chunks}")
        todo, xs = s.fota.missing(chunks)
        check(todo == list(range(1, chunks, 2)) and xs == 1, "STATUS lists the odd chunks")
        sent = []
        orig = s.fota.send_chunks
        s.fota.send_chunks = lambda obj, c, t, p=None: (sent.extend(t), orig(obj, c, t, p))[1]
        fota_push.push(s.fota, new, out=quiet)
        check(sorted(sent) == list(range(1, chunks, 2)), f"the second push sent {len(sent)} chunks")
        app, _ = s.finish()
        check(app[:len(new)] == new_s, "resumed push: new image installed")

    # Refusals: nothing installs
    with tempfile.TemporaryDirectory() as tmp:
        s = Sim(tmp, running)
        for what, args, msg in (
                ("another radio's image", (image(r.randbytes(20000), 5, "otherradio"),), "is for otherradio"),
                ("a delta from another build", (new, next_build(r, old, 99, 150000)), "runs build 100"),
                ("the install image", (b"\0" * 0x3000,), "no app header"),
                ("an image without unsigned updates", (image(r.randbytes(20000), 101, flags=1 | fota_push.APP_BT_LINK),),
                 "by unsigned images"),
                ("an image without the Bluetooth link", (image(r.randbytes(20000), 101, flags=1 | fota_push.APP_UNSIGNED),),
                 "by Bluetooth")):
            try:
                fota_push.push(s.fota, *args, out=quiet)
                check(False, f"{what}: pushed")
            except fota_push.FotaError as e:
                check(msg in str(e), f"{what}: {e}")
        app, _ = s.finish()
        check(app[:len(old)] == running, "refusals: the old image stays")

    # --force sends an image that drops the Bluetooth link, and says so
    with tempfile.TemporaryDirectory() as tmp:
        s = Sim(tmp, running)
        lone = image(r.randbytes(20000), 101, flags=1 | fota_push.APP_UNSIGNED)
        said = []
        fota_push.push(s.fota, lone, out=said.append, force=True)
        check(any("--force" in x and "Bluetooth" in x for x in said), f"--force warns: {said}")
        app, _ = s.finish()
        check(app[:0x400] == lone[:0x400], "--force: the image installed")

    sys.stderr = sys.__stderr__
    print(f"fota_push_check: {failures} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
