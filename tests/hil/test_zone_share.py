# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Zone sharing (docs/spec/zone-share.md): the `zs.*` keys of the air view section, and one channel sent from the UI
heard on air as a zone share fragment.

The send test drives the UI with injected keys: Zones, # on the current zone (its channels), # on the focused channel,
then Share channel to... and OK on the first contact. Which menu # opens depends on the build: zone sharing's own
(`zone_share`, item 2), or with the zone editor its Channel actions (`zchannel`, item 5); the test reads the screen
name and takes either path. A talkgroup contact gets an unconfirmed packet, a private one a
confirmed packet the bench doesn't answer; either way the first try is on air. The pass criteria are the radio's
counters (one send taken and ended) and the bench hearing a UDP datagram from the radio to port 4100 whose payload is
a fragment of a valid record header.

Opt-in RF: radio_tx + bench_service + bench_modem (--allow-rf), a DMR channel on --dmr-freq in the current zone and at
least one contact in the codeplug.

test_zone_and_channel_between_radios needs a second radio (--peer-port) and lets the peer's codeplug take a zone
(--allow-codeplug-write): the --radio-port radio sends its HIL zone and then a channel of it to the peer's DMR ID, the
peer takes each offer and imports it, and its records, read over the fast codeplug protocol, must hold them. The
peer's imported HIL entries are taken back afterwards; nothing of the user's is edited."""
import time

import pytest

from rfoundry_hil import skip
import dmr_packet
from test_dmr_ip import _setup
from hil_config import rig

ZS_PORT = 4100
ZS_GROUP = 998877       # no codeplug's contact: the digits typed on the share screen leave only the typed-ID rows


def _zs(radio):
    v = radio.view(["air"])
    if v.get("zs.built") != "1":
        skip("not_built", "built without CONFIG_ZONE_SHARE (zs.built=0) or before the zs keys")
    return v


def _screen(radio, name):
    radio.wait_for(lambda v: v.get("ui.screen") == name, sections=("link",), what=f"screen {name}")


# Where "Share channel to..." is in each menu # on a channel can open (docs/spec/zone-share.md; the zone editor's
# Channel actions: Move up, Move down, Copy here, Edit channel, Share channel to..., Remove from zone)
SEND_CHANNEL_ITEM = {"zone_share": "2", "zchannel": "5"}


def _send_channel_menu(radio):
    """The menu # on a channel opened, and the key that picks Share channel to... in it."""
    v = radio.wait_for(lambda x: x.get("ui.screen") in SEND_CHANNEL_ITEM, sections=("link",),
                       what="screen " + " or ".join(SEND_CHANNEL_ITEM))
    return SEND_CHANNEL_ITEM[v["ui.screen"]]


@pytest.mark.feature("zone_share")
def test_zone_share_view(radio):
    """The keys are there and consistent: offers Off or Ask, a send state, counters that add up."""
    v = _zs(radio)
    assert v["zs.offers"] in ("0", "1")
    assert v["zs.send_state"] in ("0", "1", "2", "3")
    assert int(v["zs.sent"]) + int(v["zs.send_failed"]) <= int(v["zs.sends"])
    assert int(v["zs.offered"]) + int(v["zs.rx_bad"]) <= int(v["zs.rx_messages"])


@pytest.mark.feature("zone_share")
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.bench_modem
def test_send_channel_heard(radio, sdr_bench, pytestconfig):
    before = _zs(radio)
    freq, cc, own, _ = _setup(radio, pytestconfig)
    with sdr_bench.lease():
        lis = sdr_bench.listen_start(freq, cc, seconds=25)
        radio.press("ok")
        radio.press("4")
        _screen(radio, "zones")
        # In the VFO (_setup's DMR VFO) the zone list starts with the VFO's row and the zone opens on Add channel
        vfo = radio.core().get("vfo") == "1"
        if vfo:
            radio.press("down")
        radio.press("hash")
        _screen(radio, "zone")
        if vfo:
            radio.press("down")
        radio.press("hash")
        radio.press(_send_channel_menu(radio))
        _screen(radio, "zone_share_to")
        # A typed talkgroup, whatever the codeplug's first contact is: a group goes unconfirmed, while a private ID
        # waits for an ACK the bench doesn't send. The rows for a typed ID are private first, then the talkgroup
        for digit in str(ZS_GROUP):
            radio.press(digit)
        radio.press("down")
        radio.press("ok")
        v = radio.wait_for(lambda x: int(x.get("zs.sends", 0)) > int(before["zs.sends"]) and
                           x.get("zs.send_state") in ("2", "3"), timeout=20, sections=("air",),
                           what="the send ended")
        heard = sdr_bench.listen_result(lis)
    radio.go_home()
    print("zs after:", {k: v[k] for k in v if k.startswith("zs.")})
    ours = [p for p in dmr_packet.packets(heard) if p.get("src") == own and p.get("dst_port") == ZS_PORT]
    print("bench heard:", [{k: p.get(k) for k in ("dpf", "group", "dst", "complete", "crc_ok")} for p in ours])
    if not ours:
        pytest.fail("the bench heard no datagram to port 4100 from the radio")
    assert ours[0].get("group") and ours[0].get("dst") == ZS_GROUP, ours[0]
    payload = bytes.fromhex(ours[0]["payload"])
    # Fragment 1 of 1 (one channel fits one message): version 1, type 1, index 0 count 1, offset 0, then the record,
    # which starts with version 1 and its length (the rest of the payload)
    assert payload[0] == 1 and payload[1] == 1 and payload[3] == 0x01 and payload[4:6] == b"\0\0", payload.hex()
    record = payload[6:]
    assert record[0] == 1 and int.from_bytes(record[1:3], "big") == len(record), record.hex()
    assert record[7] & 0x01, "a one-channel record has the channel flag"


