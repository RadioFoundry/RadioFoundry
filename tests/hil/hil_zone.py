# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The HIL zone (README.md, "The HIL zone"): the channels the tests about stored channels need, kept in the radio's
codeplug as a zone named HIL and channels named as its specs, written once and reused by every later run.

At the session's first such test the harness reads the codeplug's channel and zone records over the fast codeplug
protocol (docs/spec/cps-fast.md, tools/cps_fast.py), checks that the HIL zone holds what the run's tests declared
(@pytest.mark.hil_channels), and writes only the blocks it had to change: nothing at all when an earlier run left
everything in place. It never touches a zone, channel or system not named by the harness (HARNESS_CHANNELS and the
other name lists below, matched exactly: a user's "HIL North" stays the user's). The record formats are
tools/cps_client.py's (open-firmware-cps.md 7.3): no second codeplug parser.

No serial imports here beyond the tools': the planning (plan, zone_index) is plain bytes, so the host tests run it."""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "tools"))
import cps_client  # noqa: E402

ZONE_NAME = "HIL"
ZONE_SLOTS = 68                 # zone records (CODEPLUG_ZONES_MAX)
CHANNELS = 1024                 # channel records (CODEPLUG_CHANNELS_MAX)
FLAG_RX_ONLY = 0x04             # channel byte 0x33 (open-firmware-cps.md 7.3.3)
FLAGS_SCAN_SKIP = 0x30          # ... zone and all-channel scan skip
CH_SFR_B, SFRB_BAD_CRC_ON = 0x2A, 0x20     # Accept invalid CRC: bits 5-4 of channel byte 0x2A set to 2
SFRB_TONE_BURST = 0x40          # ... bit 6: the FM 1750 Hz burst at each PTT key-up
BANKS = CHANNELS // cps_client.CHANNELS_PER_BANK

# Every name the harness gives a channel, zone or system. Leftovers and the edit checks match these exactly, never the
# "HIL" prefix, so a user's own "HIL North" or "HILLTOP" is never taken for the harness's. A test that adds a
# scratch name declares it here (scratch_zone refuses any other).
SPEC_NAMES = ("HIL DMR", "HIL FM", "HIL FM tone", "HIL watch", "HIL DMR duplex", "HIL DMR bad CRC",
              "HIL off band", "HIL off band FM", "HIL off band TX", "HIL FM burst")   # specs()
# test_cps and test_net_services; test_roaming and the every mode scan; the tone scan; test_midcall;
# the scan bench (scan_bench.py)
SCRATCH_CHANNELS = ("HIL renamed", "HIL renamed 2", "HIL TFTP", "HIL TFTP 2", "HIL roam bench", "HIL roam other") \
    + tuple(f"HIL mix {m}" for m in ("FM", "DMR", "P25", "NXDN", "YSF")) + ("HIL scan tone", "HIL scan plain") \
    + tuple(f"HIL tune {m}" for m in ("RA", "RB", "RB2", "RZ", "DA", "DB", "FM", "PA", "PB", "NA", "NB", "YA", "YB")) \
    + tuple(f"HIL bench {k}" for k in range(1, 81))
HARNESS_CHANNELS = frozenset(SPEC_NAMES + SCRATCH_CHANNELS)
SCRATCH_ZONES = ("HIL roam", "HIL every mode", "HIL tone scan", "HIL tune", "HIL tune 2", "HIL scan bench")
# A zone share import of the HIL zone on a radio that has one gets " 2" ... " 99" (zone-share.md: a name no other
# zone has)
HARNESS_ZONES = frozenset((ZONE_NAME,) + SCRATCH_ZONES + tuple(f"{ZONE_NAME} {k}" for k in range(2, 100)))
HARNESS_SYSTEMS = frozenset({"HIL P25T"})       # test_p25's trunked system
KEY_SYSTEM, KEY_SYS_ENTRY = 0x0100, 0x0200      # codeplug-settings.md 3: systems 0-254, system entries 0-255
# Radio-wide records a test adds only where the codeplug has none (channel-modes.md 5.5), with a value the user's
# would hardly have: the NXDN unit ID test_nxdn writes. A leftover one goes only with a harness channel's tag of the
# same kind, so a user's record with that value stays.
HARNESS_RADIO_WIDE = {0x0A00 + 4: (4321).to_bytes(2, "little")}


def harness_channel(name):
    return name in HARNESS_CHANNELS


