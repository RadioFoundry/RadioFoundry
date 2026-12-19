<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# YSF on the air

YSF (C4FM) as it is sent: modulation, frame, channels, and every data type (DN, VW, V/D mode 1, data at full rate),
whatever RadioFoundry sends or receives of it today. The voice codecs, positions, messages and rooms are in
[ysf-app.md](ysf-app.md). What the firmware does is in [ysf.md](ysf.md); the codeplug records are in
[ysf-codeplug.md](ysf-codeplug.md).

## 1. Sources and evidence

| Mark | Meaning |
|---|---|
| **S** | The maker's published standard, "Amateur Radio Digital Standards", rev. 1.02 (2015, 38 pages), read for this document; section numbers as S 4.4. No copy was found on the maker's own site, and no later revision |
| **P** | TIA-102.BAAA (P25 full-rate voice frame) and TIA-102.BABA (its vocoder) |
| **B** | Measured by PR #833 (MIT), which found VW's voice frame: one commercial portable, 2 m, 511 VW and 619 DN frames |
| **M** | Measured for this document, 1.1 |
| **E** | Earlier off-air captures: the radios of 1.1, portable 2, one commercial repeater and its node |
| **F** | Portable 1's firmware, studied by a spec writer under [CLEANROOM.md](../CLEANROOM.md): formats, values and behavior only |
| **?** | Unknown or unconfirmed |

### 1.1 The captures for this document

HackRF at 2 MS/s, 100 kHz off the channel, 70 cm simplex, no clipped samples. They hold a station's callsign, voice
and (some) position and are not committed. The test vectors (12) use made-up content. The radios are numbered, not
named; the model byte each sends ([ysf-app.md](ysf-app.md) 2) tells them apart.

| Radio | Overs | Frames synced |
|---|---|---|
| portable 1, DN | 1 | 88 |
| portable 1, VW | 3 (the first begun before the capture) and 2 | 86 and 122 |
| base radio, DN | 2 | 49 and 97 |
| base radio, VW | 1 | 74, and one more the capture tool missed, recovered by hand |

Portable 1 sends model byte `0x33`, the base radio `0x27`, portable 2 `0x2B`. Every FICH of the synced frames decoded.

### 1.2 Relation to PR #833

This page and [ysf-app.md](ysf-app.md) add to PR #833's specification (`ysf-modem.md`), which covers one implementation.
The captures here, from other radios, confirm:

- VW's voice frame: words, FEC, scrambling, interleave, no whitening.
- VW's frame numbers, the place of CSD3 and the zero pad, from two models.
- The FICH fields, CSD contents and CRC order it gives.

