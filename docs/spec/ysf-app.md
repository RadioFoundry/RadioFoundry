<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# YSF applications: voice codecs, positions, messages, rooms

What YSF carries on top of the link layer of [ysf-air.md](ysf-air.md). The marks (S, M, E, B, ?) and the names of the
radios are that page's section 1. What the firmware does with it is in [ysf.md](ysf.md). The published standard (S)
describes none of sections 2 to 5: they come from captures.

## 1. Voice codecs

| Data type | Codec | Bits each 20 ms | Protection | Frames |
|---|---|---|---|---|
| DN (DT 2) | AMBE+2 half rate, 2450 bit/s | 49 | three copies of bits 0-26, none for 27-48 ([ysf-air.md](ysf-air.md) 7.1) | 5 a frame |
| V/D mode 1 (DT 0) | the same | 49 | 23 bits of the codec's own FEC, 72 in all ([ysf.md](ysf.md) 3.6) | 5 a frame |
| VW (DT 3) | full rate, 4400 bit/s (S: AMBE+2 Enhanced Full-Rate) | 88 | 56 bits of P25's FEC, 144 in all ([ysf-air.md](ysf-air.md) 8.1) | 5 a frame, 2 in the CSD3 frame |
| Data (DT 1) | none | | | |

The DN parameter bits are those of DMR's voice frames, so a DMR vocoder serves. VW's are those of P25 Phase 1, so a P25
full-rate decoder serves. A VW silence frame has pitch code 216 to 219 (P).

Support:

| Function | RadioFoundry ([ysf.md](ysf.md)) | PR #833 |
|---|---|---|
| DN voice | receive and transmit, the board's vocoder | receive and transmit, the board's vocoder |
| VW voice | receive and transmit with `core/mbe`, checked direct between two radios with this firmware (on a computer it decoded recorded VW, and encoded a VW call that other radios received) | receive and transmit with `core/mbe`, its own on-air pass pending |
| V/D mode 1 voice | receive ([ysf.md](ysf.md) 3.6), not heard on air yet | receive, untested on air |
| Positions in DN calls | receive and transmit ([ysf.md](ysf.md) 5.6); received from a commercial radio, sending not yet checked on a radio. Without one a fixed message is sent | no |
| Group Monitor, text messages | beacons (`0x47 / 0x63`), text messages (`0x47 / 0x65`) and delivery acknowledgments (`0x47 / 0x30`), checked direct on air against a commercial transceiver ([ysf.md](ysf.md) 10) | no |
| Rooms | status, connect, disconnect, list, search | no |

## 2. The data message

DN carries it in FN 6 and 7, data at full rate (DT 1) after the remarks of FN 1. One layout for all uses (E, M):

| Byte | Content |
|---|---|
| 0 | sequence number (below) |
| 1 | kind: `0x22` in voice, `0x47` Group Monitor, `0x5D` rooms, `0x4E` a node's news (E, not decoded) |
| 2 | type (per kind) |
| 3 | `0x5F` |
| 4 | the sender's model: `0x27` the base radio, `0x2B` portable 2, `0x33` portable 1, `0x26` the repeater's node |
| 5.. | body, by type |
| n | `0x03` |
| n + 1 | the sum of every byte before it, modulo 256; zeros after |

The end is the last `0x03` whose next byte is the sum. The sequence counts +1 a message, within one over too (M); B saw
it change by 2 from over to over.

| Type, in voice and Group Monitor | Body |
|---|---|
| `0x61`, `0x63` | no position |
| `0x62`, `0x64` | position (3) and extra bytes |
| `0x65` (Group Monitor) | text message (4) |
| `0x30` (Group Monitor) | text message acknowledgment (4) |

Example without a position: `01 22 61 5F 2B 03 11`, sequence 1, model `0x2B`, sum `0x11`.

## 3. Position (GPS)

DN only: VW has no data channel after its first frame ([ysf-air.md](ysf-air.md) 8). With a position FT is 7 and the
message fills FN 6 and FN 7 exactly (20 bytes). The body is 12 bytes in the Mic-E layout of APRS, then one extra byte
in voice (`0x20`, M):

| Bytes | Field |
|---|---|
| 5-10 | latitude: six digits, degrees 2, minutes 2, hundredths of a minute 2 (dd mm hh). A digit is `0`-`9`, or `P`-`Y` with its flag set |
| flag on 8 | north |
| flag on 9 | longitude offset of 100 degrees |
| flag on 10 | west |
| flags on 5, 6, 7 | Mic-E message bits; 1 0 1 in the base radio's captured message |
| 11 | longitude degrees + 28, below |
| 12 | minutes + 28, with 60 added under 10 |
| 13 | hundredths of a minute + 28 |
| 14-16 | speed and course as Mic-E has them, 28 added to each. `6C 20 1C` is standing still |

