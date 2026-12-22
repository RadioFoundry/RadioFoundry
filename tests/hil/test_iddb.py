# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The DMR ID database on the radio: the text the radio shows for an ID (DL_CMD_IDDB, docs/spec/debuglink.md 3.23)
against the database's own records, read through the fast codeplug protocol (tools/cps_fast.py) and decoded by
tools/iddb_read.py from the specs (open-firmware-cps.md 7.5 format N, iddb-compact.md format C). A few of its blocks
are read (records from the start, middle and end; three record pages of format C).

The database the radio holds is the test data when it is in the format the test needs. When it isn't (or there is
none), the test skips, unless the run passes --allow-codeplug-write: then it writes the test ID list (600 made-up
records with IDs from 9000001, tools/iddb_write.py synthetic_records) in that format over the fast protocol, only the
blocks that differ, in the order of iddb-compact.md 4.3 (the header block erased first, written last), checks it as
above and leaves it. Nothing is backed up or put back: the radio keeps the test list until the user writes a
database again (the web editor). The writable flash and the image end are checked before any write."""
import pytest

from rfoundry_hil import skip
import cps_fast
import iddb_read
import iddb_write


def check_database(radio, want_format, pytestconfig):
    if "DMR" not in radio.features():
        skip("not_built", "built without CONFIG_DMR: no ID database")
    if "CPS_FAST" not in radio.features():
        skip("not_built", "built without CONFIG_CPS_FAST: the test reads the database through it")
    info = radio.link.iddb()
    held = f"{'a format ' + info['format'] if info['format'] else 'no'} ID database"
    write = info["format"] != want_format
    if write and not pytestconfig.getoption("--allow-codeplug-write"):
        skip("state", f"the radio holds {held}, this test needs format {want_format}: write one with the web editor, "
                      "or run with --allow-codeplug-write to write the test ID list (it stays on the radio)")
    with radio.released() as port:
        link = cps_fast.open_link(port=port, timeout=3.0)
        try:
            if not write:
                return lookups(link, want_format, info)
            fi = link.info()
            records = iddb_write.synthetic_records()
            encode = iddb_write.encode_n if want_format == "N" else iddb_write.encode_c
            synthetic = encode(records, flash_start=fi["flash_start"])
            if not fi["writable"]:
                skip("state", f"the radio holds {held} and its flash can't be written now (cps_fast INFO)")
            if not all(fi["flash_start"] <= a and a + cps_fast.BLOCK <= fi["end"] for a in synthetic):
                skip("state", f"the radio holds {held}; a synthetic format {want_format} database would reach past "
                              f"its image end {fi['end']:#x}")
            written = iddb_write.put(link, synthetic)
            got = link.iddb()
            assert got["format"] == want_format and got["records"] == len(records), \
                f"after writing {len(records)} test records in format {want_format} the radio says {got}"
            lookups(link, want_format, got, want=records)
            print(f"# the radio held {held}; now the test ID list in format {want_format}: {written} of "
                  f"{len(synthetic)} blocks written")
        finally:
            link.close()


def lookups(link, want_format, info, want=None):
    """Read the database's start, middle and end and look each record up on the radio, and IDs between them up as
    misses. want: the records written, to hold the whole database read back against"""
    blocks = {}

    def get(addr, n):
        out = b""
        while n:
            blk = addr & ~(cps_fast.BLOCK - 1)
            if blk not in blocks:
                blocks[blk] = link.read_block(blk)
            k = min(n, blk + cps_fast.BLOCK - addr)
            out += blocks[blk][addr - blk:addr - blk + k]
            addr, n = addr + k, n - k
        return out

    db = iddb_read.Database(get, flash_start=link.info()["flash_start"])
    assert db.format == want_format and db.count == info["records"], \
        f"read format {db.format} with {db.count} records; the radio says {info}"
    runs = db.sample()
    records = [r for run in runs for r in run]
    assert records, "no records read"
    bad = []
    for dmr_id, text in records:
        got = link.iddb(dmr_id)
        if not got["found"] or got["text"] != text[:48]:
            bad.append((dmr_id, text, got["text"]))
    # IDs between two records that follow each other in the database: in no record
    misses = [a + 1 for run in runs for (a, _), (b, _) in zip(run, run[1:]) if b - a > 1][:20]
    found = [i for i in misses if link.iddb(i)["found"]]
    if want is not None:
        assert db.records() == want, "the synthetic database read back differs from what was written"
    print(f"\n# format {want_format}: {info['records']} records, {len(records)} looked up, {len(misses)} misses, "
          f"{len(blocks)} blocks read")
    assert not bad, f"{len(bad)} of {len(records)} lookups differ: {bad[:3]}"
    assert not found, f"IDs in no record found: {found}"


@pytest.mark.feature("dmr_iddb")
def test_iddb_lookup_format_n(radio, pytestconfig):
    check_database(radio, "N", pytestconfig)


@pytest.mark.feature("iddb_compact")
def test_iddb_lookup_format_c(radio, pytestconfig):
    if "IDDB_COMPACT" not in radio.features():
        skip("not_built", "built without CONFIG_IDDB_COMPACT")
    check_database(radio, "C", pytestconfig)


def radioid_records(path):
    """RadioID's user.csv as (id, text) records, each text as the web editor's default template: callsign, first name,
    city and state"""
    import csv
    with open(path, encoding="utf-8", errors="replace", newline="") as f:
        return [(int(r["RADIO_ID"]), " ".join(r[k].strip() for k in ("CALLSIGN", "FIRST_NAME", "CITY", "STATE")
                                             if (r.get(k) or "").strip()))
                for r in csv.DictReader(f) if (r.get("RADIO_ID") or "").isdigit()]


def room_blocks(link):
    """cps_fast INFO, and the database's room as block addresses in order: area 1, then area 2 up to the image end"""
    fi = link.info()
    area1 = iddb_write.header_addr(fi["flash_start"])
    area2 = fi["flash_start"] + iddb_read.AREA2_OFF
    room = list(range(area1, area1 + iddb_read.AREA1_SIZE, cps_fast.BLOCK))
    room += list(range(area2, fi["end"], cps_fast.BLOCK))
    return fi, room