def harness_zone(name):
    return name in HARNESS_ZONES
# In no radio's bands: between the two ranges of the receivers that go furthest
OFF_BAND_HZ = 700000000
# What the plan reads and writes: the channel banks (bitmaps and records) and the zone table
REGIONS = sorted([(cps_client.ZONE_BITMAP, cps_client.ZONE_DATA + ZONE_SLOTS * 0xB0)] +
                 [(b, b + 16 + cps_client.CHANNELS_PER_BANK * cps_client.CHANNEL_SIZE)
                  for b in (cps_client.channel_addr(1 + k * cps_client.CHANNELS_PER_BANK)[0] for k in range(BANKS))])


def specs(getoption):
    """{name: spec or the reason it can't be made} for every HIL channel a test may declare, from the run's options
    (getoption: pytest's). A spec is (channel name, RX Hz, TX Hz, DMR, color code, receive only, FM RX tone: the
    codeplug's 16-bit word, 0 none, Accept invalid CRC; a ninth, where given: the FM tone burst at key-up)."""
    def mhz(opt):
        v = getoption(opt)
        return None if v is None else round(float(v) * 1e6)
    dmr, fm, cc = mhz("--dmr-freq"), mhz("--fm-mhz"), getoption("--dmr-cc")
    cc = 1 if cc is None else int(cc)
    out = {}
    out["dmr"] = (SPEC_NAMES[0], dmr, dmr, True, cc, False, 0, False) if dmr else "needs --dmr-freq"
    out["fm"] = (SPEC_NAMES[1], fm, fm, False, 0, False, 0, False) if fm else "needs --fm-mhz"
    # The FM test channel with the key-up tone burst: a stored channel's burst, which the VFO never sends
    out["fm_burst"] = (SPEC_NAMES[9], fm, fm, False, 0, False, 0, False, True) if fm else "needs --fm-mhz"
    # FM with a receive tone (233.6 Hz CTCSS) on the DMR test channel, receive only
    out["fm_tone"] = (SPEC_NAMES[2], dmr, dmr, False, 0, True, 0x2336, False) if dmr else "needs --dmr-freq"
    # Another frequency in the same zone (scan, dual watch): 100 kHz under the DMR test channel, receive only, so
    # nothing can key there
    out["watch"] = (SPEC_NAMES[3], dmr - 100000, dmr - 100000, False, 0, True, 0, False) if dmr else "needs --dmr-freq"
    # The DMR test channel with Accept invalid CRC, receive only and skipped by scan (a scan stop is for the DMR one)
    out["dmr_bad_crc"] = (SPEC_NAMES[5], dmr, dmr, True, cc, True, 0, True) if dmr else "needs --dmr-freq"
    # DMR and FM outside every radio's bands (radio-features.md 6.2.2), receive only
    out["off_band"] = (SPEC_NAMES[6], OFF_BAND_HZ, OFF_BAND_HZ, True, cc, True, 0, False)
    out["off_band_fm"] = (SPEC_NAMES[7], OFF_BAND_HZ, OFF_BAND_HZ, False, 0, True, 0, False)
    # ... and one that transmits on the DMR test channel, for the refusal: a radio that lacks it keys there
    out["off_band_tx"] = (SPEC_NAMES[8], OFF_BAND_HZ, dmr, True, cc, False, 0, False) if dmr else "needs --dmr-freq"
    out["dmr_duplex"] = "needs --outbound-mhz and --split-tx-mhz"
    rx, tx = mhz("--outbound-mhz"), mhz("--split-tx-mhz")
    if rx and tx:
        out["dmr_duplex"] = (SPEC_NAMES[4], rx, tx, True, cc, False, 0, False)
    return out


def record(spec):
    """The 56-byte channel record of a spec (cps_client's layout: no contact, so talk target group 9; slot 1; 12.5 kHz;
    the radio's power; no TX tone)"""
    name, rx, tx, dmr, cc, rx_only, rx_tone, bad_crc = spec[:8]
    burst = len(spec) > 8 and spec[8]
    r = cps_client._channel_record(name, rx, tx, dmr, cc=cc, ts=1)
    if rx_only:
        r[0x33] |= FLAG_RX_ONLY
    if rx_tone:
        r[cps_client.CH_RX_TONE:cps_client.CH_RX_TONE + 2] = rx_tone.to_bytes(2, "little")
    if bad_crc:
        r[CH_SFR_B] = r[CH_SFR_B] & ~0x30 | SFRB_BAD_CRC_ON
        r[0x33] |= FLAGS_SCAN_SKIP
    if burst:
        r[CH_SFR_B] = (0 if r[CH_SFR_B] == 0xFF else r[CH_SFR_B]) | SFRB_TONE_BURST     # 0xFF reads as unset
    return r