| Longitude degrees d | Offset flag | Byte 11 |
|---|---|---|
| 0-9 | set | d + 90 + 28 |
| 10-99 | clear | d + 28 |
| 100-109 | set | d - 20 + 28 |
| 110-179 | set | d - 100 + 28 |

Reading: take 28 off, add 100 if the offset flag is set, and then take off 80 for 180-189 and 190 for 190-199. Two
bytes `YY` and more follow in Group Monitor (`YY    0` from the base radio, `0` with no position): not known (?).

Made-up example, 52.2345 N, 0.5 W, standing still: `01 22 62 5F 27 55 32 51 54 50 57 76 3A 1C 6C 20 1C 20 03 75`. A
message like it sent from a computer in DN gave the receiving base radio a distance to display.

## 4. Group Monitor and text messages

Group Monitor is a short DT 1 transmission (0.5 to 0.9 s): header, FN 0 with the callsigns, FN 1 and later the message
of 2 with kind `0x47`, terminator (E).

| Sender | Beacon |
|---|---|
| the base radio | every 15.0 s, with its position |
| portable 1 | every 6 to 17 s, without one while it had no fix |

The base radio keyed 80 ms after portable 1 twice, outside its 15 s cycle: an answer, it seems (?).

A text message (type `0x65`) is 6 digits (`000010`, `000040`: a 5-digit decimal counter followed by `0`), two time
stamps `YYMMDDHHMMSS`, the addressee's radio ID (5) and callsign (10), and 80 characters, space padded (132 bytes with
the header, `0x03` and the byte sum; FT 4). Broadcast messages ("To All") carry five spaces for the addressee's radio
ID and `**********` for the callsign; individual messages carry the addressee's 5-character radio ID (case preserved)
and 10-character space-padded callsign.

An individual text message is acknowledged ~55-80 ms after its terminator with type `0x30` (28 bytes, FT 2): the 5-byte
header (`[seq, 0x47, 0x30, 0x5F, model]`), the 6-character message ID echoed from the `0x65` message, the original
sender's 5-character radio ID and 10-character space-padded callsign, `0x03`, and the byte sum modulo 256 (verified on
air in both directions against a commercial transceiver with model byte `0x36`). Broadcast messages are not
acknowledged.

## 5. Rooms

A radio asks a node (a repeater, or a gateway linked to a network) with a DT 1 transmission, the message of 2 with
kind `0x5D`; the node answers the same way with its own model byte. The transmission, RadioFoundry's commands and how
it reads the replies: [ysf.md](ysf.md) 9. This section is the rest.

### 5.1 Requests

| Bytes 1-3 | Request | Body | Seen |
|---|---|---|---|
| `5D 71 5F` | status | 10 spaces; DG-ID 127 (break out) in its FICH, 0 in the others' | E |
| `5D 23 5F` | connect | room ID (5), 5 spaces | E |
| `5D 2A 5F` | disconnect | 10 spaces | E |
| `5D 67 5F` | favorites | `00`, 3 spaces, `02` (the count), then the rooms' IDs (5 each) | E |
| `5D 66 5F` | room list, search | `01` or `11`, the first entry (3), the text (16) for a search | E, [ysf.md](ysf.md) 9.2 |
| `5D 63`, `6C`, `72 5F` | news: a station, its list, an entry | IDs of 5 digits, then `120     0` (list) or the entry's number (5) | E; the meanings are inferred (?) |
| `5D 66 5F`, `A1...` | not known | `A1`, or `A1001`, space padded | E (?) |

### 5.2 Status, connect and disconnect replies

The long form (`5D 52 5F` status, `5D 42 5F` the other two; model `0x26`):

| Bytes | Field |
|---|---|
| 5-16 | the node's position, as in 3 (E: it decodes as one, standing still) |
| 17-22 | `0W` and spaces (?) |
| 23-27 | the node's ID |
| 28-37 | its callsign |
| 38-51 | its name |
| 52-53 | link state: `12` no room, `15` in a room; gateways use others ([ysf.md](ysf.md) 9.3) |
| 54-58 | the room's ID |
| 59-74 | its name |
| 75-77 | its users, three digits |
| 88-101 | a place name |
| 102 on, status only | the node's frequency in MHz, then its shift with sign. The connect reply has `00000` there |

### 5.3 List and search replies

`5D 46 5F`: bytes 5-6 `03` for favorites and `04` for a search, 7-11 the node's ID, 12-21 its callsign, 22 `1` for a
search, 23-24 rooms on the page, 25-27 in all, 28 `0x0D`. Then 50 bytes a room:

| Bytes of the entry | Field |
|---|---|
| 0 | `5` |
| 1-5 | room ID |
| 6-21 | name |
| 22-24 | users |
| 25-34 | spaces |
| 35-48 | a place name |
| 49 | `0x0D` |

A node may send a header and terminator without data first, and its reply 0.6 to 4.5 s after the request (E).
