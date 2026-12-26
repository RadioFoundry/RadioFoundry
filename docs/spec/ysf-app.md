<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# YSF applications: voice codecs, positions, messages, rooms

What YSF carries on top of the link layer of [ysf-air.md](ysf-air.md). The marks (S, M, E, F, B, ?) and the names of
the radios are that page's section 1. What the firmware does with it is in [ysf.md](ysf.md). The published standard (S)
describes none of sections 2 to 5: they come from captures and, in 4 and 5, from portable 1's firmware (F).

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
| Group Monitor, text messages, pictures (4) | no | no |
| News (5.4) | no | no |
| Rooms | status, connect, disconnect, list, search | no |

## 2. The data message

DN carries it in FN 6 and 7, data at full rate (DT 1) after the remarks of FN 1. One layout for all uses (E, M):

| Byte | Content |
|---|---|
| 0 | sequence number (below) |
| 1 | kind: `0x22` in voice, `0x47` Group Monitor, `0x5D` rooms, `0x4E` a block transfer: a picture (4.6) |
| 2 | type (per kind) |
| 3 | `0x5F` |
| 4 | the sender's model: `0x27` the base radio, `0x2B` portable 2, `0x33` portable 1, `0x26` the repeater's node |
| 5.. | body, by type |
| n | `0x03` |
| n + 1 | the sum of every byte before it, modulo 256; zeros after |

The end is the last `0x03` whose next byte is the sum. The sequence counts +1 a message, within one over too (M); B saw
it change by 2 from over to over. It is 7 bits: after 127 comes 0 (M). In Group Monitor it can skip or repeat:
portable 1 sent all the blocks of one picture with one number, and its end and the next beacon with one more (M).

| Type, in voice | Body |
|---|---|
| `0x61`, `0x63` | no position |
| `0x62`, `0x64` | position (3) and extra bytes |

Group Monitor's types are in 4.2.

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

Reading: take 28 off, add 100 if the offset flag is set, and then take off 80 for 180-189 and 190 for 190-199. In Group
Monitor the 12 bytes are followed by `YY` and four spaces (4.2).

Made-up example, 52.2345 N, 0.5 W, standing still: `01 22 62 5F 27 55 32 51 54 50 57 76 3A 1C 6C 20 1C 20 03 75`. A
message like it sent from a computer in DN gave the receiving base radio a distance to display.

## 4. Group Monitor, text messages and pictures

In Group Monitor the stations of a group beacon now and then, each keeps a list of the stations it hears, and they
send each other text messages and pictures. Kind `0x47` carries beacons, messages and acknowledgments; kind `0x4E`
carries a picture's bytes (4.6). Voice in Group Monitor is plain DN voice: no message carries recorded voice (F, M).
Sources: F (portable 1's firmware), E (captures), M (beacons, text messages and a picture sent from a computer to
portable 1; its beacons, messages, picture and acknowledgments, and the base radio's beacons, heard back).

### 4.1 The transmission

Every message is a data transmission of its own (DT 1, the layout of [ysf.md](ysf.md) 9.1): header, the blocks,
terminator. Portable 1 sends (M):

| Field | Value |
|---|---|
| CM | 1 |
| destination | `*****` and the sender's radio ID |
| source | the sender's callsign |
| DG-ID | the channel's (0 where none is set) |
| padding after the sum | `0x00` |

A receiver takes these from any data transmission that passes its destination check: with CM 1 the destination's last
five characters must be letters or digits, as `*****` and the sender's radio ID are (F). It takes space padding as
well as zeros (M). The callsign and radio ID of the station heard come from the transmission's header, not from the
message. A receiver in Group Monitor with a DG-ID set takes beacons only on that DG-ID, or on 127 (F); messages and
pictures on any DG-ID. The channel's DG-ID still gates what the radio hears at all, as for voice.

Byte 0 is the sequence of 2: a sender counts it +1 a message, 0 to 127. A receiver does not check it (F, M: portable 1
repeats and skips numbers, 2).

Messages of one sender may follow each other with 0.5 s of silence (M). Before a beacon the sender waits for a free
channel (4.3); between the messages of a picture it does not (F).

### 4.2 Kind 0x47

Lengths run from byte 0 to the sum. A receiver drops a message of another length (F).

| Type | Length | Message |
|---|---|---|
| `0x63` `c` | 8 | beacon (4.3) |
| `0x64` `d` | 26 | beacon with a position |
| `0x65` `e` | 132 | text message (4.5) |
| `0x66` `f` | 150 | text message with a position |
| `0x67` `g` | 68 | picture announcement (4.6) |
| `0x68` `h` | 86 | picture announcement with a position |
| `0x30` `0` | 28 | acknowledgment of a text message or picture (4.5) |
| `0x6A` `j` | 24 | members query (4.7), sent only: portable 1 takes none |
| `0x69` `i` | under 1010 | a node's list of members (4.7) (?) |
| `0x72` `r`, `0x52` `R`, `0x73` `s` | under 370, 385, 385 | taken and ignored by portable 1; what they are is not known (?) |

With a position, its 18 bytes come first, at bytes 5-22, and the body follows; without one, the body starts at byte 5.
The 18 bytes are the 12-byte Mic-E body of 3, `YY` and four spaces (F, M: the base radio sends that tail). A sender
without a fix sends the type without a position (E, M).

### 4.3 Beacon

The body is one character, the station's status: `0` (F, E, M). `1` and `2` are also taken and kept on the list (F);
what they mean is not known (?). A sender sends `0`.

Example, sequence 1, portable 1's model, no position: `01 47 63 5F 33 30 03 70` (M: portable 1 listed a computer that
sent this). With a position: the sequence, `47 64 5F`, the model, the 18 bytes of 4.2, `30`, `03`, the sum (M: the
base radio, model `0x27`).