def write_room(link, blocks, check=None):
    """Write blocks (only those that differ), read them all back, run check(). Nothing is backed up: the room keeps
    what was written. Prints the times"""
    import gc
    import time
    # A full collection walks every block here: on a small host with these swapped out, seconds with no request,
    # past the radio's 10 s session time-out. They live to the end: out of the collector
    gc.collect()
    gc.freeze()
    try:
        t = time.monotonic()
        written = iddb_write.put(link, blocks)
        t_write = time.monotonic() - t
        t = time.monotonic()
        bad = iddb_write.differ(link, blocks)
        print(f"# {written} of {len(blocks)} blocks written in {t_write:.0f} s, all read back in "
              f"{time.monotonic() - t:.0f} s")
        assert not bad, f"{len(bad)} blocks read back differ, the first {[hex(a) for a in bad[:8]]}"
        if check:
            check()
    finally:
        gc.unfreeze()


def leave_test_list(link, fi, room, extra=()):
    """The test ID list in format C written over the room, the blocks in extra not part of it erased (0xFF), and
    looked up: the room ends as a valid database of the test list. Returns its records"""
    records = iddb_write.synthetic_records()
    blocks = dict(iddb_write.encode_c(records, flash_start=fi["flash_start"]))
    for a in extra:
        blocks.setdefault(a, cps_fast.BLANK)
    write_room(link, blocks)
    got = link.iddb()
    assert got["format"] == "C" and got["records"] == len(records), got
    lookups(link, "C", got, want=records)
    return records


