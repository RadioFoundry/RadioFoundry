# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The HIL zone (README.md, "The HIL zone"): the channels the tests about stored channels need, kept in the radio's
codeplug as a zone named HIL and channels named "HIL ...", written once and reused by every later run.

At the session's first such test the harness reads the codeplug's channel and zone records over the fast codeplug
protocol (docs/spec/cps-fast.md, tools/cps_fast.py), checks that the HIL zone holds what the run's tests declared
(@pytest.mark.hil_channels), and writes only the blocks it had to change: nothing at all when an earlier run left
everything in place. It never touches another zone or a channel not named "HIL ...". The record formats are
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
BANKS = CHANNELS // cps_client.CHANNELS_PER_BANK
# What the plan reads and writes: the channel banks (bitmaps and records) and the zone table
REGIONS = sorted([(cps_client.ZONE_BITMAP, cps_client.ZONE_DATA + ZONE_SLOTS * 0xB0)] +
                 [(b, b + 16 + cps_client.CHANNELS_PER_BANK * cps_client.CHANNEL_SIZE)
                  for b in (cps_client.channel_addr(1 + k * cps_client.CHANNELS_PER_BANK)[0] for k in range(BANKS))])


def specs(getoption):
    """{name: spec or the reason it can't be made} for every HIL channel a test may declare, from the run's options
    (getoption: pytest's). A spec is (channel name, RX Hz, TX Hz, DMR, color code, receive only, FM RX tone: the
    codeplug's 16-bit word, 0 none)."""
    def mhz(opt):
        v = getoption(opt)
        return None if v is None else round(float(v) * 1e6)
    dmr, fm, cc = mhz("--dmr-freq"), mhz("--fm-mhz"), getoption("--dmr-cc")
    cc = 1 if cc is None else int(cc)
    out = {}
    out["dmr"] = ("HIL DMR", dmr, dmr, True, cc, False, 0) if dmr else "needs --dmr-freq"
    out["fm"] = ("HIL FM", fm, fm, False, 0, False, 0) if fm else "needs --fm-mhz"
    # FM with a receive tone (233.6 Hz CTCSS) on the DMR test channel, receive only
    out["fm_tone"] = ("HIL FM tone", dmr, dmr, False, 0, True, 0x2336) if dmr else "needs --dmr-freq"
    # Another frequency in the same zone (scan, dual watch): 100 kHz under the DMR test channel, receive only, so
    # nothing can key there
    out["watch"] = ("HIL watch", dmr - 100000, dmr - 100000, False, 0, True, 0) if dmr else "needs --dmr-freq"
    out["dmr_duplex"] = "needs --outbound-mhz and --split-tx-mhz"
    rx, tx = mhz("--outbound-mhz"), mhz("--split-tx-mhz")
    if rx and tx:
        out["dmr_duplex"] = ("HIL DMR duplex", rx, tx, True, cc, False, 0)
    return out


def record(spec):
    """The 56-byte channel record of a spec (cps_client's layout: no contact, so talk target group 9; slot 1; 12.5 kHz;
    the radio's power; no TX tone)"""
    name, rx, tx, dmr, cc, rx_only, rx_tone = spec
    r = cps_client._channel_record(name, rx, tx, dmr, cc=cc, ts=1)
    if rx_only:
        r[0x33] |= FLAG_RX_ONLY
    if rx_tone:
        r[cps_client.CH_RX_TONE:cps_client.CH_RX_TONE + 2] = rx_tone.to_bytes(2, "little")
    return r