When a station sends one (F):

| Event | Beacon |
|---|---|
| Group Monitor opened | 1 s later, plus the random wait |
| a period over | after the random wait |
| a station heard that is not on the list | 0.5 s later, plus the random wait, so that the new station hears this one (M: portable 1 2.7 s after the base radio's first beacon, the base radio 0.7 s after portable 1's) |

The period depends on how many stations are on the list:

| Stations | Period |
|---|---|
| 0-5 | 15 s |
| 6-10 | 20 s |
| 11-24 | 30 s |

The random wait is 0.25 s plus 0 to 127 steps of 36 ms (to 4.8 s). Portable 1 draws the step from a character of its
radio ID (the fifth, fourth and third in turn) and a counter that runs every 10 ms, through a fixed permutation; any
draw spread evenly over 0 to 127 serves, so that stations of one group do not beacon together. When the wait ends on a
busy channel, or while the station transmits, it waits for the channel to be free. The next period starts when the
beacon has gone.

Heard (M, E): the base radio every 15.0 s with an empty list; portable 1 with an empty list every 15.5 to 18.3 s,
within the first row's 15.25 to 19.8 s. After portable 1 sent a text message and then voice, its next beacon came 34 s
after the last one (?). Why an earlier capture gave 6 to 17 s (E) is not known (?).

### 4.4 The station list (F)

Up to 24 stations. Each entry: radio ID, callsign, the status, the position when the last beacon had one, and a life.

- A beacon is matched first by radio ID, then by callsign. When one matches, the entry takes the other from the
  header (a station that changed its callsign or radio ID keeps its entry).
- A station not on the list takes a free entry; with none free, it is not listed.
- `c` clears the entry's position; `d` sets it.
- Each beacon renews the life, counted down every 100 ms:

| Stations | Life |
|---|---|
| 0-5 | 25 s |
| 6-10 | 30 s |
| 11-24 | 40 s |

The life is always longer than the period, so a station is dropped after it missed one beacon and the life ran out.
A node's member list (4.7) feeds entries the same way. The list is what a user picks a message's addressee from.

### 4.5 Text message and acknowledgment

The body of `e` and `f` (F, E, M):

| Bytes | Field |
|---|---|
| 0-4 | number, five digits, from `00001`, +1 a message; after 65535 it starts at 1 again |
| 5 | `0` |
| 6-17 | time 1, `YYMMDDhhmmss`, UTC (E, M); a reply or forward keeps the original message's time here (?) |
| 18-29 | time 2, the same, when sent (M: equal to time 1 in a new message) |
| 30-34 | the addressee's radio ID |
| 35-44 | the addressee's callsign, space padded |
| 45-124 | the text, 80 characters, space padded |

A sender keeps one counter for text messages and another for pictures (F). For everyone, the addressee is five spaces
and `**********` (F, M). Within a connected room the addressee is the room ID and ten spaces (F, ?).

