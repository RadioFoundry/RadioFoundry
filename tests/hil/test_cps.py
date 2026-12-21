# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The open-firmware CPS shim (docs/spec/cps-protocol.md 2) and the settings store (docs/spec/settings-store.md) on the
radio, through tools/cps_client.py the way qdmr talks to it.

Radio only, nothing written to the codeplug by default: radio info, two reads of the qdmr regions match, the current
channel decoded from the read matches the radio view, a settings save after a channel change. Opt-in:
--allow-codeplug-write renames the HIL zone's DMR channel (tests/hil/README.md, "The HIL zone"), reads it back, writes
the old name back and verifies the codeplug against the first read; --allow-reboot checks the channel position
survives a restart. test_cps_write_dry_run checks those steps without writing. No codeplug is saved to a file."""
import time

import pytest

from rfoundry_hil import DebugLinkError, as_int, board_entry, board_id, skip
import cps_client

QDMR = cps_client.REGIONS["qdmr"]


def cps_session(radio, fn):
    """Run fn(cps) with the debug link closed and the port opened as a CPS client"""
    # The image's place in the flash (the HR_C7000 radios: 0x700000), what the client adds to its addresses
    offset = as_int(storage(radio).get("cps.openfw_eeprom"), 0)
    with radio.released() as port:
        cps = cps_client.open_cps(port, timeout=3.0, offset=offset)
        try:
            return fn(cps)
        finally:
            cps.close()


def storage(radio):
    """The storage section and the CPS counters: their own cps section from view version 5, before that in storage"""
    s = radio.view(["storage"])
    try:
        s.update(radio.view(["cps"]))
    except DebugLinkError:
        pass                    # older firmware: no cps section
    return s


@pytest.mark.feature("cps_openfw")
def test_cps_info(radio):
    info = cps_session(radio, lambda c: c.info())
    assert info["struct"] == 3, info
    # The type qdmr knows the radio by (cps-protocol.md 2.2): the board's board.toml [cps] radio_types; without one,
    # any type qdmr knows (a board without a hal_cps_t reports the shim's default, 6)
    board_name = radio.version().get("board")
    want = tuple(board_entry(board_id(board_name)).get("cps", {}).get("radio_types", cps_client.RADIO_TYPES))
    assert info["radio_type"] in want, f"radio type {info['radio_type']} on the {board_name}: {info}"
    assert info["flash_id"] not in (0, 0xFFFFFFFF), info
    assert info["git"], info


@pytest.mark.feature("cps_openfw")
def test_cps_readback_matches(radio):
    """Two reads of the qdmr regions are identical; the current channel matches the decoded record"""
    a = cps_session(radio, lambda c: c.read_image(QDMR))
    b = cps_session(radio, lambda c: c.read_image(QDMR))
    d = cps_client.compare(a, b, QDMR, skip=())
    assert not d, f"{len(d)} bytes differ between two reads, first {[(hex(x), y, z) for x, y, z in d[:4]]}"

    v = radio.leave_vfo()
    if v.get("codeplug") != "open-firmware":
        skip("state", f"the radio runs the {v.get('codeplug')} codeplug: nothing stored to compare with")
    if v.get("vfo") == "1" or as_int(v.get("channel_number"), 0) == 0:
        skip("state", "the radio is in the VFO: no channel to compare")
    ch = cps_client.decode_channel(a, as_int(v["channel_number"]))
    assert ch is not None, f"channel {v['channel_number']} not marked used in the read"
    assert ch["name"] == v["channel_name"], (ch, v["channel_name"])
    if v.get("temp") in ("0x00", "0"):
        assert ch["rx_hz"] == as_int(v["rx_hz"]) and ch["tx_hz"] == as_int(v["tx_hz"]), (ch, v)

    s = storage(radio)
    assert s.get("cps.built") == "1"
    assert as_int(s.get("cps.overflows"), 0) == 0 and as_int(s.get("storage.errors"), 0) == 0, s


@pytest.mark.feature("settings_store")
def test_settings_saved(radio):
    """A channel change is saved within SETTINGS_SAVE_DELAY_MS (2 s); no failures or torn records"""
    v = radio.leave_vfo()
    if v.get("vfo") == "1" or as_int(v.get("zone_size"), 0) < 2:
        skip("state", "needs a zone with two channels or more, on a channel")
    s0 = storage(radio)
    if s0.get("settings.load") == "ram":
        skip("no_hw", "no flash settings area on this board")
    assert as_int(s0["settings.failures"]) == 0, s0
    pos = (as_int(v["zone_pos"]) + 1) % as_int(v["zone_size"])
    radio.link.zone_pos(pos)
    radio.wait_for(lambda c: c.get("zone_pos") == str(pos), what="channel change")
    s1 = radio.wait_for(lambda s: s.get("settings.dirty") == "0" and
                        as_int(s.get("settings.saves")) > as_int(s0["settings.saves"]),
                        timeout=5.0, sections=("storage",), what="settings saved")
    assert as_int(s1["settings.seq"]) > as_int(s0["settings.seq"]), (s0, s1)
    assert as_int(s1["settings.failures"]) == 0 and as_int(s1["storage.errors"]) == 0, s1




@pytest.mark.feature("settings_store")
@pytest.mark.reboot
def test_settings_survive_restart(radio):
    v = radio.leave_vfo()
    if v.get("vfo") == "1" or as_int(v.get("zone_size"), 0) < 2:
        skip("state", "needs a zone with two channels or more, on a channel")
    knob = as_int(radio.view(["link"]).get("input.switch_pos"), -1)
    if knob >= 0:
        # A channel switch picks the channel, at start-up too (docs/spec/ui.md 3): the radio comes back on its position
        pos = knob
    else:
        pos = (as_int(v["zone_pos"]) + 1) % as_int(v["zone_size"])
        radio.link.zone_pos(pos)
    radio.wait_for(lambda s: s.get("settings.dirty") == "0", timeout=5.0, sections=("storage",),
                   what="settings saved")
    radio.link.reboot(0, radio.link.chip()["token"])
    radio.link.close()
    time.sleep(2.0)
    radio.reconnect(20.0)
    after = radio.wait_for(lambda c: c.get("state") is not None, timeout=5.0)
    assert after["zone_index"] == v["zone_index"] and after["zone_pos"] == str(pos), (v, after)
    s = storage(radio)
    assert s["settings.load"] in ("loaded", "upgraded"), s


def read_twice(radio, regions=QDMR):
    """Two reads of the regions over CPS (the qdmr ones unless given), identical byte for byte, in memory: the codeplug
    is stable enough to write against. Returns the image."""
    a = cps_session(radio, lambda c: c.read_image(regions))
    b = cps_session(radio, lambda c: c.read_image(regions))
    d = cps_client.compare(a, b, regions, skip=())
    assert not d, f"two codeplug reads differ at {len(d)} bytes: not writing (first {d[:4]})"
    return a


def pick_channel(radio, image):
    """The current channel's number when it is stored, else the first stored channel (0: none)."""
    v = radio.core()
    number = as_int(v.get("channel_number"), 0) if v.get("vfo") != "1" else 0
    if number == 0 or cps_client.decode_channel(image, number) is None:
        number = next((n for n in range(1, 1025) if cps_client.decode_channel(image, n)), 0)
    return number


