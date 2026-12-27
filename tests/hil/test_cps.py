# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The open-firmware CPS shim (docs/spec/cps-protocol.md 2) and the settings store (docs/spec/settings-store.md) on the
radio, through tools/cps_client.py the way qdmr talks to it.

CPS moves little by default, and the fast codeplug protocol's block CRCs (debuglink.md 3.20) check the rest: a block
is read over the fast protocol only where its CRC differs. Radio only, nothing written by default: radio info, a CPS
read of the HIL DMR channel's sector and the settings area matches the flash and the radio's view, a settings save
after a channel change. Opt-in: --allow-codeplug-write renames the HIL zone's DMR channel over CPS (its record written
and read back; tests/hil/README.md, "The HIL zone"), the block CRCs show nothing else changed, and the fast protocol
writes the old name back; --full-transfer with it reads, writes and reads back the whole qdmr image over CPS
(test_cps_full_image); --allow-reboot checks the channel position survives a restart. No codeplug is saved to a
file."""
import time

import pytest

from rfoundry_hil import DebugLinkError, as_int, board_entry, board_id, skip
import cps_client
import cps_fast
import hil_zone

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


def check_against_flash(link, img, regions):
    """img (a CPS or TFTP read of the regions) against the flash: the fast protocol's block CRCs, and a block read
    only where a CRC differs or a region covers the block in part, compared byte for byte (the live VFO aside).
    Returns (blocks summed, blocks read)."""
    sums = fast_sums(link, regions)
    read = 0
    for addr, (crc, blank) in sums.items():
        if blank and all(img[lo:hi] == b"\xff" * (hi - lo) for lo, hi in _in_block(regions, addr)):
            continue
        if not blank and cps_fast.covers(regions, addr) and cps_fast.crc32(bytes(img[addr:addr + cps_fast.BLOCK])) == crc:
            continue
        got = cps_fast.BLANK if blank else link.read_block(addr)
        read += 1
        for lo, hi in _in_block(regions, addr):
            assert cps_client.same_but_vfo(got[lo - addr:hi - addr], img[lo:hi], lo), \
                f"the read differs from the flash in {lo:#x}..{hi:#x}"
    return len(sums), read


def small_regions(number):
    """The default tests' CPS range: the sector holding the HIL channel's record, and the codeplug settings area"""
    _, rec = cps_client.channel_addr(number)
    s = rec - rec % cps_client.SECTOR
    return sorted({(s, s + cps_client.SECTOR), cps_client.SETTINGS_AREA})


@pytest.mark.feature("cps_openfw")
@pytest.mark.hil_channels("dmr")
def test_cps_readback_matches(radio):
    """A CPS read of a small range (the sector holding the HIL DMR channel and the settings area) matches the flash,
    checked against the fast codeplug protocol's block CRCs, and the channel decoded from it matches the radio's
    view. The whole qdmr image is test_cps_full_image's (--full-transfer)."""
    radio.hil_channel("dmr")
    v = radio.core()
    number = as_int(v.get("channel_number"), 0)
    regions = small_regions(number)
    t = time.monotonic()
    a = cps_session(radio, lambda c: c.read_image(regions))
    t_cps = time.monotonic() - t
    summed, read = fast(radio, lambda link: check_against_flash(link, a, regions))
    print(f"CPS read {sum(e - s for s, e in regions)} bytes in {t_cps:.1f} s; fast protocol: {summed} block CRCs, "
          f"{read} blocks read")
    ch = cps_client.decode_channel(a, number)
    assert ch is not None, f"channel {number} not marked used in the read"
    assert ch["name"] == v["channel_name"], (ch, v["channel_name"])
    assert ch["rx_hz"] == as_int(v["rx_hz"]) and ch["tx_hz"] == as_int(v["tx_hz"]), (ch, v)
    s = storage(radio)
    assert s.get("cps.built") == "1"
    assert as_int(s.get("cps.overflows"), 0) == 0 and as_int(s.get("storage.errors"), 0) == 0, s