def room_edges(fi, room):
    """The room's blocks a quick test writes: area 1's first (the header) and last, area 2's first, either side of
    the image's first MB (where a board may map a NAND range in), a block inside a 128 KB NAND block in the room's
    middle (its neighbors moved inside the chip), and the room's last two"""
    edge = fi["flash_start"] + 0x100000
    mid = room[len(room) // 2]
    mid = (mid & ~0x1FFFF) + 0x10000
    want = {room[0], room[iddb_read.AREA1_SIZE // cps_fast.BLOCK - 1], room[iddb_read.AREA1_SIZE // cps_fast.BLOCK],
            edge - cps_fast.BLOCK, edge, mid, room[-2], room[-1]}
    return sorted(a for a in want if a in set(room))


@pytest.mark.feature("iddb_compact")
def test_iddb_room_edges(radio, pytestconfig):
    """The database room's edges written with pseudorandom bytes and read back (room_edges: 8 blocks, seconds). What
    the room's size rests on, quickly: its end (cps_fast INFO) is really there, and a NAND range mapped in reads back
    what was written, a block written alone too. Then the test ID list in format C goes over the room's start and the
    other edge blocks are erased, so the radio ends with the test list (nothing is backed up or put back). The whole
    room: test_iddb_whole_room (--iddb-whole-room). Needs --allow-codeplug-write"""
    if "IDDB_COMPACT" not in radio.features() or "CPS_FAST" not in radio.features():
        skip("not_built", "built without CONFIG_IDDB_COMPACT or CONFIG_CPS_FAST")
    if not pytestconfig.getoption("--allow-codeplug-write"):
        skip("state", "writes the database room's edges and leaves the test ID list: run with --allow-codeplug-write")
    import random
    with radio.released() as port:
        link = cps_fast.open_link(port=port, timeout=5.0)
        try:
            fi, room = room_blocks(link)
            if not fi["writable"]:
                skip("state", "the radio's flash can't be written now (cps_fast INFO)")
            rnd = random.Random(578)
            blocks = {a: rnd.randbytes(cps_fast.BLOCK) for a in room_edges(fi, room)}
            print(f"\n# room {len(room) * cps_fast.BLOCK / 2**20:.1f} MB, end {fi['end']:#x}: blocks "
                  f"{[hex(a) for a in blocks]}")
            write_room(link, blocks)
            leave_test_list(link, fi, room, extra=blocks)
        finally:
            link.close()


@pytest.mark.feature("iddb_compact")
def test_iddb_whole_room(radio, pytestconfig):
    """The database's whole room, area 1 and area 2 up to the image end (cps_fast INFO), written and read back: a
    synthetic format C database the size of RadioID's list (or the room), or RadioID's own list (--iddb-users), and
    the blocks past its end with pseudorandom bytes. Then the lookups above (the database's start, middle and end).
    The radio keeps that database (nothing is backed up or put back). Long (a 24.5 MB room: about an hour), so only
    with --iddb-whole-room, and --allow-codeplug-write"""
    if "IDDB_COMPACT" not in radio.features() or "CPS_FAST" not in radio.features():
        skip("not_built", "built without CONFIG_IDDB_COMPACT or CONFIG_CPS_FAST")
    if not pytestconfig.getoption("--iddb-whole-room"):
        skip("state", "long: run with --iddb-whole-room (test_iddb_room_edges covers the room's edges quickly)")
    if not pytestconfig.getoption("--allow-codeplug-write"):
        skip("state", "writes the whole database room and leaves it: run with --allow-codeplug-write")
    import random
    with radio.released() as port:
        link = cps_fast.open_link(port=port, timeout=5.0)
        try:
            fi, room = room_blocks(link)
            if not fi["writable"]:
                skip("state", "the radio's flash can't be written now (cps_fast INFO)")
            # as many records as RadioID's whole list (about 2 MB in format C), fewer where the room is smaller. A
            # database filling 16 MB would take the bench's small host most of an hour to encode; the pseudorandom
            # blocks after it cover the rest of the room
            users = pytestconfig.getoption("--iddb-users")
            n = 300000
            while users:
                records = radioid_records(users)
                db = iddb_write.encode_c(records, flash_start=fi["flash_start"])
                if len(db) > len(room) - 2:
                    skip("state", f"{users}: {len(records)} records take {len(db)} blocks, the room {len(room)}")
                break
            while not users:
                records = iddb_write.synthetic_records(n, 1, 9)
                db = iddb_write.encode_c(records, flash_start=fi["flash_start"])
                if len(db) <= len(room) - 2:
                    break
                n = n * len(room) // len(db) * 9 // 10
            outside = sorted(set(db) - set(room))
            assert not outside, f"the database's blocks outside its room: {[hex(a) for a in outside[:8]]}"
            rnd = random.Random(578)
            blocks = dict(db)
            pad = [a for a in room if a not in blocks]
            for a in pad:
                blocks[a] = rnd.randbytes(cps_fast.BLOCK)
            print(f"\n# room {len(room) * cps_fast.BLOCK / 2**20:.1f} MB ({len(room)} blocks, end {fi['end']:#x}): "
                  f"{len(records)} records in {len(db)} blocks, {len(pad)} blocks pseudorandom")

            def check():
                got = link.iddb()
                kept = iddb_write.prepare(records, iddb_write.TEXT_MAX)     # as encode_c keeps them: sorted, cut
                assert got["format"] == "C" and got["records"] == len(kept), \
                    f"after writing {len(kept)} records in format C the radio says {got}"
                lookups(link, "C", got)
                last_id, last_text = kept[-1]
                last = link.iddb(last_id)
                assert last["found"] and last["text"] == last_text[:48], f"the last record {last_id}: {last}"

            write_room(link, blocks, check)
        finally:
            link.close()