def stored_channel(radio, image):
    """The HIL zone's DMR channel, selected, and its number: a test that edits a stored channel edits the harness's
    own, never the user's, and doesn't depend on where the last test left the radio (it carries
    @pytest.mark.hil_channels("dmr"); the radio fixture puts the zone and the VFO back)."""
    radio.hil_channel("dmr")
    number = as_int(radio.core().get("channel_number"), 0)
    assert number and cps_client.decode_channel(image, number) is not None, \
        f"the HIL DMR channel ({number}) isn't in the codeplug read before"
    return number


@pytest.mark.feature("cps_openfw")
def test_cps_write_dry_run(radio):
    """Radio only, nothing written: everything test_cps_write_restore relies on, checked before any write. Two reads
    identical, the channel rename changes only that name's 16 bytes, writing the edit and writing the name back plan
    the same sectors, and the second plan applied to the edited image gives the read back in every qdmr region
    byte."""
    first = read_twice(radio)
    number = pick_channel(radio, first)
    if number == 0:
        skip("state", "no stored channel to edit")
    old = cps_client.decode_channel(first, number)["name"]
    edited = bytearray(first)
    cps_client.set_channel_name(edited, number, "RadioFoundry HIL" if old != "RadioFoundry HIL" else "RadioFoundry HIL 2")
    _, rec = cps_client.channel_addr(number)
    changed = cps_client.compare(first, edited, QDMR, skip=())
    assert changed and all(rec <= a < rec + 16 for a, _, _ in changed), f"the edit touches {changed}"
    write_plan = cps_client.plan_write(edited, QDMR, base=first)
    back_plan = cps_client.plan_write(first, QDMR, base=edited)
    assert write_plan and write_plan == back_plan, (write_plan, back_plan)
    radio_after_write = cps_client.apply_plan(bytearray(first), edited, write_plan)
    assert not cps_client.compare(edited, radio_after_write, QDMR, skip=()), "the write plan misses edited bytes"
    radio_after_back = cps_client.apply_plan(radio_after_write, first, back_plan)
    assert not cps_client.compare(first, radio_after_back, QDMR, skip=()), "the rename-back plan misses bytes"
    print(f"dry run: channel {number} {old!r}: {len(changed)} bytes, sectors {[hex(j[0]) for j in write_plan]}")