def _used(img, n):
    """In use as the radio counts it: the bank bitmap's bit set and valid RX and TX frequencies (codeplug.c; an
    erased bank reads all ones)"""
    bitmap, _ = cps_client.channel_addr(n)
    i = (n - 1) % cps_client.CHANNELS_PER_BANK
    if not img[bitmap + i // 8] & (1 << (i % 8)):
        return False
    ch = cps_client.decode_channel(img, n)
    return bool(ch["rx_hz"] and ch["tx_hz"])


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


def zone_index(img, slot):
    """The zone's index on the radio (the debug link's zone op): its place among the zones in use, in slot order"""
    return sum(1 for s in range(slot) if _zone_used(img, s))


class PlanError(Exception):
    """The codeplug can't take the HIL zone (the test skips with this reason)"""


def plan(img, wanted, end=None):
    """Edit img so the HIL zone holds the channels wanted ({key: spec}). Returns (zone slot, {key: position in the
    zone}). A channel named as a spec is reused, its record rewritten when it differs (an option changed since);
    otherwise the highest free channel number is taken. The HIL zone keeps the HIL channels it holds (another run's
    selection) and gets the missing ones appended, so runs of different tests don't rewrite it back and forth. The
    zone is the slot named HIL, else the slot after the last zone in use (the user's zones keep their numbers).
    end: the codeplug's end (INFO); a channel record past it isn't taken. Nothing else changes."""
    if not any(_zone_used(img, s) for s in range(ZONE_SLOTS)):
        raise PlanError("the codeplug has no zones: a HIL zone would hide the radio's All channels list")
    layout = img[0x806F]
    per, size = _zone_size(img)
    names = {}
    for n in range(1, CHANNELS + 1):
        if _used(img, n):
            ch = cps_client.decode_channel(img, n)
            if ch and ch["name"].startswith("HIL "):
                names.setdefault(ch["name"], n)
    slot = next((s for s in range(ZONE_SLOTS) if _zone_used(img, s) and _zone_name(img, s) == ZONE_NAME), None)
    members = []
    if slot is not None:
        a = cps_client.ZONE_DATA + slot * size + 16
        for k in range(per):
            n = int.from_bytes(img[a + 2 * k:a + 2 * k + 2], "little")
            if n in (0, 0xFFFF):
                break
            if 1 <= n <= CHANNELS and _used(img, n) and n in names.values():
                members.append(n)
    else:
        # After the last zone in use, so no zone of the user's changes its index (the radio's zone numbers)
        last = max(s for s in range(ZONE_SLOTS) if _zone_used(img, s))
        slot = next((s for s in range(last + 1, ZONE_SLOTS)), None)
        if slot is None:
            raise PlanError("no free zone slot after the codeplug's last zone")
    def stored(n):
        bitmap, a = cps_client.channel_addr(n)
        return end is None or max(bitmap + 16, a + cps_client.CHANNEL_SIZE) <= end
    free = (n for n in range(CHANNELS, 0, -1) if stored(n) and not _used(img, n))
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
    """A channel record an edit may change: named "HIL ..." (the HIL zone's, or a scratch one the edit adds in a free
    record), or free before and after"""
    if _used(before, n):
        return cps_client.decode_channel(before, n)["name"].startswith("HIL ")
    return not _used(after, n) or cps_client.decode_channel(after, n)["name"].startswith("HIL ")


def owned_zone(before, after, slot):
    """A zone record an edit may change: a zone named "HIL ..." (the HIL zone, or a scratch one in a free slot)"""
    if _zone_used(before, slot):
        return _zone_name(before, slot).startswith(ZONE_NAME)
    return not _zone_used(after, slot) or _zone_name(after, slot).startswith(ZONE_NAME)


def scratch_zone(img, name, records):
    """img with a scratch zone of new channels for one test, edited under Radio.hil_edit: records ([(name, 56-byte
    record)], names "HIL ...") in free channel records below the HIL zone's channels (inside the codeplug's end, as
    those are), and a zone name ("HIL ...") holding them in order, in the slot after the last zone in use (no zone of
    the user's changes its index). Returns (zone slot, [channel numbers])."""
    assert name.startswith(ZONE_NAME + " ") and all(n.startswith("HIL ") for n, _ in records), "not a HIL name"
    hil = [n for n in range(1, CHANNELS + 1)
           if _used(img, n) and cps_client.decode_channel(img, n)["name"].startswith("HIL ")]
    if not hil:
        raise PlanError("no HIL zone: the scratch channels go below its channels")
    free = [n for n in range(min(hil) - 1, 0, -1) if not _used(img, n)][:len(records)]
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
    """img without what a test stopped in the middle of Radio.hil_edit left: scratch zones named "HIL ..." (not the
    HIL zone) and channels named "HIL ..." that the HIL zone doesn't hold are freed, and the tags of the HIL zone's
    channels leave a valid settings area (its channels have none). Returns what it removed, for the log."""
    removed = []
    lo, hi = cps_client.SETTINGS_AREA
    members = set()
    for slot in range(ZONE_SLOTS):
        if not _zone_used(img, slot):
            continue
        name = _zone_name(img, slot)
        if name == ZONE_NAME:
            members |= set(next(m for s, _, m in cps_client.zones(img) if s == slot))
        elif name.startswith(ZONE_NAME + " "):
            img[cps_client.ZONE_BITMAP + slot // 8] &= ~(1 << (slot % 8)) & 0xFF
            removed.append(f"zone {name!r}")
    hil = []
    for n in range(1, CHANNELS + 1):
        if _used(img, n) and cps_client.decode_channel(img, n)["name"].startswith("HIL "):
            if n in members:
                hil.append(n)
            else:
                bitmap, _ = cps_client.channel_addr(n)
                i = (n - 1) % cps_client.CHANNELS_PER_BANK
                img[bitmap + i // 8] &= ~(1 << (i % 8)) & 0xFF
                removed.append(f"channel {n}")
    if len(img) >= hi and cps_client.area_state(img[lo:hi]) == "valid":
        entries = area_entries(img[lo:hi])
        tags = [k for k in entries if k - KEY_CH_TAG + 1 in hil]
        if tags:
            for k in tags:
                del entries[k]
            img[lo:hi] = area_build(img[lo:hi], entries)
            removed += [f"tag of channel {k - KEY_CH_TAG + 1}" for k in tags]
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
    radio itself changed since"""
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
    return out