def _used(img, n):
    """In use as the radio counts it: the bank bitmap's bit set and valid RX and TX frequencies (codeplug.c; an
    erased bank reads all ones)"""
    bitmap, _ = cps_client.channel_addr(n)
    i = (n - 1) % cps_client.CHANNELS_PER_BANK
    if not img[bitmap + i // 8] & (1 << (i % 8)):
        return False
    ch = cps_client.decode_channel(img, n)
    return bool(ch and ch["rx_hz"] and ch["tx_hz"])


def _set_used(img, n):
    bitmap, _ = cps_client.channel_addr(n)
    i = (n - 1) % cps_client.CHANNELS_PER_BANK
    img[bitmap + i // 8] |= 1 << (i % 8)


def _zone_size(img):
    return (80, 0xB0) if img[0x806F] <= 4 else (16, 0x30)


def _zone_used(img, slot):
    """The radio counts a zone whose bit is set and whose first name byte is neither 0x00 nor 0xFF (codeplug.c)"""
    _, size = _zone_size(img)
    first = img[cps_client.ZONE_DATA + slot * size]
    return bool(img[cps_client.ZONE_BITMAP + slot // 8] & (1 << (slot % 8))) and first not in (0x00, 0xFF)


def _zone_name(img, slot):
    _, size = _zone_size(img)
    a = cps_client.ZONE_DATA + slot * size
    return bytes(img[a:a + 16]).split(b"\xff")[0].split(b"\0")[0].decode("ascii", "replace")


def _zone_list(img, slot):
    """The channel numbers zone slot lists, used or not (a stale entry too), up to its end"""
    per, size = _zone_size(img)
    a = cps_client.ZONE_DATA + slot * size + 16
    out = []
    for k in range(per):
        n = int.from_bytes(img[a + 2 * k:a + 2 * k + 2], "little")
        if n in (0, 0xFFFF):
            break
        out.append(n)
    return out


def _listed_by_user(img):
    """Every channel number a zone of the user's lists, even one whose record is free (a stale entry): never taken
    for a harness channel, which would turn up in that zone"""
    return {n for s in range(ZONE_SLOTS) if _zone_used(img, s) and not harness_zone(_zone_name(img, s))
            for n in _zone_list(img, s)}


def _free_channel(img, n):
    bitmap, _ = cps_client.channel_addr(n)
    i = (n - 1) % cps_client.CHANNELS_PER_BANK
    img[bitmap + i // 8] &= ~(1 << (i % 8)) & 0xFF


def zone_index(img, slot):
    """The zone's index on the radio (the debug link's zone op): its place among the zones in use, in slot order"""
    return sum(1 for s in range(slot) if _zone_used(img, s))


class PlanError(Exception):
    """The codeplug can't take the HIL zone (the test skips with this reason)"""


def plan(img, wanted, end=None):
    """Edit img so the HIL zone holds the channels wanted ({key: spec}). Returns (zone slot, {key: position in the
    zone}). A channel named as a spec is reused, its record rewritten when it differs (an option changed since);
    otherwise the highest free channel number that no zone of the user's lists is taken. The HIL zone keeps the spec
    channels it holds (another run's selection; any other is dropped) and gets the missing ones appended, so runs of
    different tests don't rewrite it back and forth. The zone is the slot named HIL, else the slot after the last
    zone in use (the user's zones keep their numbers). end: the codeplug's end (INFO); a channel record past it isn't
    taken. Nothing else changes."""
    if not any(_zone_used(img, s) for s in range(ZONE_SLOTS)):
        raise PlanError("the codeplug has no zones: a HIL zone would hide the radio's All channels list")
    layout = img[0x806F]
    per, size = _zone_size(img)
    names = {}
    for n in range(1, CHANNELS + 1):
        if _used(img, n):
            ch = cps_client.decode_channel(img, n)
            if ch and ch["name"] in SPEC_NAMES:
                names.setdefault(ch["name"], n)
    slot = next((s for s in range(ZONE_SLOTS) if _zone_used(img, s) and _zone_name(img, s) == ZONE_NAME), None)
    members = []
    if slot is not None:
        # Only channels named as a spec stay: one a test left renamed is dropped, not kept beside a new one
        members = [n for n in _zone_list(img, slot) if 1 <= n <= CHANNELS and n in names.values()]
    else:
        # After the last zone in use, so no zone of the user's changes its index (the radio's zone numbers)
        last = max(s for s in range(ZONE_SLOTS) if _zone_used(img, s))
        slot = next((s for s in range(last + 1, ZONE_SLOTS)), None)
        if slot is None:
            raise PlanError("no free zone slot after the codeplug's last zone")
    def stored(n):
        bitmap, a = cps_client.channel_addr(n)
        return end is None or max(bitmap + 16, a + cps_client.CHANNEL_SIZE) <= end
    listed = _listed_by_user(img)
    free = (n for n in range(CHANNELS, 0, -1) if stored(n) and not _used(img, n) and n not in listed)
    numbers = {}
    for key, spec in wanted.items():
        n = names.get(spec[0])
        if n is None:
            n = next(free, None)
            if n is None:
                raise PlanError("no free channel record")
            names[spec[0]] = n
        rec = record(spec)
        _, a = cps_client.channel_addr(n)
        if bytes(img[a:a + cps_client.CHANNEL_SIZE]) != bytes(rec):
            img[a:a + cps_client.CHANNEL_SIZE] = rec
        _set_used(img, n)
        numbers[key] = n
        if n not in members:
            members.append(n)
    if len(members) > per:
        raise PlanError(f"{len(members)} HIL channels, a zone holds {per}")
    a = cps_client.ZONE_DATA + slot * size
    zone = bytearray(img[a:a + size])
    zone[0:16] = ZONE_NAME.encode("ascii").ljust(16, b"\xff")
    raw = b"".join(n.to_bytes(2, "little") for n in members)
    zone[16:16 + len(raw)] = raw
    zone[16 + len(raw):size] = bytes(size - 16 - len(raw))      # the list ends at a 0
    img[a:a + size] = zone
    img[cps_client.ZONE_BITMAP + slot // 8] |= 1 << (slot % 8)
    if (img[0x806F] <= 4) != (layout <= 4):
        raise PlanError("the HIL zone would change the codeplug's zone layout")
    return slot, {k: members.index(n) for k, n in numbers.items()}


# --- Edits for one test (Radio.hil_edit): only the harness's own entries, put back by undo, never a backup ---

def owned_channel(before, after, n):
    """A channel record an edit may change: a harness channel (the HIL zone's, or a scratch one the edit adds in a
    free record), or free before and after"""
    if _used(before, n):
        return harness_channel(cps_client.decode_channel(before, n)["name"])
    return not _used(after, n) or harness_channel(cps_client.decode_channel(after, n)["name"])


def owned_zone(before, after, slot):
    """A zone record an edit may change: a harness zone (the HIL zone, or a scratch one in a free slot)"""
    if _zone_used(before, slot):
        return harness_zone(_zone_name(before, slot))
    return not _zone_used(after, slot) or harness_zone(_zone_name(after, slot))


def scratch_zone(img, name, records):
    """img with a scratch zone of new channels for one test, edited under Radio.hil_edit: records ([(name, 56-byte
    record)], names from SCRATCH_CHANNELS) in free channel records below the HIL zone's channels (inside the
    codeplug's end, as those are) that no zone of the user's lists, and a zone name (SCRATCH_ZONES) holding them in
    order, in the slot after the last zone in use (no zone of the user's changes its index). Returns (zone slot,
    [channel numbers])."""
    assert name in SCRATCH_ZONES and all(n in SCRATCH_CHANNELS for n, _ in records), \
        "not a declared scratch name (hil_zone.SCRATCH_ZONES, SCRATCH_CHANNELS)"
    hil = [n for n in range(1, CHANNELS + 1)
           if _used(img, n) and cps_client.decode_channel(img, n)["name"] in SPEC_NAMES]
    if not hil:
        raise PlanError("no HIL zone: the scratch channels go below its channels")
    listed = _listed_by_user(img)
    free = [n for n in range(min(hil) - 1, 0, -1) if not _used(img, n) and n not in listed][:len(records)]
    if len(free) < len(records):
        raise PlanError(f"the codeplug has no {len(records)} free channel records")
    per, size = _zone_size(img)
    if len(records) > per:
        raise PlanError(f"{len(records)} channels, a zone holds {per}")
    for n, (ch, rec) in zip(free, records):
        _, at = cps_client.channel_addr(n)
        img[at:at + cps_client.CHANNEL_SIZE] = rec
        cps_client.set_channel_name(img, n, ch)
        _set_used(img, n)
    last = max(z for z in range(ZONE_SLOTS) if _zone_used(img, z))
    if last + 1 >= ZONE_SLOTS:
        raise PlanError("no free zone slot after the codeplug's last zone")
    slot = last + 1
    base = cps_client.ZONE_DATA + slot * size
    rec = name.encode("ascii").ljust(16, b"\xff") + b"".join(n.to_bytes(2, "little") for n in free)
    img[base:base + size] = rec.ljust(size, b"\0")
    img[cps_client.ZONE_BITMAP + slot // 8] |= 1 << (slot % 8)
    return slot, free


def leftovers(img):
    """img without what a test stopped in the middle of Radio.hil_edit (or a zone share import) left, matched by the
    harness's names: harness zones other than the HIL zone and harness channels other than the HIL zone's spec ones
    are freed; in a valid settings area, the tags of the HIL zone's channels and of the freed ones, systems named in
    HARNESS_SYSTEMS with their entries, and a HARNESS_RADIO_WIDE record beside a harness tag of its kind go. Returns
    what it removed, for the log."""
    removed = []
    lo, hi = cps_client.SETTINGS_AREA
    members = set()
    for slot in range(ZONE_SLOTS):
        if not _zone_used(img, slot):
            continue
        name = _zone_name(img, slot)
        if name == ZONE_NAME:
            members |= set(_zone_list(img, slot))
        elif harness_zone(name):
            img[cps_client.ZONE_BITMAP + slot // 8] &= ~(1 << (slot % 8)) & 0xFF
            removed.append(f"zone {name!r}")
    tagged = []
    for n in range(1, CHANNELS + 1):
        if not _used(img, n):
            continue
        name = cps_client.decode_channel(img, n)["name"]
        if not harness_channel(name):
            continue
        tagged.append(n)
        if not (n in members and name in SPEC_NAMES):
            _free_channel(img, n)
            removed.append(f"channel {n}")
    if len(img) >= hi and cps_client.area_state(img[lo:hi]) == "valid":
        entries = area_entries(img[lo:hi])
        tags = [k for k in entries if k - KEY_CH_TAG + 1 in tagged]
        kinds = {entries[k][0] for k in tags if entries[k]}
        systems = [k for k, v in entries.items() if KEY_SYSTEM <= k < KEY_SYSTEM + 255 and len(v) >= 28
                   and v[12:28].split(b"\0")[0].decode("latin-1") in HARNESS_SYSTEMS]
        numbers = {k - KEY_SYSTEM for k in systems}
        sys_entries = [k for k, v in entries.items()
                       if KEY_SYS_ENTRY <= k < KEY_SYS_ENTRY + 256 and v and v[0] in numbers]
        wide = [k for k, v in HARNESS_RADIO_WIDE.items() if entries.get(k) == v and k - 0x0A00 in kinds]
        for k in tags + systems + sys_entries + wide:
            del entries[k]
        if tags or systems or wide:
            img[lo:hi] = area_build(img[lo:hi], entries)
        removed += [f"tag of channel {k - KEY_CH_TAG + 1}" for k in tags]
        removed += [f"system {k - KEY_SYSTEM}" for k in systems]
        removed += [f"system entry {k - KEY_SYS_ENTRY}" for k in sys_entries]
        removed += [f"radio-wide record {k:#06x}" for k in wide]
    return removed


def area_entries(area):
    """{key: value} of a valid settings area's entries (codeplug-settings.md 2), in their order"""
    b = bytes(area)
    hdr, n = b[5], int.from_bytes(b[6:8], "little")
    out, at = {}, 0
    while at < n:
        key = int.from_bytes(b[hdr + at:hdr + at + 2], "little")
        ln = int.from_bytes(b[hdr + at + 2:hdr + at + 4], "little")
        out[key] = b[hdr + at + 4:hdr + at + 4 + ln]
        at += 4 + ln
    return out


def area_build(area, entries):
    """area's header with entries ({key: value}) as its data: length and CRC updated, the rest erased"""
    import zlib
    b = bytes(area)
    hdr = b[5]
    data = b"".join(k.to_bytes(2, "little") + len(v).to_bytes(2, "little") + v for k, v in entries.items())
    head = bytearray(b[:hdr])
    head[6:8] = len(data).to_bytes(2, "little")
    head[8:12] = zlib.crc32(data).to_bytes(4, "little")
    out = bytes(head) + data
    if len(out) > len(b):
        raise PlanError("the settings area is full")
    return out + b"\xff" * (len(b) - len(out))


KEY_CH_TAG = 0x0400             # codeplug-settings.md 3: channel tags, 0x0400 + channel - 1


def _where(a):
    """("channel", n, bitmap?) / ("zone", slot, bitmap?) / None for an image address in the HIL regions"""
    for k in range(BANKS):
        bitmap, rec = cps_client.channel_addr(1 + k * cps_client.CHANNELS_PER_BANK)
        if bitmap <= a < bitmap + 16:
            return "channel", 1 + k * cps_client.CHANNELS_PER_BANK + (a - bitmap) * 8, True
        if rec <= a < rec + cps_client.CHANNELS_PER_BANK * cps_client.CHANNEL_SIZE:
            return "channel", 1 + k * cps_client.CHANNELS_PER_BANK + (a - rec) // cps_client.CHANNEL_SIZE, False
    if cps_client.ZONE_BITMAP <= a < cps_client.ZONE_DATA:
        return "zone", (a - cps_client.ZONE_BITMAP) * 8, True
    return None


def check_edit(before, after):
    """What an edit changes outside the harness's own entries (a list of problems, empty when none): bytes of a
    channel or zone of the user's, or a settings area entry other than a HIL channel's tag. A new entry (a key the
    area didn't hold) is the edit's own."""
    problems = []
    lo, hi = cps_client.SETTINGS_AREA
    _, size = _zone_size(before)
    for s, e in REGIONS:
        for a in range(s, e):
            diff = before[a] ^ after[a]
            if not diff:
                continue
            w = _where(a)
            if w is None and cps_client.ZONE_DATA <= a < cps_client.ZONE_DATA + ZONE_SLOTS * size:
                w = ("zone", (a - cps_client.ZONE_DATA) // size, False)
            if w is None:
                problems.append(f"{a:#x}: not a channel or zone record")
                continue
            kind, first, bitmap = w
            items = [first + i for i in range(8) if diff >> i & 1] if bitmap else [first]
            for x in items:
                ok = owned_channel(before, after, x) if kind == "channel" else owned_zone(before, after, x)
                if not ok:
                    problems.append(f"{a:#x}: {kind} {x} is the user's")
    if bytes(before[lo:hi]) != bytes(after[lo:hi]):
        if cps_client.area_state(before[lo:hi]) != "valid":
            problems.append("the settings area isn't valid: an edit there can't be undone")
        else:
            was, now = area_entries(before[lo:hi]), area_entries(after[lo:hi])
            for key, v in was.items():
                if now.get(key) != v:
                    n = key - KEY_CH_TAG + 1
                    if not (1 <= n <= CHANNELS and owned_channel(before, after, n)):
                        problems.append(f"settings area key {key:#06x} is the user's")
    return sorted(set(problems))


def undo(now, before, edited):
    """now (what the radio holds after the test) with the edit taken back: every bit the edit changed back to
    before's, and in the settings area the entries it added removed and those it changed restored, leaving what the
    radio itself changed since. An area left invalid (a write cut short) gets before's back whole."""
    out = bytearray(now)
    lo, hi = cps_client.SETTINGS_AREA
    for s, e in REGIONS:
        for a in range(s, e):
            mask = before[a] ^ edited[a]
            if mask:
                out[a] = (now[a] & ~mask & 0xFF) | (before[a] & mask)
    if bytes(before[lo:hi]) != bytes(edited[lo:hi]) and cps_client.area_state(now[lo:hi]) == "valid":
        was, mine, cur = area_entries(before[lo:hi]), area_entries(edited[lo:hi]), area_entries(now[lo:hi])
        for key in mine:
            if key not in was:
                cur.pop(key, None)
        for key, v in was.items():
            if mine.get(key) != v:
                cur[key] = v
        out[lo:hi] = area_build(now[lo:hi], cur)
    elif bytes(before[lo:hi]) != bytes(edited[lo:hi]) and len(now) >= hi:
        out[lo:hi] = before[lo:hi]
    return out