@pytest.mark.feature("cps_openfw")
@pytest.mark.codeplug_write
@pytest.mark.hil_channels("dmr")
def test_cps_full_image(radio, pytestconfig):
    """Opt-in (--full-transfer, about two minutes): the whole qdmr image read over CPS and checked against the fast
    protocol's block CRCs; then written whole over CPS with the HIL DMR channel renamed (every sector, the stored VFO
    record in place of the live one the read shows) and read back whole. The block CRCs show only the record
    changed; the fast protocol writes the old name back and every block is as before."""
    if not pytestconfig.getoption("--full-transfer"):
        skip("opt_in", "the whole-image CPS transfer takes minutes: run with --full-transfer")
    radio.hil_channel("dmr")
    number = as_int(radio.core().get("channel_number"), 0)
    n = sum(e - s for s, e in QDMR)
    t = time.monotonic()
    img = cps_session(radio, lambda c: c.read_image(QDMR))
    t_read = time.monotonic() - t
    before, vfo = [], {}

    def first(link):
        before.extend(fast_before(link, number))
        a = cps_client.VFO_A[0] - cps_client.VFO_A[0] % cps_fast.BLOCK
        vfo["block"] = (a, link.read_block(a))
        return check_against_flash(link, img, QDMR)
    summed, read = fast(radio, first)
    a, blk = vfo["block"]
    lo, hi = cps_client.VFO_A
    img[lo:hi] = blk[lo - a:hi - a]              # the stored VFO record, not the live one
    old = cps_client.decode_channel(img, number)["name"]
    assert old in hil_zone.SPEC_NAMES, f"channel {number} isn't the HIL zone's: {old}"
    edited = bytearray(img)
    cps_client.set_channel_name(edited, number, "HIL renamed")
    # From the write on, the name goes back whatever fails: a channel left renamed would stay outside the HIL zone
    try:
        t = time.monotonic()
        cps_session(radio, lambda c: c.write_image(edited, QDMR, reboot=False))
        t_write = time.monotonic() - t
        t = time.monotonic()
        back = cps_session(radio, lambda c: c.read_image(QDMR))
        t_back = time.monotonic() - t
        d = [x for x in cps_client.compare(edited, back, QDMR) if not lo <= x[0] < hi]
        assert not d, f"read back differs at {len(d)} bytes, first {[(hex(x), y, z) for x, y, z in d[:4]]}"
        fast(radio, lambda link: only_record_changed(link, before, number, edited))
    finally:
        fast(radio, lambda link: name_back(link, number, old, before))
    print(f"CPS: {n} bytes read in {t_read:.1f} s, written in {t_write:.1f} s, read back in {t_back:.1f} s; "
          f"fast protocol: {summed} block CRCs ({read} blocks read), then the check and the name back")


@pytest.mark.feature("settings_store")
def test_settings_saved(radio):
    """A channel change is saved within SETTINGS_SAVE_DELAY_MS (2 s); no failures or torn records"""
    v = radio.leave_vfo()
    if v.get("vfo") == "1" or as_int(v.get("zone_size"), 0) < 2:
        skip("state", "needs a zone with two channels or more, on a channel")
    if storage(radio).get("settings.load") == "ram":
        skip("no_hw", "no flash settings area on this board")
    # The test before may have left a change unsaved: the channel change below can undo it, and then nothing is saved
    radio.wait_for(lambda s: s.get("settings.dirty") == "0", timeout=5.0, sections=("storage",),
                   what="earlier changes saved")
    s0 = storage(radio)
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
def test_settings_unchanged_not_saved(radio):
    """Settings that did not change write nothing: not while the radio rests, and not for a channel change put back
    inside SETTINGS_SAVE_DELAY_MS (2 s)"""
    v = radio.leave_vfo()
    if v.get("vfo") == "1" or as_int(v.get("zone_size"), 0) < 2:
        skip("state", "needs a zone with two channels or more, on a channel")
    if storage(radio).get("settings.load") == "ram":
        skip("no_hw", "no flash settings area on this board")
    radio.wait_for(lambda s: s.get("settings.dirty") == "0", timeout=5.0, sections=("storage",),
                   what="earlier changes saved")
    s0 = storage(radio)
    time.sleep(3.0)
    s1 = storage(radio)
    assert (as_int(s1["settings.saves"]), as_int(s1["settings.seq"])) == \
        (as_int(s0["settings.saves"]), as_int(s0["settings.seq"])) and s1["settings.dirty"] == "0", (s0, s1)
    here = as_int(v["zone_pos"])
    there = (here + 1) % as_int(v["zone_size"])
    radio.link.zone_pos(there)
    radio.wait_for(lambda c: c.get("zone_pos") == str(there), what="channel change")
    radio.link.zone_pos(here)
    radio.wait_for(lambda c: c.get("zone_pos") == str(here), what="channel change back")
    time.sleep(3.0)
    s2 = storage(radio)
    assert (as_int(s2["settings.saves"]), as_int(s2["settings.seq"])) == \
        (as_int(s0["settings.saves"]), as_int(s0["settings.seq"])) and s2["settings.dirty"] == "0", (s0, s2)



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