# ── Two radios: a zone and a channel sent from the --radio-port radio, offered on and imported by the --peer-port one ──
def _zones(img):
    """{name: [channel numbers]} of the zones in a codeplug image (tools/cps_client.py)."""
    import cps_client
    return {name: chans for _, name, chans in cps_client.zones(img)}


def _open_zone(radio):
    """Hub > Zones > the current zone's list (CONTEXT on it)."""
    radio.go_home()
    radio.press("ok")
    radio.press("4")
    _screen(radio, "zones")
    radio.press("hash")
    _screen(radio, "zone")


def _send(radio, before, what, dmr_id):
    """On Share To: the peer's DMR ID typed (the typed ID's first row is the private one), OK; wait for the send to
    end and return the view."""
    _screen(radio, "zone_share_to")
    for digit in str(dmr_id):
        radio.press(digit)
    radio.press("ok")
    v = radio.wait_for(lambda x: int(x.get("zs.sends", 0)) > int(before["zs.sends"]) and
                       x.get("zs.send_state") in ("2", "3"), timeout=60, sections=("air",), what=f"{what}: the send ended")
    radio.go_home()
    return v


def _wait_import(peer, pred, timeout, what):
    """Wait on the peer through an import. A missed answer is retried until timeout; the longest silence must stay
    under 2 s. Prints how long the import took and the longest silence."""
    from rfoundry_hil import DebugLinkError
    start = time.monotonic()
    silent_since, longest = None, 0.0
    while time.monotonic() - start < timeout:
        try:
            v = peer.view(["link"])
        except DebugLinkError:
            silent_since = silent_since or time.monotonic()
            continue
        if silent_since:
            longest = max(longest, time.monotonic() - silent_since)
            silent_since = None
        if pred(v):
            print(f"{what}: {time.monotonic() - start:.1f} s, the debug link silent {longest:.1f} s at most")
            # A lower-priority task waiting for the storage lock gets it between records (settings-store.md, Locks)
            assert longest < 2.0, f"{what}: the debug link was silent {longest:.1f} s while the import ran"
            return v
        time.sleep(0.2)
    raise AssertionError(f"{what}: not within {timeout} s (silent {longest:.1f} s at most; last {silent_since})")


def _take_offer(peer, before, what):
    """Wait for the offer on the peer, open it from the banner (CONTEXT) and pick Import."""
    v = peer.wait_for(lambda x: int(x.get("zs.offered", 0)) > int(before["zs.offered"]) and
                      x.get("zs.offer_pending") == "1", timeout=30, sections=("air",), what=f"{what}: the offer")
    peer.go_home()
    peer.press("hash")
    _screen(peer, "zone_offer")
    peer.press("1")
    return v