@pytest.mark.feature("cps_openfw")
@pytest.mark.codeplug_write
@pytest.mark.hil_channels("dmr")
def test_cps_write_restore(radio):
    """Rename the HIL zone's DMR channel over CPS, read it back, write the old name back the same way and verify the
    qdmr regions byte for byte against the first read. Nothing of the user's is edited, so nothing is saved."""
    probe = read_twice(radio)
    number = stored_channel(radio, probe)       # the HIL zone's: never a channel of the user's
    old = cps_client.decode_channel(probe, number)["name"]
    new = "HIL renamed" if old != "HIL renamed" else "HIL renamed 2"
    edited = bytearray(probe)
    cps_client.set_channel_name(edited, number, new)
    cps_session(radio, lambda c: c.write_image(edited, QDMR, reboot=False, base=probe))
    back = None
    try:
        back = cps_session(radio, lambda c: c.read_image(QDMR))
        d = cps_client.compare(edited, back, QDMR)
        assert not d, f"read back differs at {len(d)} bytes, first {[(hex(x), y, z) for x, y, z in d[:4]]}"
        radio.wait_for(lambda c: c.get("channel_name") == new, timeout=3.0, what="the radio shows the edit")
    finally:
        now = back if back is not None else cps_session(radio, lambda c: c.read_image(QDMR))
        undone = bytearray(now)
        cps_client.set_channel_name(undone, number, old)
        cps_session(radio, lambda c: c.write_image(undone, QDMR, reboot=False, base=now))
    d = cps_client.compare(probe, cps_session(radio, lambda c: c.read_image(QDMR)), QDMR)
    assert not d, f"after the name went back the codeplug differs at {len(d)} bytes, first {d[:4]}"
    radio.wait_for(lambda c: c.get("channel_name") == old, timeout=3.0, what="the radio shows the old name")
    s = storage(radio)
    assert as_int(s["cps.commits"]) >= 2 and as_int(s["storage.errors"]) == 0, s


@pytest.mark.feature("settings_store")
def test_storage_region(radio):
    """The settings / journal region: its state is reported, the read window holds, a read outside it is refused.
    A foreign region (another firmware's data) is reported, not claimed: `rfoundry_debug.py storage claim` does that"""
    info = radio.link.storage_info()
    s = storage(radio)
    assert s.get("storage.region") == info["region"], (s, info)
    if "storage.range_foreign" in s:     # INFO's flags byte says the same as the view
        assert info["range_foreign"] == (s["storage.range_foreign"] == "1"), (s, info)
    if info["region"] == "foreign":
        assert s.get("settings.load") == "foreign" and s.get("storage.journal") == "foreign", s
        skip("state", "the settings / journal region holds another firmware's data: dump and claim it with "
                      "tools/rfoundry_debug.py storage claim --out DIR (writes are refused until then)")
    assert info["region"] == "ours" and s.get("storage.journal") == "ok", (s, info)
    addr, _ = info["ranges"]["settings"]
    assert len(radio.link.storage_read(addr, 64)) == 64
    with pytest.raises(DebugLinkError) as e:
        radio.link.storage_read(addr - 16, 16)        # just before the ring: outside the window
    assert e.value.status == 7


@pytest.mark.feature("codeplug_foreign")
def test_codeplug_foreign(radio):
    """The open-firmware codeplug check (docs/spec/codeplug-native.md 2): the radio uses the codeplug it holds only when
    the records in use look like an open-firmware codeplug, by the rule the web editor uses, or when the owner chose
    "Use anyway" on the radio (codeplug.accepted). Read only"""
    s = storage(radio)
    if "codeplug.foreign" not in s:
        skip("not_built", "older firmware: no codeplug.foreign")
    good, bad = (int(v) for v in s["codeplug.evidence"].split(","))
    foreign = s["codeplug.foreign"] == "1"
    accepted = s.get("codeplug.accepted") == "1"
    assert foreign == (bad > 0 and bad * 4 > good and not accepted), s
    if foreign:
        assert s.get("codeplug.source") == "builtin", s
        skip("state", f"the radio holds another firmware's codeplug ({good} good, {bad} bad records): it shows the "
                      "built-in channels and asks before the first edit")
    if accepted and bad > 0 and bad * 4 > good:
        skip("state", f"the owner kept another firmware's codeplug ({good} good, {bad} bad records) with Use anyway")
    if s.get("codeplug.source") == "open-firmware":
        assert good > 0, s
