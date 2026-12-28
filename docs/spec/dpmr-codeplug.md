<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# dPMR in the codeplug

The stored records of dPMR channels (ETSI TS 102 490, peer to peer voice), on the generic layer of
[channel-modes.md](channel-modes.md). Little endian throughout. The firmware's codec is
`core/dpmr/dpmr_codeplug.c` (`CONFIG_DPMR`). The radio core runs a channel of kind 7 where the build has
`CONFIG_DPMR` and the board's air interface carries dPMR ([dpmr.md](dpmr.md) 6); elsewhere it is parked
([channel-modes.md](channel-modes.md) 6). Clause numbers are TS 102 490's unless they name TS 102 658.

| Id | Kind | System type |
|---|---|---|
| 7 | dPMR peer to peer | none |

## 1. Radio-wide record (kind 7)

Key 0x0A00 + 7 ([channel-modes.md](channel-modes.md) 5.5):

| Offset | Size | Field |
|---|---|---|
| 0 | 3 | Own ID: this radio's 24-bit address as sent on air (3), 1 to 0xFFFFFF. 0 or absent = the address of the dialed number made of the last seven decimal digits of the radio's DMR ID (`0000001` where that is 0) |

The own ID is used on channels with configured addressing (2). A channel's own ID in its block comes first.

## 2. Channel (kind 7)

The tag ([channel-modes.md](channel-modes.md) 2): no system, flag bit 0 transmit allowed. The parameter block:

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | Flags. Bit 0 addressing: 0 = initial (a Common ID, 8.1), 1 = configured (24-bit addresses, 8.2). Bit 1: byte 1 holds the channel code; clear = the channel code follows the frequency (2.1). Bit 2 squelch: 0 = by address (2.2), 1 = every call with the channel code. Bits 3-7: 0 |
| 1 | 1 | Channel code number, 0 to 63 (TS 102 658 table 6.1), with flag bit 1. Above 63 reads as "follows the frequency" |
| 2 | 1 | Common ID, 1 to 254, or 255 = all call (table 8.2). 0 reads as 1. Initial addressing only |
| 3 | 3 | Called ID: the 24-bit address PTT calls (3). 0 = 0xF833A6, every station (`*******`). Configured addressing only |
| 6 | 3 | Own ID: this radio's 24-bit address on the channel (3). 0 = the radio-wide one (1). Configured addressing only |

A block may be shorter: the bytes it lacks read as 0. A zeroed block, or none, is initial addressing, Common ID 1,
the channel code from the frequency and squelch by address; with the tag's flag bit 0 clear, receive only. A channel
with initial addressing needs three bytes, one with configured addressing nine.

The base record carries:

| Record field | Use |
|---|---|
| Name, RX and TX frequency, power, TX time-out, scan skip | As any channel |
| Contact, per-channel DMR ID, RX group list | Kept, not read: a dPMR channel's addresses are in its block |
| Mode, receive only | DMR, receive only, always (the safe stand-in) |

A dPMR channel is 6.25 kHz wide; the record's bandwidth is not read (the radio sets its narrowest, 12.5 kHz).

### 2.1 Channel code

The channel code is the 24-bit pattern that opens every second frame (6.1.5): twelve bits, each sent as two (0 as
`01`, 1 as `11`). The code number is TS 102 658 table 6.1's, whose 64 rows are the 64 of TS 102 490 tables 6.1 and
6.2. The twelve bits of code number 0 to 63, as hex:

```
135 145 1A4 1D4 016 066 087 0F7 303 373 392 3E2 220 250 2B1 2C1
529 559 5B8 5C8 40A 47A 49B 4EB 71F 76F 78E 7FE 63C 64C 6AD 6DD
90D 97D 99C 9EC 82E 85E 8BF 8CF B3B B4B BAA BDA A18 A68 A89 AF9
D11 D61 D80 DF0 C32 C42 CA3 CD3 F27 F57 FB6 FC6 E04 E74 E95 EE5
```

A channel code that follows the frequency is worked out from the transmit frequency f:

| Frequency | Addressing | Code number |
|---|---|---|
| 446.0 to 446.2 MHz (dPMR446) | initial | 1 + n, Group A (tables 6.1, 6.2) |
| 446.0 to 446.2 MHz | configured | 48 + n, Group B |
| elsewhere | either | (f in Hz modulo 400 000) / 6250, rounded down (TS 102 658 6.1.5.1, both rasters) |

n = ((f in Hz - 446 000 000) / 6250, rounded down) modulo 16: 0 for 446.003125 and 446.103125 MHz, 15 for
446.096875 and 446.196875 MHz.

A receiver takes only frames with its own channel code.

### 2.2 Squelch by address

| Addressing | Played |
|---|---|
| Initial | a call to the channel's Common ID, and a call to Common ID 255. A channel whose Common ID is 255 plays only calls to 255 (8.1.1.1) |
| Configured | a call to the channel's called ID, to this radio's own ID, or to an All Talkgroup address, 0xF8339C to 0xF833A6 (table A.3, A.4) |

Anything else on the channel code is shown and not played. A call whose addressing differs from the channel's (the
other group of channel codes) never passes the channel code. Wildcard talkgroups are compared as whole addresses:
a call to `123456*` plays only where that is the channel's called ID.

## 3. Addresses

A dPMR address is 24 bits. The block stores it as sent on air.

| Addressing | Address |
|---|---|
| Initial | (Common ID << 16) + 0xFFFF, as called ID and as own ID (8.1.1.2) |
| Configured, a dialed number | seven characters K1 to K7, K1 to K3 from `0` to `9`, K4 to K7 from `0` to `9` or `*` (value 10): K1 × 1464100 + K2 × 146410 + K3 × 14641 + K4 × 1331 + K5 × 121 + K6 × 11 + K7 (A.2.1.1.6.1). `1234567` is 0x1B91FD, `999****` is 0xDF6767 |
| Configured, all stations of prefix n | 0xF8339C + n, n = 0 to 9 (`n******`, table A.3) |
| Configured, all stations | 0xF833A6 (`*******`, table A.4) |

A number with a `*` is a talkgroup. An own ID is a number without one, `0000001` to `9999999` (1 to 0xDF61AF).
The radio shows and edits configured addresses as dialed numbers and stores the 24 bits; an address that is no
dialed number is kept and shown in hex.

## 4. Writing from the radio

A dPMR channel the radio saves (the VFO in dPMR stored as a channel, a mode changed for now made permanent) is
written as [channel-modes.md](channel-modes.md) 2.4 gives: the base record as the safe stand-in, then a tag of kind
7 with no system, transmit allowed from the channel and a nine-byte block from the dPMR settings. A channel that is
dPMR already keeps what its tag holds past the block.

## 5. Sharing

A zone share carries a dPMR channel's tag as it is ([zone-share.md](zone-share.md) 4.2): the block is 9 octets,
inside the share's limit of 64.
