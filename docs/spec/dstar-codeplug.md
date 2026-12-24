<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# D-STAR in the codeplug

The stored records of D-STAR DV channels, on the generic layer of [channel-modes.md](channel-modes.md). The radio
header the fields go into is [dstar.md](dstar.md) 3.1, the slow data message 3.5. The firmware's codec is
`core/dstar/dstar_codeplug.c` (`CONFIG_DSTAR`); the Codeplug Editor's is `site/static/js/codeplug/mode_dstar.js`. The
radio core runs a channel of kind 6 where the build has `CONFIG_DSTAR` and the board's air interface carries D-STAR
([dstar.md](dstar.md) 5); elsewhere it is parked ([channel-modes.md](channel-modes.md) 6).

| Id | Kind | System type |
|---|---|---|
| 6 | D-STAR DV (short name `DV`) | none: a D-STAR channel names no system |

## 1. Text fields

Every text field below is stored as it goes on air: ASCII, padded with spaces to its full length, not terminated.
Every reader cleans a field the same way, so a field is safe whatever its bytes:

| Stored byte | Read as |
|---|---|
| `0x00`, `0xFF` (a zeroed, erased or short record) | A space |
| `a`-`z` | Upper case, in a callsign field |
| Outside the field's characters | A space |

| Field | Characters |
|---|---|
| Callsign fields (UR, RPT1, RPT2, MY, suffix) | `A`-`Z`, `0`-`9`, space and `/` |
| Message | Printable ASCII, `0x20`-`0x7E`, both cases |

The callsign characters are the ones that callsigns and the gateway commands of 2.3 use. The firmware keeps every
other character out of a header it sends. A writer cleans a field the same way before storing it, and pads a field
shorter than its length with spaces.

## 2. Channel (kind 6)

The tag ([channel-modes.md](channel-modes.md) 2): no system (`0xFF`), no fallback. Flag bit 0, transmit allowed, is
set on a new channel, because D-STAR is an amateur mode the user transmits on. The base record rule still applies:
the base record is the safe stand-in (DMR, receive only, the channel's frequencies), written before the tag. Flag bits
4-7 are 0.

### 2.1 Parameter block

| Offset | Size | Field |
|---|---|---|
| 0 | 8 | UR: the station called. Blank (all spaces once cleaned) reads as `CQCQCQ  `. One letter and nothing else, in any place, reads as that letter in the eighth place after seven spaces (a gateway command, 2.3) |
| 8 | 8 | RPT1: the departure repeater. Blank on a direct channel |
| 16 | 8 | RPT2: the destination repeater (the gateway, to go beyond the repeater). Blank on a direct channel |
| 24 | 1 | Flags. Bit 0: via a repeater (clear: direct between radios). Bits 1-7 are reserved: written 0 by a new channel, kept as found on a rewrite. `0xFF` (an erased byte) reads as 0 |

A zeroed block, or none, is a direct channel calling CQ: UR `CQCQCQ  `, RPT1 and RPT2 blank, flags 0. A block shorter
than 25 octets reads its missing octets as zero. Later fields are appended after offset 24, and a reader that finds
octets there keeps them.

The base record carries:

| Record field | Use |
|---|---|
| Name, RX and TX frequency, power, TX time-out, scan skip | As any channel. A repeater's split is the record's RX and TX |
| Bandwidth | Not used: D-STAR runs at 12.5 kHz |
| Contact, RX group list, color code, timeslot, per-channel DMR ID | Kept, not read |
| Mode, receive only | DMR, receive only, always (the safe stand-in) |

### 2.2 The header the radio sends

At PTT the radio builds the radio header from the channel's block and the radio-wide record (3):
[dstar.md](dstar.md) 5.3 has the table. Two rules there change what a stored field means:

| Stored | Sent |
|---|---|
| RPT1 that names a repeater (not blank, not `DIRECT`) with flag bit 0 clear | Flag 1 still says via a repeater |
| RPT1 or RPT2 ending in a space and one letter before the eighth place (`Q1RP B`) | The letter in the eighth place (`Q1RP   B`) |

### 2.3 Gateway commands in UR

Amateur D-STAR gateways commonly take commands in the UR field ([dstar.md](dstar.md) 6). A channel may store one as
its UR, which then goes with every transmission on the channel: a reflector link such as `REF030CL`, or a one-letter
command (`U` unlink, `E` echo, `I` information).

A gateway reads all eight bytes, so a one-letter command must be in the eighth place: `I       ` is a call to a
station named I, which no gateway answers. No callsign is one character, so a reader and a writer both move a lone
letter there (2.1), whether the letter was typed alone or stored by a tool that trimmed the spaces in front of it.

The radio's own helpers send a command for a single transmission without changing the stored channel
([dstar.md](dstar.md) 6).

## 3. Radio-wide record (kind 6)

The station: who the radio is on D-STAR. Key `0x0A00` + 6 = `0x0A06` ([channel-modes.md](channel-modes.md) 5.5):

| Offset | Size | Field |
|---|---|---|
| 0 | 8 | MY: this radio's callsign (callsign characters, 1). Blank or absent: no callsign, and D-STAR doesn't transmit ([dstar.md](dstar.md) 5.2) |
| 8 | 4 | MY suffix. Blank: none (four spaces on air) |
| 12 | 20 | The slow data message (message characters, 1). Blank: no message is sent |

Absent, zeroed or short, every field that is missing reads blank. The callsign is never taken from the radio name or
the DMR settings. Later fields are appended after offset 31, and a reader that finds octets there keeps them.

The station is this record only: it is not in the settings store. A record written while the radio is on a D-STAR
channel takes effect at once, or at the end of a transmission in progress.

The Codeplug Editor and the radio (Settings > My radio) write no record while all three fields are blank, and remove
one that becomes so, unless it has octets past offset 31.

## 4. Writing from the radio

`dstar_chan_write` writes a channel's tag as a D-STAR channel, for the radio's own channel editor, as
[channel-modes.md](channel-modes.md) 2.4 gives: the caller writes the base record first as the safe stand-in under the
same name, then the tag of kind 6 with no system, transmit allowed from the channel, and the block. A cut between the
two leaves a harmless receive-only channel.

A tag of kind 6 already live at that number under that name keeps what this firmware doesn't know: the tag's reserved
flag bits, the block's reserved flag bits and any octets past offset 24, up to the generic layer's 64. Any other tag at
the number is replaced whole.

## 5. Sharing

A zone share carries a D-STAR channel's tag as it is ([zone-share.md](zone-share.md) 4.2): the block is 25 octets,
inside the share's limit of 64. The radio-wide record (the callsign, the suffix and the message) is never shared.

## 6. Tests

`tests/host/dstarCodeplugTest.c` and `site/tests/modes.test.mjs` read the same vectors
(`tests/vectors/channel-modes.txt`: `dstarchan`, `dstarenc`, `dstarstation`), so the firmware and the editor decode and
encode every case alike.