@pytest.mark.feature("zone_share")
@pytest.mark.second_radio
@pytest.mark.rf
@pytest.mark.radio_tx
@pytest.mark.codeplug_write
@pytest.mark.hil_channels("dmr")
def test_zone_and_channel_between_radios(radio, pytestconfig):
    """The --radio-port radio sends its HIL zone, then one channel of it, to the --peer-port radio, to the peer's DMR
    ID typed on Share To (a private call); the peer takes each offer from the banner and imports it. The sender on the
    HIL zone's DMR channel, the peer on its first channel on --dmr-freq, both at their lowest power, offers turned on
    in the peer's RAM (debug link SETTING 32). Asserted from the peer's records, read before and after over the fast
    codeplug protocol: a new zone named as the sender's (" 2" added where the peer has a HIL zone of its own), holding
    the sender's channels that are in the peer's bands, then the channel added to that zone. The import may change
    only the harness's entries on the peer (hil_zone's names), and those are taken back afterwards
    (Radio.hil_taken_back). Neither codeplug is saved."""
    peer_port = pytestconfig.getoption("--peer-port")
    if not peer_port:
        skip("opt_in", "needs a second radio to receive (--peer-port)")
    from rfoundry_hil import Radio
    import hil_zone
    _zs(radio)
    freq = round(rig(pytestconfig, "dmr-freq") * 1e6)
    peer = Radio(peer_port)
    snap_r, snap_p = radio.snapshot(), peer.snapshot()
    try:
        _zs(peer)
        peer_id = int(peer.view(["dmr"])["dmr.own_id"])
        if peer_id == 0:
            skip("state", "the peer has no DMR ID (dmr.own_id=0)")
        sent_img = radio.codeplug_read()
        for r in (radio, peer):
            r.go_home()
        radio.hil_channel("dmr")        # the sender shares the HIL zone
        radio.lowest_power()
        peer.lowest_power()
        with peer.hil_taken_back() as peer_before:
            peer.go_home()
            peer.find_channel(freq, "dmr")
            peer.link.setting("zs_offers", 1)
            zones_before = _zones(peer_before)
            sender_zones = _zones(sent_img)
            zone_name = hil_zone.ZONE_NAME
            assert zone_name in sender_zones, f"the sender's zones {list(sender_zones)} have no HIL zone"
            # 1. The whole zone, from Zone options > Share zone to...
            b_r, b_p = radio.view(["air"]), peer.view(["air"])
            _open_zone(radio)
            for _ in range(90):         # Zone options is the list's last row
                v = radio.view(["link"])
                if v["ui.focus"] == str(int(v["ui.count"]) - 1):
                    break
                radio.press("down")
            else:
                raise AssertionError(f"Zone options never focused: {v}")
            radio.press("ok")
            _screen(radio, "zoneedit")
            radio.press("3")
            sent = _send(radio, b_r, "zone", peer_id)
            assert sent["zs.send_state"] == "2", f"the zone send failed: {sent}"
            _take_offer(peer, b_p, "zone")
            _wait_import(peer, lambda x: "Imported" in x.get("ui.banner", "") or "Updated" in x.get("ui.banner", ""),
                         120, "the zone import")
            print("peer banner:", peer.view(["link"]).get("ui.banner"))
            # 2. One channel, from the channel's actions > Share channel to...
            b_r, b_p = radio.view(["air"]), peer.view(["air"])
            _open_zone(radio)
            radio.press("hash")
            radio.press(_send_channel_menu(radio))
            sent = _send(radio, b_r, "channel", peer_id)
            assert sent["zs.send_state"] == "2", f"the channel send failed: {sent}"
            # Into the imported zone, so the peer's own zones stay as they are
            mid = peer.codeplug_read()
            names = list(_zones(mid))
            new = [i for i, n in enumerate(names) if hil_zone.harness_zone(n) and n not in zones_before]
            assert len(new) == 1, f"the peer's zones after the zone import: {names}"
            _take_offer(peer, b_p, "channel")
            _screen(peer, "zone_offer_zone")
            for _ in range(new[0]):
                peer.press("down")
            peer.wait_for(lambda x: x.get("ui.focus") == str(new[0]), sections=("link",),
                          what=f"zone {new[0]} focused")
            peer.press("ok")
            _wait_import(peer, lambda x: x.get("ui.screen") == "home" and "Importing" not in x.get("ui.toast", ""),
                         120, "the channel import")
            peer_after = peer.codeplug_read()
            zones_after = _zones(peer_after)
            print("sender zone:", zone_name, sender_zones[zone_name])
            print("peer zones before:", {n: len(c) for n, c in zones_before.items()})
            print("peer zones after:", {n: len(c) for n, c in zones_after.items()})
            new = [n for n in zones_after if n not in zones_before]
            assert len(new) == 1 and hil_zone.harness_zone(new[0]), f"new zones {new}, sent {zone_name!r}"
            imported = zones_after[new[0]]
            # The zone holds what the zone import wrote (the sender's channels in the peer's bands) and then the
            # channel; no other zone changed
            n_zone = len(zones_at_import := _zones(mid)[new[0]])
            assert 0 < n_zone <= len(sender_zones[zone_name]), \
                f"{n_zone} channels imported for a zone of {len(sender_zones[zone_name])}"
            assert imported[:n_zone] == zones_at_import and len(imported) in (n_zone, n_zone + 1), \
                f"the zone holds {imported} after the channel import, {zones_at_import} before"
            assert {n: c for n, c in zones_after.items() if n != new[0]} == zones_before, "another zone changed"
    finally:
        for r, s in ((radio, snap_r), (peer, snap_p)):
            try:
                r.go_home()
                r.restore(s)
            except Exception as e:      # the HIL entries going back matters more; report and go on
                print(f"restore: {e}")
        peer.close()