The addressee acknowledges only a message that names both its radio ID and its callsign (F, M). It sends the
acknowledgment 2 s after the message ends (M: 1.8 s after a computer's message ended), or after a picture's transfer
ends (4.6). A message for everyone is not acknowledged (F, M). The body, 21 bytes:

| Bytes | Field |
|---|---|
| 0-4 | the message's number |
| 5 | `0`: taken. Any other value is a failure at the sender (F); portable 1 sends only `0` (?) |
| 6-10 | the radio ID of the message's sender |
| 11-20 | its callsign, space padded |

Example (M, the layout portable 1 sent; made-up IDs `ABCDE` and `N0CALL`, sequence 5): `05 47 30 5F 33 30 30 30 30 31
30 41 42 43 44 45 4E 30 43 41 4C 4C 20 20 20 20 03 9B`.

The sender waits 12 s for the acknowledgment and takes it only with its own radio ID, callsign and the number it sent.
It does not send the message again: without an acknowledgment it reports a failure (F, E). Every message heard is
stored, a message for everyone too, and so is every message sent (F).

### 4.6 Pictures

A picture goes in four kinds of message, each its own data transmission (F, M):

| Message | Length | Body |
|---|---|---|
| `0x47` `g` announcement | 68 | number (5), `0`, time 1 (12), time 2 (12), addressee (15), all as 4.5; then the picture's date as text (16, below), not read by the receiver |
| `0x4E` `c` start | 80 | `P`; the frame counter (16 bits, big endian); two characters, not read (`00`); the file's size in bytes (32 bits, big endian); `20` and the picture's time `YYMMDDhhmmss`; the sender's file name (16), not read; the position (18) or the "none" pattern below; the date as text, `YYYY/MM/DD hh:mm` (16), which the receiver shows |
| `0x4E` `b` block | 12 + n | `P`; the counter; n in 16 bits (0 for 1024); n bytes of the file, n up to 1024 |
| `0x4E` `e` end | 14 | `P`; the counter; the sum of every byte of the file, 32 bits, big endian |

`0x47` `h` (86 bytes) and `0x4E` `d` (98 bytes) are the announcement and the start with a position first. "No position"
in the start is the 18 bytes `5A 4C 5A 5A 5A 4C 76 58 1C 6C 20 1C 59 59 20 20 20 20`. A block of 1024 bytes makes a
message of 1036, four DT 1 blocks ([ysf.md](ysf.md) 9.1); a receiver takes up to 1036. The file is a JPEG (M: 160 by 120
from a computer was shown; portable 1 sent one of 3824 bytes).

The sender (F, M): the counter starts at 0 in the start and goes +1 a message; every block but the last carries 1024
bytes. Portable 1, heard sending a picture to everyone: the start 0.9 s after the announcement, a block every 3.8 s,
the end 2.8 s after the last block, no acknowledgment. Its file name was `H`, its radio ID, six digits and `.jpg`. A
computer's picture with 0.5 s between the messages was taken too (M).

The receiver (F):

- the announcement opens the transfer, from any state of the radio, with a memory card fitted (no card: nothing is
  taken). It waits up to 8 s for the start, and as long for each message after it;
- the start sets the counter; each block and the end must carry the counter + 1. A wrong counter, a lost message or a
  wrong sum ends the transfer. Blocks are not sent again;
- the number of blocks is the size divided by 1024, rounded up, 255 at most;
- the receiver names the file itself and stores the picture with the sender's radio ID and callsign, then sends the
  acknowledgment of 4.5 if the announcement named it, 2 s after the end.

How long a sender waits for a picture's acknowledgment is not known (?).

### 4.7 Members (?)

`j` is five spaces, `**********` and `00`; portable 1 sends it when Group Monitor opens (F). `i` holds a station's radio
ID (5, at bytes 10-14), callsign (10) and 19 bytes (a position and a status), then a count in two digits (bytes 45-46)
and that many entries of 40 bytes, each with a radio ID (5, at 5-9), callsign (10, at 10-19) and the 19 bytes (at
20-38); the sum's `0x03` follows the last entry. Bytes 5-9 and 44 of the message, and bytes 0-4 and 39 of an entry, are
not known. Each entry goes on the list as a beacon with a position. That a node answers `j` with `i` is inferred (?).

### 4.8 A station in Group Monitor

What a station needs to work with portable 1 and the base radio (the marks are in 4.1 to 4.7):

1. Send a beacon 1 s after Group Monitor opens, then every period of 4.3, each after a random wait and on a free
   channel; and one more 0.5 s after a station not on the list is heard.
2. Keep the list of 4.4 from the beacons heard (on the group's DG-ID or 127), with their lives.
3. Take `e` and `f` for it or for everyone, store them, and acknowledge 2 s later those that name its radio ID and
   callsign.
4. Send `e` or `f`, to one station on the list or to everyone; wait 12 s for the acknowledgment and report the result,
   without sending again.
5. Optionally, pictures (4.6) both ways; a receiver needs storage for the file.
6. Ignore the types it does not handle; drop a message of a wrong length or sum.

Not known: what statuses `1` and `2` mean, the members query's answer, `r`, `R` and `s`, and a reply's or forward's
time 1 (marked ? above).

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
| `5D 63`, `6C`, `72 5F` | news: open a station, its list, an entry | 5.4 | E, F, M |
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

### 5.4 News

A node keeps news: texts and pictures a radio lists, reads and downloads with the requests of 5.1 and kind `0x5D`
replies. Sources: F, E, and M (a computer answering portable 1 as a node; portable 1 opened stations, listed, read
texts and downloaded pictures, and showed what it took).

The requests (bytes 5 on, F, E):

| Request | Body |
|---|---|
| `c` open a station | the target (10, below) |
| `l` a list | the target; the category, `1` texts, `2` pictures, `3` voice, `4` other; `20`, the entries a page; the first entry's ID (5), spaces on the first page; `0` |
| `r` an entry | the target; the entry's ID (5) |

The target is the station: a room's ID, or `DNEWS` for the node's own news ("local news"), then the node's ID (5).
**Every reply echoes the station's ID and five spaces**, not the node's ID: portable 1 compares the 10 bytes it keeps,
the ID padded with spaces, and a reply that echoes the node's ID leaves it waiting (F, M).

The replies (model `0x26`; lengths from byte 0 to the sum, a wrong length is dropped, F):

| Reply | Length | Bytes 5 on |
|---|---|---|
| `C` opened | 25 | `01`; the echo (10); five flags; `0` |
| `L` a list | under 1037 | n + 1 in two digits; the echo (10); n in two digits, 0 to 20; `0x0D`; n entries of 47 bytes |
| `T` a text | 145 | `01`; the echo (10); the entry's ID (5); the sender's callsign (10); the time `YYMMDDhhmmss` (12); 18 bytes, a position or "none" (4.6); the text (80); a space |
| `P` a picture | 81 | as `T` to the 18 bytes; then the date as text, `YYYY/MM/DD hh:mm` (16); `0` |

The flags of `C` (F, M): the first `0` allows download, the third `0` upload; any other character crosses the item
out of the menu. A node that offers both sends `00000`.

An entry of `L` (F, M):

| Bytes of the entry | Field |
|---|---|
| 0-4 | the entry's ID |
| 5 | its type: `T` text, `P` picture, `V` voice; in category 4 `F` or `E` |
| 6-19 | `20` and the time `YYMMDDhhmmss`, shown as the entry's date |
| 20-29 | 10 characters, shown on the entry's line |
| 30-45 | 16 characters, shown instead when the radio is set to |
| 46 | `0x0D` |

n of 0 on the first page shows "no data" (F, M). Portable 1 shows the sender of `T` as "FROM:" and bytes 22-31, the
time as the date, and the 80 characters (M).

A picture: `P` opens the transfer; the start, blocks and end of 4.6 follow, each its own transmission, as from a
station in Group Monitor but with no announcement (M: 0.5 s between the messages). Portable 1 takes `P` only on its
picture list (F). It stores the picture as one downloaded. Voice entries were not tried (?).

Portable 1 asks once and waits 12 s (5.1); a node answers each request with one transmission, or with a picture's.

### 5.5 A node

What a node needs to work with portable 1 (M: a computer doing these was used as a node from portable 1):

1. Answer `q` with `R` (5.2): its ID, callsign, name, the room it is in, frequency, DG-ID and shift.
2. Answer `f` and `g` with `F` pages (5.3), `#` with `B` connected or refused, `*` with `B` no room.
3. For news: `c` with `C`, `l` with `L`, `r` with `T` or `P` and the picture, all echoing the station's ID and five
   spaces.
4. Use its own model byte and a sequence of its own (2).
