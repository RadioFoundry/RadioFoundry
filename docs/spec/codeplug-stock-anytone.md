<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# Stock AnyTone codeplugs

The AnyTone radios with SPI NAND keep their codeplug in tables of their own across the NAND.
RadioFoundry keeps its own codeplug in its own NAND blocks and can't read these tables once it runs. The web flasher
therefore reads them before the install, through the radio's PC mode, and writes the converted codeplug
through RadioFoundry's CPS afterwards ([web-flasher.md](../dev/web-flasher.md), "Channels after an install"). Which
radios have this layout: [feature-matrix.md](../feature-matrix.md) and each radio's hardware page.

The tables, their bitmaps, and the block pair rule are checked against the codeplug of one radio; section 5 lists what
is not. (I) marks an inferred value.

Code: `site/static/js/codeplug/stock_anytone.js` (the tables), `site/static/js/flasher/anytone.js` (`AnytoneProgram`,
the PC mode), `site/static/js/flasher/migrate.js` (`readAnytone`, `convertAnytone`), `tools/rfoundry/rfoundry/anytone.py`
(`Program`); tests in `site/tests/stock_anytone.test.mjs`, `site/tests/anytone.test.mjs` and
`tools/rfoundry/tests/test_anytone.py`.

## 1. PC mode

The radio answers on its USB serial port while it runs its original firmware normally (not in the update mode).

| Frame | Answer |
|---|---|
| `PROGRAM` | `51 58 06` ("QX", ACK): the PC mode, shown on the screen |
| `R`, address (4 bytes, big-endian), count (1 byte) | `W`, address, count, the data, the 8-bit sum of address, count and data, `06` |
| `END` | `51 58 06`, then the radio restarts |

Reads ask for 16 bytes at most. A malformed answer, one for another
address or a bad sum is asked again, three times in all. Addresses are NAND byte addresses. A read goes
through the radio's bad block remap and picks the current block of a pair itself (section 2).

## 2. Block pairs

Each table sits in a pair of 128 KB blocks at X and X + 0x20000. The last 16 bytes of a block carry its markers:

| Offset in the block | Bytes | Meaning |
|---|---|---|
| 0x1FFF4 | `22 33 44 55` | a copy under way |
| 0x1FFF8 | `AA AA 55 55` | obsolete |
| 0x1FFFC | `55 55 AA AA` | valid |

The first block is current when it is valid and not obsolete; otherwise the second is. An erased pair reads as its
second block. The PC mode's `R` applies the rule: a read in a block that isn't current returns the bytes 0x20000
further on. The reader therefore asks for addresses in the pair's first block and never reads the markers. A read
must stay inside one 128 KB block, and an address in the second block of a pair returns the wrong data unless that
block is current itself.

## 3. Tables

| Table | Pair (X) | Record | Count |
|---|---|---|---|
| Channels | 0x00800000 + (n / 128) x 0x40000 | 128 bytes in two halves: bytes 0-63 at n % 128 x 64, bytes 64-127 at 0x2000 + n % 128 x 64 | 4000 |
| Zone names | 0x02540000 | 32 bytes, the name at 0 | 250 |
| Zone members | 0x01000000 | 0x200 bytes: 250 channel numbers (u16 LE), 0xFFFF empty, gaps allowed | 250 |
| Radio IDs | 0x02580000 | 32 bytes: the ID in 8 BCD digits (big-endian) at 0, the name at 5 | 250 |
| RX group lists | 0x02980000 | 0x200 bytes: 64 contact numbers (u32 LE), the first at or above 0x4E20 ends it; the name at 0x100 | 250 |
| Contacts | 0x02680000 + (n / 1000) x 0x40000 | 100 bytes at n % 1000 x 100 | 10000 |
| Scan lists | 0x01080000 + (n / 16) x 0x40000 | 0xB6 bytes at n % 16 x 0x200: the name at 0x0F, 50 channel numbers at 0x20 | 250 |

Names are 17 bytes, NUL ended, in GBK. The reader decodes them; a name with control bytes or invalid GBK reads as no
name and gets a default. A character a RadioFoundry name can't hold (Greek, Cyrillic) becomes "?"; a name with no other
letter or digit gets a default too. Half a character at the end of a name is dropped.

The scan list's 50 channel numbers are u16 LE at 0x20-0x83; 0xFFFF is empty and gaps are allowed. The bytes before the
name hold the list's priority channels (u16 LE at 0x02 and 0x04), its times, and its modes, which are not converted.
Nothing after 0x83 is used.

The reader takes every channel, RX group list, contact, and scan list the bitmaps say exists, up to what RadioFoundry
holds (1024 channels, 76 RX group lists, 1024 contacts): the ones a zone refers to first, then a scan list's, a
channel's, and the rest in number order. A radio ID is read when a channel uses it. An erased radio has every zone's
bit set and no zone name written (0xFF); the reader then stops at the zone names. The RX group lists have a block of
their own, so a list without a name and without contacts doesn't count as one.

### 3.3 Bitmaps

Which records exist, one bit each, least significant bit first:

| Bitmap | Address | Bytes | A set bit |
|---|---|---|---|
| Zones | 0x024C1300 | 32 (250 bits) | the zone exists |
| Radio IDs | 0x024C1320 | 32 | the ID exists |
| Scan lists | 0x024C1340 | 32 | the list exists |
| Hidden zones | 0x024C1360 | 32 | the zone is hidden |
| Channels | 0x024C1500 | 500 | the channel exists |
| RX group lists | 0x025C0B10 | 32 | the list exists |
| Contacts | 0x02640000 | 1250 | the contact is **free** (clear = in use) |

The radio drops a channel's reference to a list or contact that doesn't exist; the reader does the same. An erased
radio has every bit set, so a zone also needs a written name (the first byte is not 0xFF).

### 3.1 Channel (the first half)

| Offset | Field |
|---|---|
| 0-3 | RX frequency, 8 BCD digits, most significant first, 10 Hz units |
| 4-7 | TX offset, the same |
| 8 | bits 1-0 type (0 analog, 1 digital, 2 analog and digital, transmitting analog, 3 digital and analog, transmitting digital); 3-2 power (0 low, 1 mid, 2 high, 3 turbo); 5-4 bandwidth, 0 narrow, nonzero wide (12.5 / 25 kHz (I)), analog only; 7-6 offset direction (0 none, 1 up, 2 down) |
| 9 | bits 1-0 RX tone type, 3-2 TX tone type (0 none, 1 CTCSS, 2 DCS); 4 reverse (section 4); 5 TX prohibited, whatever the other bits; 7 talkaround (TX on the RX frequency with the RX tone) |
| 0x0A / 0x0B | TX / RX CTCSS index into the 51 standard tones (62.5-254.1 Hz); 0x33 is the channel's own tone |
| 0x0C / 0x0E | TX / RX DCS, u16 LE: the low 9 bits, 3 per octal digit (D023 = 0x013); bit 9 inverted |
| 0x10 | the channel's own CTCSS tone, u16 LE, 0.1 Hz |
| 0x14 | TX contact number, u32 LE |
| 0x18 | radio ID number |
| 0x1B | scan list number, 0xFF none (I) |
| 0x1C | RX group list number, 0xFF none |
| 0x20 | color code |
| 0x21 | bit 0: time slot 2 (the order TS1 = 0 from the menu (I)) |
| 0x23 | name |

### 3.2 Contact

| Offset | Field |
|---|---|
| 0 | call type: 0 private, 1 group, 2 all call |
| 1 | name |
| 0x13, 0x28, 0x31, 0x42, 0x53 | further text fields (16, 8, 16, 16, 16 bytes) |
| 0x27 | a flag, not known |
| 0x23-0x26 | DMR ID, 8 BCD digits, most significant first |

## 4. Conversion

`importAnytone` fills the editing model as the TYT conversion does ([codeplug-stock-tyt.md](codeplug-stock-tyt.md) 4),
with the same limits and notes:

| Stock | RadioFoundry |
|---|---|
| A channel in a zone | a channel; one named in two zones is one channel in both |
| Type 2 / 3 | FM / DMR, the mode it transmits in (note `mixed_mode`) |
| Power low, mid, high, turbo | Low, Mid, High, High |
| TX prohibited | RX only |
| Offset direction | the TX frequency; a channel whose RX or TX frequency isn't between 0 and 1 GHz is dropped (note `bad_frequency`) |
| Talkaround | the RX frequency and tone for TX too, on every type; with no RX tone, no TX tone. The channel's own TX frequency and tone are dropped (note `talkaround` when they differ) |
| Reverse | types 0 and 2: the RX and TX frequencies and tones swapped (note `reverse` when they differ); types 1 and 3, or with talkaround on: nothing |
| The radio ID most digital channels use | the radio's DMR ID and name |
| A channel's other radio ID | the channel's own DMR ID |
| A scan list | a zone of that name with the list's channels (note `scan_zones`): RadioFoundry scans a zone's channels |
| A scan list with exactly the same channels as a zone, in any order | left out (note `scan_repeats`) |
| A hidden zone | an ordinary zone (note `zone_hidden`): RadioFoundry has no hidden zones |
| A channel in no zone | a channel, in a zone called Other; the zones are numbered (Other 2, Other 3) when a zone already has that name or there are more than 80 (note `unzoned`) |
| A zone of more than 80 channels | zones of up to 80, the later ones numbered (note `zone_split`) |
| A contact or RX group list no channel uses | kept, up to the limits above (notes `too_many_contacts`, `too_many_rxLists`) |
| A private or group contact whose ID is not 1 to 16777215 | left out (note `contact_id`) |
| A name in GBK | the text, cut to the 16 bytes the field holds (Chinese takes three) |

A zone name is never used twice: a second one is numbered, with a number none of the radio's own zones has. Past 68
zones some are left out (note `too_many_zones`): first the scan lists, then Other, then the later parts of split zones,
and the radio's own zones last. The other notes count only what was kept.

## 5. Open

- Which radio ID is the default; the reader takes the one most digital channels use.
- Bandwidth values 2 and 3; the squelch level and the channel's remaining bytes.
- One radio's codeplug was checked: other radios with this layout, Chinese names, and more than 60 channels were not.
- The radio ID bitmap is not read.
