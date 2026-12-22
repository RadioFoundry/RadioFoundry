# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""FOTA updates on the radio (docs/spec/fota.md) through tools/fota/fota_push.py as a library: a delta from the image the
radio runs (--fota-from) to a rebuild (--fota-image), the restart, the install and the confirm, then a delta back.

  test_fota_delta_there_and_back  both ways over the debug link
  test_fota_ws_delta              there over /ws (the USB network link, or PPP; also needs --allow-usb-switch and
                                 CONFIG_NET_WEBCTL), back over the debug link
  test_fota_signature_refused     with --fota-key: a damaged signature and, without CONFIG_FOTA_UNSIGNED, an unsigned
                                 START are refused; nothing changes

Opt-in: --allow-reboot and both images, built with CONFIG_FOTA=y and either CONFIG_FOTA_UNSIGNED=y or a key list
holding --fota-key's key in slot 0 (make FOTA_KEYS=<fota_sign.py pubkey output>); with --fota-key every push is signed,
the one back with the downgrade flag. A rebuild in a tree with changes gets its own build time; in a clean tree pass
RFOUNDRY_GIT_TIME= with another value to make one."""
import hashlib
import os
import struct
import sys
import time

import pytest

from rfoundry_hil import ROOT, as_int, skip

sys.path.insert(0, os.path.join(ROOT, "tools", "fota"))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import fota_push  # noqa: E402
import fota_sign  # noqa: E402
import rfoundry_ws  # noqa: E402

REC_CONFIRMED = 4
INSTALL_S = 180.0       # the restart, the stage's page swaps and the new image's start
CONFIRM_S = 40.0        # the new image confirms after it ran for 10 s


def fota_view(radio, key=None):
    v = radio.view(["fota"])
    if v.get("fota.built") != "1":
        skip("not_built", "built without CONFIG_FOTA")
    if v.get("fota.area") != "1":
        skip("no_hw", "the board gives no staging area")
    if v.get("fota.unsigned") != "1" and not key:
        skip("opt_in", "built without CONFIG_FOTA_UNSIGNED: give --fota-key, the key in the radio's slot 0")
    return v


def read_image(path):
    with open(os.path.expanduser(path), "rb") as f:
        img = f.read()
    h = fota_push.app_header(img)
    assert h is not None, f"{path}: no app header (pass the application image built with CONFIG_FOTA, not _install.bin)"
    return img, h


def confirmed(radio, want_seq):
    v = radio.wait_for(lambda s: as_int(s.get("fota.rec"), -1) == REC_CONFIRMED, timeout=CONFIRM_S,
                       interval=0.5, sections=("fota",), what="the new image's confirm")
    info = fota_push.Fota(radio.link, timeout=3.0).info()
    assert info["build_seq"] == want_seq, f"the radio runs build {info['build_seq']}, expected {want_seq}"
    assert info["xfer"] == 0, info
    return v


def push_and_install(radio, new, old, want_seq, key=None, downgrade=False):
    fota = fota_push.Fota(radio.link, window=2, timeout=3.0)
    sig = fota_sign.sign_image(new, key, downgrade=downgrade) if key else None
    t0 = time.monotonic()
    fota_push.push(fota, new, old, out=print, sig=sig)
    print(f"sent and verified in {time.monotonic() - t0:.0f} s; installing")
    radio.link.close()
    time.sleep(2.0)
    t1 = time.monotonic()
    radio.reconnect(INSTALL_S, "the FOTA install")
    print(f"back after {time.monotonic() - t1:.0f} s")
    return confirmed(radio, want_seq)


def images(radio, pytestconfig):
    """(old, new, old header, new header): --fota-from (the image the radio runs) and --fota-image, checked"""
    fota_view(radio, pytestconfig.getoption("--fota-key"))
    old_p, new_p = pytestconfig.getoption("--fota-from"), pytestconfig.getoption("--fota-image")
    if not old_p or not new_p:
        skip("opt_in", "give --fota-from OLD.bin (the image the radio runs) and --fota-image NEW.bin (a rebuild)")
    old, oh = read_image(old_p)
    new, nh = read_image(new_p)
    if oh["build_seq"] == nh["build_seq"]:
        skip("opt_in", "--fota-image has the build time of --fota-from: rebuild it with another RFOUNDRY_GIT_TIME")
    info = fota_push.Fota(radio.link, timeout=3.0).info()
    if info["build_seq"] != oh["build_seq"]:
        skip("state", f"the radio runs build {info['build_seq']}, --fota-from is build {oh['build_seq']}: flash it")
    if info["xfer"] != 0:
        fota_push.Fota(radio.link, timeout=3.0).cancel()      # another host's transfer left behind
    return old, new, oh, nh


def back_to(radio, old, new, oh, nh, key=None):
    """Back to the image the radio ran, whichever step failed: only from the rebuild, never from an unknown one"""
    try:
        if fota_push.Fota(radio.link, timeout=3.0).info()["build_seq"] == nh["build_seq"]:
            push_and_install(radio, old, new, oh["build_seq"], key, downgrade=True)
    except Exception as e:  # noqa: BLE001 (the test's own failure is the one to report)
        print(f"push back to build {oh['build_seq']} failed: {e}; flash --fota-from over the cable")
        raise


@pytest.mark.feature("fota")
@pytest.mark.reboot
def test_fota_delta_there_and_back(radio, pytestconfig):
    old, new, oh, nh = images(radio, pytestconfig)
    key = pytestconfig.getoption("--fota-key")
    try:
        push_and_install(radio, new, old, nh["build_seq"], key)
    finally:
        back_to(radio, old, new, oh, nh, key)


@pytest.mark.feature("fota")
@pytest.mark.reboot
@pytest.mark.usb_switch
def test_fota_ws_delta(radio, pytestconfig):
    if not pytestconfig.getoption("--allow-usb-switch"):
        skip("opt_in", "needs --allow-usb-switch")
    if "NET_WEBCTL" not in radio.features():
        skip("not_built", "built without CONFIG_NET_WEBCTL")
    from test_net_services import network_mode
    old, new, oh, nh = images(radio, pytestconfig)
    try:
        # The install restarts the radio in its serial personality; leaving network_mode finds it there
        with network_mode(radio) as (_, radio_ip, _):
            with rfoundry_ws.WebControl(radio_ip) as w:
                assert w.hello.get("control"), "/ws gave no control: the host's address isn't the radio's peer"
                t0 = time.monotonic()
                key = pytestconfig.getoption("--fota-key")
                fota_push.push(fota_push.FotaWs(w, 3.0), new, old, out=print,
                              sig=fota_sign.sign_image(new, key) if key else None)
                print(f"sent, verified and installing over /ws after {time.monotonic() - t0:.0f} s")
        radio.reconnect(INSTALL_S, "the FOTA install")
        confirmed(radio, nh["build_seq"])
    finally:
        back_to(radio, old, new, oh, nh)


@pytest.mark.feature("fota")
def test_fota_signature_refused(radio, pytestconfig):
    key = pytestconfig.getoption("--fota-key")
    if not key:
        skip("opt_in", "give --fota-key, the key in the radio's slot 0")
    v = fota_view(radio, key)
    old, new, oh, nh = images(radio, pytestconfig)
    fota = fota_push.Fota(radio.link, timeout=3.0)
    bad = bytearray(fota_sign.sign_image(new, key))
    bad[-1] ^= 1
    with pytest.raises(fota_push.FotaError, match="signature is wrong"):
        fota_push.push(fota, new, old, out=print, sig=bytes(bad))
    if v.get("fota.unsigned") != "1":
        st, _ = fota.request(struct.pack("<BBI", fota_push.OP_START, fota_push.KIND_FULL, len(new)) +
                            hashlib.sha256(new).digest())
        assert st == fota_push.X_REFUSED, f"an unsigned START got status {st}"
    fota.cancel()
    assert fota.info()["build_seq"] == oh["build_seq"]