# ── the fast codeplug protocol as the reference: block CRCs (debuglink.md 3.20), a block read only where they differ ──
def fast(radio, job):
    """job(link) over the fast codeplug protocol, the debug link released meanwhile"""
    if "CPS_FAST" not in radio.features():
        skip("not_built", "built without CONFIG_CPS_FAST: the test checks the codeplug through it")
    with radio.released() as port:
        link = cps_fast.open_link(port=port, timeout=3.0)
        try:
            return job(link)
        finally:
            link.close()


def fast_sums(link, regions):
    """{block address: (CRC-32, blank)} of the blocks the regions touch, inside the codeplug's end"""
    end = link.info()["end"]
    return link.sums(cps_fast.blocks_of([(s, min(e, end)) for s, e in regions if s < end]))


def _in_block(regions, addr):
    """The parts of the regions inside the block at addr"""
    return [(max(s, addr), min(e, addr + cps_fast.BLOCK)) for s, e in regions
            if max(s, addr) < min(e, addr + cps_fast.BLOCK)]


def record_blocks(number):
    """The channel record's address and the fast protocol blocks that hold it"""
    _, rec = cps_client.channel_addr(number)
    return rec, cps_fast.blocks_of([(rec, rec + cps_client.CHANNEL_SIZE)])


def fast_before(link, number, regions=QDMR):
    """Before a write of channel number's record: the block CRCs of the regions, and the bytes of the record's
    blocks (one or two 4 KB blocks, in memory for the test)"""
    _, blocks = record_blocks(number)
    return fast_sums(link, regions), {a: link.read_block(a) for a in blocks}


def only_record_changed(link, before, number, want, regions=QDMR):
    """After a write of channel number's record: every block CRC in the regions is as before, except the record's
    blocks, which hold want's record bytes and before's everywhere else (the live VFO aside). before: fast_before's.
    Returns the blocks read."""
    sums, old = before
    rec, _ = record_blocks(number)
    end = rec + cps_client.CHANNEL_SIZE
    now = fast_sums(link, regions)
    moved = [a for a in now if now[a] != sums[a]]
    assert set(moved) <= set(old), f"blocks other than the record's changed: {[hex(a) for a in moved]}"
    for a in moved:
        got, exp = link.read_block(a), bytearray(old[a])
        lo, hi = max(rec, a), min(end, a + cps_fast.BLOCK)
        exp[lo - a:hi - a] = want[lo:hi]
        assert cps_client.same_but_vfo(got, exp, a), f"block {a:#x} differs outside the record or in it"
    return moved