They extend it with the standard's own VW layout, the message in DN's FN 6 and 7 (there unexplained), positions, FT 7,
lower case radio IDs, the rooms and Group Monitor. Where the two disagree (the portable's deviation, the carrier
after the terminator, the preamble's phase), both values are given.

## 2. Modulation

| Item | Value | Source |
|---|---|---|
| Modulation | four-level FM, 4800 symbols/s (9600 bit/s) | S, M |
| Dibit to level | `01` +3, `00` +1, `10` -1, `11` -3; +3 is the higher frequency | S, M |
| Deviation, wide (FICH DEV 0) | ±900 / ±2700 Hz nominal | S |
| Deviation, narrow (FICH DEV 1) | ±450 / ±1350 Hz | S; not captured |
| Pulse | root raised cosine, roll-off 0.2, at both ends | S |

Outer deviation as measured:

| Radio | M | B |
|---|---|---|
| portable 1 | 2.75 kHz | 2.50 kHz |
| base radio | 2.63 kHz | |

M is a least-squares fit of the matched-filter output to the decided symbols, scaled by a 2700 Hz reference signal
that the same fit reads as 2753 Hz. Why M and B differ for portable 1 is not known (?). S 3.3 allows a transmitter at
most ±4950 Hz of deviation, 5 ppm of symbol rate error and a modulation accuracy of 10 % (how measured, it doesn't
say).

## 3. Frame

480 symbols, 960 bits, 100 ms, continuous. Bits go most significant first. In VW portable 1 and the base radio hold
100 ms between syncs through each over.

| Symbols | Bits | Part |
|---|---|---|
| 0-19 | 0-39 | Sync `D4 71 C9 63 4D` |
| 20-119 | 40-239 | FICH (4) |
| 120-479 | 240-959 | Payload: five subframes of 72 symbols (144 bits) |

Payload by frame type:

| Frame | Each subframe |
|---|---|
| Header, terminator (FI 0, 2) | 72 bits of CSD1, 72 bits of CSD2 |
| V/D mode 1 (DT 0) | 72 bits of one DCH unit, 72 bits of voice |
| Data at full rate (DT 1) | 72 bits of each of two DCH units |
| V/D mode 2, "DN" (DT 2) | 40 bits of the DCH, 104 bits of voice |
| Voice at full rate, "VW" (DT 3) | one 144-bit voice frame (8); the first communications frame differs (8.3) |

## 4. FICH

32 bits of fields and a CRC-16, as four Golay (24,12) words; four zero tail bits; the convolutional code (5.2); 100
dibits interleaved in 5 columns (5.3). Not whitened.

| Bits (31 first) | Field | Values |
|---|---|---|
| 31-30 | FI | 0 header, 1 communications, 2 terminator, 3 test |
| 29-28 | CS | 2 in every frame heard (M, B) |
| 27-26 | CM | 0 group, 1 radio ID, 3 individual |
| 25-24, 23-22 | BN, BT | block number and total (data) |
| 21-19, 18-16 | FN, FT | frame number; the last one of the pattern |
| 15 | | reserved, 0 |
| 14 | DEV | 0 wide, 1 narrow |
| 13-11 | MR | S: 0 direct, 1 **downlink** (uplink not busy), 2 **downlink** (uplink busy). E: portable 1 sent 0 toward a repeater in its data; the repeater's and its node's frames carried 2. 1 never seen. |
| 10 | VoIP | |
| 9-8 | DT | 0 V/D mode 1, 1 data, 2 DN, 3 VW |
| 7 | SQL | S 4.2.1: 0 squelch code enabled, 1 disabled. Radios with DG-ID 0 send SQL 0 and code 0, "no value" (M): that agrees with S. E: portable 1's room request carries DG-ID 127 (break out) with SQL 0, so the code is in use with SQL 0, as S says |
| 6-0 | DG-ID | S: squelch code, 0 no value, 1-126, 127 break out. Radios use 0-99 as the DG-ID; S predates the name |

Golay (24,12): systematic, parity rows `C75 63B F68 7B4 3DA D99 6CD 367 DC6 A97 93E 8EB`. The (23,12) code of 8.1 is
the same without the last parity bit.

Values seen in voice calls (M): CS 2, CM 1, BN 0, BT 0, DEV 0, MR 0, VoIP 0, SQL 0, DG-ID 0 in every frame of both
radios. FN and FT are in 7 and 8. The FICH's text in S 4.5 gives an interleave depth of 10; its figure 4-26 and every
radio use 5 dibits by 20 (B).

## 5. Coding shared by the data channels

### 5.1 Whitening and CRC

PN(9,5): the XOR of the outputs 5 and 9 before, starting 1 0 0 1 0 0 1 1 1; it begins `93 D7 51 21 9C 2F 6C D0 EF 0F`.
The content is whitened first and the CRC taken over the whitened bytes (S figure 4-27; its figures 4-30 and 4-31
leave the whitening out; B, M agree with 4-27). The CRC is x^16 + x^12 + x^5 + 1, register from zero, result inverted,
high byte first; "123456789" gives `0xCE3C`.

### 5.2 Convolutional code

Rate 1/2, constraint length 5, G1 = 1 + D^3 + D^4, G2 = 1 + D + D^2 + D^4, G1's bit first, four zero tail bits.

### 5.3 Interleaving

Coded dibit i goes to channel position (i mod c) x 20 + floor(i / c).

| Unit | Content | Coded bits | Columns c |
|---|---|---|---|
| FICH | 4 bytes | 200 | 5 |
| DCH, 80-bit | 10 bytes | 200 | 5 |
| CSD, DCH, 160-bit | 20 bytes | 360 | 9 |

## 6. Callsign data

| Unit | Content (ASCII, space padded) |
|---|---|
| CSD1 | destination 10, source callsign 10 |
| CSD2 | downlink 10, uplink 10 (spaces when direct) |
| CSD3 | four radio IDs of 5: Rem1 downlink, Rem2 uplink, Rem3 VoIP station, Rem4 source |

Through a repeater (E, one repeater, relayed data): CSD2 is the repeater's callsign twice, Rem1 and Rem2 its radio ID
(lower case letters too), Rem3 spaces, Rem4 the sender's; CM 1, MR 2, VoIP 0. The node's own messages: destination
`**********`, CM 0, MR 2, VoIP 1, CSD2 downlink only, Rem1 and Rem4 the node's number, Rem2 and Rem3 spaces (S has
Rem3 as the VoIP station's number: not seen used). Relayed voice from the network is not captured (?).

With CM 1 the destination is `*****` (everyone) and the sender's own radio ID. A radio ID is five characters and **its
letters can be lower case**: portable 1 and the base radio captured have IDs with both cases (M). A receiver must not
fold or reject them.

## 7. DN (V/D mode 2)

### 7.1 Voice

Five 20 ms AMBE+2 frames (49 bits) a frame, each coded to 104 bits: bits 0-26 three times each, bits 27-48 once, a
zero (104 bits); whitened; interleaved 26 rows by 4 columns (bit i goes to position (i mod 26) x 4 + floor(i / 26)). The
first 72 bits of S's drawing are its VCH, the last 32 its VeCH.

### 7.2 Data channel by FN

| FN | Ten bytes |
|---|---|
| 0 | destination |
| 1 | source callsign |
| 2 | downlink |
| 3 | uplink |
| 4 | Rem1, Rem2 |
| 5 | Rem3, Rem4 (the sender's radio ID last) |
| 6, 7 | data ([ysf-app.md](ysf-app.md) 2) |

FT is the last FN of the cycle, and **it varies**. A receiver takes it from the FICH, also to place a frame whose FICH
was lost.

| Sender | FT | Data |
|---|---|---|
| S, table 4-4 | 5 | none |
| S, table 4-4 | 6 | 1-10 bytes (DT1) |
| S, table 4-4 | 7 | 11-20 bytes (DT1, DT2) |
| portable 1 without a position | 6 | 10 bytes (M, B) |
| base radio with a position | 7 | 20 bytes (M) |

Header and terminator carry the over's FT as well: 0/6 (portable 1), 0/7 (base radio) (M).

## 8. VW (Voice FR)

### 8.0 What the standard says

S 4.4 gives the frame layout but not the coding of the 144 bits:

| S 4.4 | Captures |
|---|---|
| Right after the header, one frame with FT 1, FN 0 ("sub header", CC0): five DCH parts of 72 bits (360, CSD3), 72 "reserved" bits, VCH(3) and VCH(4) | as said; the reserved bits are zeros (M, B) |
| FN 1 (FT 1), then FN 0: five VCH of 144 bits | FT 0 in the FN 0 frames (M, B) |
| Without the header and CC0, no callsign data: there is no CSD3 elsewhere | as said |
| Voice: 88 bits and 56 of FEC per 20 ms, AMBE+2 Enhanced Full-Rate, 7200 bit/s | the P25 frame of 8.1 decodes it (M, B) |
| Nothing on the FEC, scrambling, interleave or the vocoder's bit order | 8.1, 8.2: by measurement |

### 8.1 Voice frame

A VW subframe is a P25 Phase 1 full-rate voice frame (P): 88 vocoder bits to 144.

| Step | What |
|---|---|
| Words | u0-u3 12 bits each, u4-u6 11 each, u7 7, in order |
| FEC | c0-c3: Golay (23,12) of u0-u3. c4-c6: Hamming (15,11) of u4-u6, the parity of each data bit from the top `F E D C B A 9 7 6 5 3`. c7: u7, bare |
| Scrambling | c1-c6 XOR a sequence from u0: p0 = 16 u0, p(n) = 173 p(n-1) + 13849 mod 65536, the top bit of p(1), p(2) ..., 23 bits for each Golay word and then 15 for each Hamming word. c0 and c7 are not scrambled |
| Interleave | 8.2 |
| Whitening | none |

Decode c0 first: the other words' scrambling depends on u0.

### 8.2 Voice interleave

On-air bit i (row + column) is `word.bit`, bit 0 a word's last. This is TIA-102.BAAA table 5-1, the same table as
`VOICE_MAP` in `core/p25/p25_unit.c`.

| Bit | +0 | +1 | +2 | +3 | +4 | +5 | +6 | +7 | +8 | +9 | +10 | +11 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | 0.22 | 1.21 | 2.20 | 3.19 | 4.10 | 5.1 | 1.20 | 0.21 | 3.18 | 2.19 | 5.0 | 4.9 |
| 12 | 0.20 | 1.19 | 2.18 | 3.17 | 4.8 | 6.14 | 1.18 | 0.19 | 3.16 | 2.17 | 6.13 | 4.7 |
| 24 | 0.18 | 1.17 | 2.16 | 3.15 | 4.6 | 6.12 | 1.16 | 0.17 | 3.14 | 2.15 | 6.11 | 4.5 |
| 36 | 0.16 | 1.15 | 2.14 | 3.13 | 4.4 | 6.10 | 1.14 | 0.15 | 3.12 | 2.13 | 6.9 | 4.3 |
| 48 | 0.14 | 1.13 | 2.12 | 3.11 | 4.2 | 6.8 | 1.12 | 0.13 | 3.10 | 2.11 | 6.7 | 4.1 |
| 60 | 0.12 | 1.11 | 2.10 | 3.9 | 4.0 | 6.6 | 1.10 | 0.11 | 3.8 | 2.9 | 6.5 | 5.14 |
| 72 | 0.10 | 1.9 | 2.8 | 3.7 | 5.13 | 6.4 | 1.8 | 0.9 | 3.6 | 2.7 | 6.3 | 5.12 |
| 84 | 0.8 | 1.7 | 2.6 | 3.5 | 5.11 | 6.2 | 1.6 | 0.7 | 3.4 | 2.5 | 6.1 | 5.10 |
| 96 | 0.6 | 1.5 | 2.4 | 3.3 | 5.9 | 6.0 | 1.4 | 0.5 | 3.2 | 2.3 | 7.6 | 5.8 |
| 108 | 0.4 | 1.3 | 2.2 | 3.1 | 5.7 | 7.5 | 1.2 | 0.3 | 3.0 | 2.1 | 7.4 | 5.6 |
| 120 | 0.2 | 1.1 | 2.0 | 4.14 | 5.5 | 7.3 | 1.0 | 0.1 | 4.13 | 3.22 | 7.2 | 5.4 |
| 132 | 0.0 | 2.22 | 3.21 | 4.12 | 5.3 | 7.1 | 2.21 | 1.22 | 4.11 | 3.20 | 7.0 | 5.2 |

### 8.3 Transmission

| Part | FI | FN / FT | Contents |
|---|---|---|---|
| Preamble | | | 9.1 |
| Header | 0 | 0 / 0 | CSD1, CSD2 |
| Frame 1 | 1 | 0 / 1 | CSD3 in payload bits 0-359, 72 zero bits (360-431), voice in subframes 3 and 4 |
| Frame 2 | 1 | 1 / 1 | five voice frames |
| Frame 3 to the end | 1 | 0 / 0 | five voice frames |
| Terminator | 2 | 0 / 0 | CSD1, CSD2 |

Seen in both radios: four portable 1 overs and one base radio over show it from header to terminator, and a further
portable 1 over from a later point (M). CSD3 is one 160-bit unit coded as any other, but **contiguous** in bits 0-359,
not spread over the subframes as CSD1 and CSD2 are. Rem1-Rem3 are spaces, Rem4 the sender's radio ID.

| Consequence | Why |
|---|---|
| Late entry has no callsign until the terminator | CSD3 goes once and VW voice frames carry no data |
| A lost FICH must not be placed by DN's cycle | It would read voice as CSD3. After the header comes 0/1, then 1/1, then 0/0 for good |
| A receiver must accept voice subframes that are not valid | 8.4 |

### 8.4 What the captures show

| Check | Result (M) |
|---|---|
| Voice frames with zero corrections | 1,343 of 1,345 |
| The other two | Subframes 3 and 4 of one portable 1 over's first communications frame (the CSD3 frame). Every Golay word at three corrections and every Hamming word at one: random content, not channel errors (the sync and CSD3 of that frame are exact). The first VW over recorded after DN, so perhaps stale encoder data (?). The codec's rule drops them |
| CSD3 | 5 of 5 with a good CRC and no Viterbi errors; the pad 72 zeros each |
| Control: whitening applied | 14.4-15.0 corrections a frame: not used |
| Control: no descrambling | 11.0-11.3 corrections a frame: needed |
| Pitch codes not in use (208-215, 220-255) | none |

Only about two seconds of one portable 1 over hold clear speech: the captures check the frame, not the sound.

### 8.5 Vocoder

RadioFoundry's full-rate codec `core/mbe` (MIT, shared with P25) decodes the 88 bits. The half-rate AMBE+2 codec of DN
does not apply to VW.

### 8.6 Transmit check

A VW transmission built from 8.1-8.3 (HackRF, RadioFoundry's `core/mbe` encoder) was received by portable 1 and a base
radio. At a low transmit level portable 1 played the voice but showed no callsign; 30 dB more gain, both radios were
reported to receive it. The level is the likely cause, not proven.

## 9. Key-up, messages and the other modes

S 4.6, 4.7 (recommended values): one header before the communications frames; the sync counts as found after one,
lost after four missing. A transmission that lost its header resyncs by itself.

### 9.1 Key-up and key-down

| Item | portable 1 | base radio |
|---|---|---|
| Unmodulated carrier before the preamble | about 55 ms | about 105 ms |
| Preamble | 240 symbols, -3 +3 ..., the last +3 | 240 symbols, +3 -3 ..., the last -3 |
| Headers | one | one |
| After the terminator | unmodulated, 18-20 ms (B: 35-45 ms) | the terminator's last 48 symbols repeated with period 48 (10 ms), 48-70 ms in all |

One capture each, so the times are indications. The preamble's phase is not fixed: a receiver must not rely on it. The
base radio's tail must not be taken for a frame: it has no sync.

### 9.2 The radio's data message (DN FN 6 and 7; also in DT 1)

Its layout, positions, Group Monitor, text messages and rooms: [ysf-app.md](ysf-app.md).

### 9.3 Data at full rate (DT 1) and rooms

S 4.3: up to eight frames a block (FT 1-7, the last FN), up to four blocks (BT 0-3, BN); FN 0 carries CSD1 and CSD2,
FN 1 CSD3 and DT1 (20 bytes), each later FN 40 bytes: FT 1 to 7 hold 20, 60, 100, 140, 180, 220, 260 bytes. Data is
not repeated. A reply over 260 bytes goes on in further blocks as [ysf.md](ysf.md) 9.1 has them, where BN wraps; S
allows four.

The header carries CSD1 and CSD2 too. The room commands and the replies: [ysf.md](ysf.md) 9 and
[ysf-app.md](ysf-app.md) 5.

### 9.4 V/D mode 1 (DT 0)

S 4.2.1: one 160-bit DCH unit a frame (FN 0 CSD1, 1 CSD2, 2 CSD3, then up to five 20-byte data units; FT 2-7) and five
72-bit voice frames, AMBE+2 half rate, 49 bits and 23 of FEC, "as the codec's Enhanced Half-Rate (3600 bit/s)
standard" (S 4.2.1 (7), the Japanese edition the same). S gives the frame no layout of its own and whitens only V/D mode
2's voice (S 4.5 (3)), so it is taken to be DMR's 72-bit frame, not whitened (?). Not captured by us. The DCH units are
coded as the header's CSD1 (S figure 4-30). S 4.2.3: a sender may switch between V/D mode 1 and 2 within a call, by
how much data it has to send.

## 10. Repeaters and tones

S doesn't mention CTCSS, DCS or any tone under the signal, or rooms and their commands. Its own squelch is the FICH's
SQL and code. Its VoIP part is the FICH bit, CSD2's and CSD3's callsigns and IDs (6) and the drawing of a one-to-many
call through access points.

One commercial repeater sends a 127.3 Hz tone under the C4FM (E). Measured as in 2, the medians per frame:

| Signal | Outer deviation as read | Symbol residual (rms over the levels' rms) | Tone | Residual without the tone |
|---|---|---|---|---|
| portable 1, direct | 2.80 kHz | 3 to 7 % | none | 3 to 7 % |
| base radio, direct | 2.68 kHz | 7 % | none | 7 % |
| The repeater, four captures at 20 dB over the noise or more | 3.08 to 3.10 kHz | 21 to 22 % | 638 to 657 Hz | 7 to 9 % |

Readings are not corrected by the 2 % of 2. So that repeater's outer levels are about 12 % over nominal, and nearly all
of its residual is the tone. A 9-tap channel fit shows about the same neighboring-symbol interference from the repeater
(0.10 to 0.12 of the main tap) as from the radios direct (0.05 to 0.14).

## 11. Open points

| Question | What settles it |
|---|---|
| portable 2's VW pattern | a capture |
| VW through a repeater and through a gateway | captures on both sides |
| SQL with an ordinary DG-ID; MR 1; Rem3 in relayed network voice | a call with a DG-ID set; a room's voice |
| portable 1 deviation, M against B | the same radio with both methods |
| The two invalid voice subframes | several first VW overs after DN |
| The extra bytes after a position; Group Monitor answering rules; text message acknowledgment | captures |
| Narrow deviation, V/D mode 1 on air | a radio set to them |
| VW header loss at a weak signal (the only frame that names the caller until the terminator) | an A/B at stepped levels |

## 12. Test vectors (made up)

| Vector | Input | Coded bits (hex, first bit on air first) |
|---|---|---|
| VW voice A | `101112131415161718191a` | `4e60b648e04434367ee14e3a7f97bbdd8ce9` |
| VW voice B | `5a3c96f00f69c3a5817e42` | `0b8114f8cc43667db22fb6de15e4818b147d` |
| CSD3 | 15 spaces and `ABCDE` (CRC `b2f6`) | `df2363cd11607f1c859da85aba435f1014be7c5ff77fb821fbf2c63dc0ab84251e4439641373c273fbd5891330` |

Each was encoded and decoded back with the analysis code, and a flipped bit in a voice vector is corrected. The encoder
that made the voice vectors also reproduces the five voice frames of PR #833's `tests/vectors/ysf-vw.txt`; it
shares their interleave table.