def name_back(link, number, old, before):
    """The HIL channel's old name written back over the fast protocol, then every block CRC as before (before:
    fast_before's)"""
    rec, _ = record_blocks(number)
    img = link.read_image([(rec, rec + cps_client.CHANNEL_SIZE)])
    now = bytearray(img)
    cps_client.set_channel_name(img, number, old)
    if img != now:
        link.write_image(img, [(rec, rec + cps_client.CHANNEL_SIZE)], cache=now)
    after = fast_sums(link, QDMR)
    moved = [a for a in after if after[a] != before[0][a]]
    assert not moved, f"after the name went back, blocks differ from before: {[hex(a) for a in moved]}"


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
@pytest.mark.hil_channels("dmr")
def test_cps_write_dry_run(radio):
    """Radio only, nothing written: what test_cps_write_restore relies on. The HIL DMR channel's record read over CPS;
    the rename changes only that name's 16 bytes; writing the edit and writing the name back plan the same one
    sector, and the second plan applied after the first gives the read back."""
    radio.hil_channel("dmr")
    number = as_int(radio.core().get("channel_number"), 0)
    rec, _ = record_blocks(number)
    region = [(rec, rec + cps_client.CHANNEL_SIZE)]
    first = cps_session(radio, lambda c: c.read_image(region))
    ch = cps_client.decode_channel(first, number)
    assert ch and ch["name"] in hil_zone.SPEC_NAMES, f"channel {number} isn't the HIL zone's: {ch}"
    old = ch["name"]
    edited = bytearray(first)
    cps_client.set_channel_name(edited, number, "HIL renamed")
    changed = cps_client.compare(first, edited, region, skip=())
    assert changed and all(rec <= a < rec + 16 for a, _, _ in changed), f"the edit touches {changed}"
    write_plan = cps_client.plan_write(edited, region, base=first)
    back_plan = cps_client.plan_write(first, region, base=edited)
    assert len(write_plan) == 1 and write_plan == back_plan, (write_plan, back_plan)
    radio_after_write = cps_client.apply_plan(bytearray(first), edited, write_plan)
    assert not cps_client.compare(edited, radio_after_write, region, skip=()), "the write plan misses edited bytes"
    radio_after_back = cps_client.apply_plan(radio_after_write, first, back_plan)
    assert not cps_client.compare(first, radio_after_back, region, skip=()), "the rename-back plan misses bytes"
    print(f"dry run: channel {number} {old!r}: {len(changed)} bytes, sector {write_plan[0][0]:#x}; "
          f"CPS read {cps_client.CHANNEL_SIZE} bytes")


@pytest.mark.feature("cps_openfw")
@pytest.mark.codeplug_write
@pytest.mark.hil_channels("dmr")
def test_cps_write_restore(radio):
    """The HIL zone's DMR channel renamed over CPS (the one record written, then read back over CPS) and shown by the
    radio. The fast codeplug protocol's block CRCs, taken before, show that nothing else changed; it writes the old
    name back and checks every block is as before. Nothing of the user's is edited, so nothing is saved."""
    radio.hil_channel("dmr")
    number = as_int(radio.core().get("channel_number"), 0)
    rec, _ = record_blocks(number)
    region = [(rec, rec + cps_client.CHANNEL_SIZE)]
    before = fast(radio, lambda link: fast_before(link, number))
    t = time.monotonic()
    written = {}

    def rename(c):
        img = c.read_image(region)
        ch = cps_client.decode_channel(img, number)
        assert ch and ch["name"] in hil_zone.SPEC_NAMES, f"channel {number} isn't the HIL zone's: {ch}"
        edited = bytearray(img)
        cps_client.set_channel_name(edited, number, "HIL renamed")
        written["old"] = ch["name"]
        c.write_image(edited, region, reboot=False, base=img)    # write_sector reads the region back too
        back = c.read_image(region)
        d = cps_client.compare(edited, back, region)
        assert not d, f"read back differs at {[(hex(x), y, z) for x, y, z in d[:4]]}"
        return ch["name"], edited
    # From the write on, the name goes back whatever fails: a channel left renamed would stay outside the HIL zone
    try:
        old, edited = cps_session(radio, rename)
        t_cps = time.monotonic() - t
        new = cps_client.decode_channel(edited, number)["name"]
        radio.wait_for(lambda c: c.get("channel_name") == new, timeout=3.0, what="the radio shows the edit")
        moved = fast(radio, lambda link: only_record_changed(link, before, number, edited))
    finally:
        if "old" in written:
            fast(radio, lambda link: name_back(link, number, written["old"], before))
    radio.wait_for(lambda c: c.get("channel_name") == old, timeout=3.0, what="the radio shows the old name")
    s = storage(radio)
    assert as_int(s["cps.commits"]) >= 1 and as_int(s["storage.errors"]) == 0, s
    n = cps_client.CHANNEL_SIZE
    print(f"CPS: {n} bytes read, {n} written and read back, {n} read again, {t_cps:.1f} s; fast protocol: "
          f"{3 * len(before[0])} block CRCs, {len(before[1]) + len(moved)} blocks read, the name back")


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
