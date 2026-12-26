<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# YSF (C4FM)

YSF's digital voice (C4FM, DN and VW) on the air interface ([air-interface.md](air-interface.md)): frames,
calls, the radio core's YSF mode and the radio ID. Switch: `CONFIG_YSF`, which also builds the air interface
([build-config.md](../build-config.md)). Which radios could carry it: [feature-matrix.md](../feature-matrix.md). The
codeplug's records: [ysf-codeplug.md](ysf-codeplug.md).

Everything on the air, VW and the other modes included, with the published standard, what it leaves out and what was
measured: [ysf-air.md](ysf-air.md). This page is what RadioFoundry does. Its on-air facts were measured against other
YSF equipment (a handheld direct and through a repeater) or follow from those measurements; what isn't known says so.

State:

| Part | State |
|---|---|
| Frame codec: sync, FICH, header and terminator channels, DCH, VCH, VW voice frames, CSD3 (2, 3) | written, host tested |
| Receive, the call layer, the engine (4, 5) | written, host tested: header and late entry, the DG-ID squelch |
| Voice | through the DMR side's voice path to the vocoder the board hosts (`hal_vocoder_t`), or to a baseband that plays the voice itself, as NXDN's (5); VW's through the full-rate one (3.5, 5.5). VW isn't checked on a radio |
| The radio core: mode, PTT, scan, dual watch, debug link, Home (5) | written, host tested |
| The radio ID (6) | written, host tested |
| Codeplug channels, the site's Codeplug Editor ([ysf-codeplug.md](ysf-codeplug.md)) | written, host tested |
| On air | not checked with this code; see the radio's bring-up record |
| Rooms: status, connect, disconnect, room list, search (9) | written, host tested |
| Positions in DN calls (4.2, 5.6) | written, host tested, not checked on a radio |
| V/D mode 1 (3.6) | received, host tested, not heard on air; never sent |
| Group Monitor text messages (10) | written, host tested, checked direct on air in both directions |
| News | not supported in this version (8) |

## 1. On air

| Item | Value |
|---|---|
| Channel | 12.5 kHz |
| Modulation | 4-level FSK, 4800 symbols/s (9600 bit/s) |
| Deviation | ±2700 Hz outer, ±900 Hz inner |
| Pulse | root raised cosine, roll-off 0.2 |
| Dibits | the air interface's: `01` +3, `00` +1, `10` -1, `11` -3 |
| Timing | continuous, 100 ms frames |

Bits are numbered from the most significant bit of a frame's first byte; a symbol is two bits, the first the higher.
Frame buffers hold the bits as they go on air, which is also the air interface's packed dibits.

## 2. The frame

One frame is 480 symbols (960 bits, 120 bytes, 100 ms):

| Symbols | Bytes | Part |
|---|---|---|
| 0-19 | 0-4 | Sync, `D4 71 C9 63 4D` |
| 20-119 | 5-29 | FICH (3.1) |
| 120-479 | 30-119 | Payload: five blocks of 72 symbols (144 bits) |

What a payload block holds depends on the FICH:

| Frame | Each block |
|---|---|
| Header, terminator | 36 symbols of CSD1, then 36 of CSD2 (3.2) |
| Communications, DN (DT 2) | 20 symbols of the DCH (3.2), then 52 of one VCH (3.4) |
| Communications, V/D mode 1 (DT 0) | 36 symbols of the DCH (3.6), then 36 of one voice frame |
| Communications, VW (DT 3) | one full-rate voice frame (3.5); in the first one, CSD3 over blocks 0-2 and voice in 3 and 4 |

## 3. Channels

### 3.1 FICH

Four octets of fields, a CRC-16 (3.2) over them, as four 12-bit words each in an extended Golay(24,12) code (the
generator `0xC75`, systematic, the overall parity bit last: the code DMR's voice frames use for their first word).
The 96 bits and four zero tail bits go through the convolutional code (3.2), and the 200 coded bits are interleaved
as a data channel of 5 columns, into symbols 20-119 in order.

| Octet | Bits | Field |
|---|---|---|
| 0 | 7-6 | FI: 0 header, 1 communications, 2 terminator, 3 test |
| 0 | 5-4 | CS: callsign information. Every radio heard sends 2 |
| 0 | 3-2 | CM: call mode. 1 with a destination of `*****` and the radio ID (4.2) |
| 0 | 1-0 | BN: block number (data mode) |
| 1 | 7-6 | BT: block total (data mode) |
| 1 | 5-3 | FN: frame number in the DCH cycle |
| 1 | 2-0 | FT: the cycle's last FN. We send 6 in DN: FN 0-6, or 7 with a position (5.6) |
| 2 | 6 | DEV: narrow deviation. 0 |
| 2 | 5-3 | MR: message route. 0 direct (radios also send it to a repeater), 1 from a repeater with its uplink idle, 2 with it busy |
| 2 | 2 | VoIP |
| 2 | 1-0 | DT: 0 V/D mode 1, 1 data at full rate, 2 V/D mode 2 (DN), 3 voice at full rate (VW) |
| 3 | 7 | SQL: 0 the squelch code (the DG-ID) is enabled, 1 disabled, by the standard. Every radio heard sends 0 |
| 3 | 6-0 | DG-ID, 0-127 (radios use 0-99) |

A receiver takes a frame only when all four Golay words decode and the CRC holds: that also confirms the 20-symbol
sync, which turns up in noise and payload.

### 3.2 Data channels: CRC, code, interleaving

The header's two long channels (CSD1, CSD2) and the DN data channel (DCH) are coded alike:

1. The content (20 bytes for a CSD, 10 for the DCH) is whitened (3.3).
2. A CRC-16 over the whitened bytes is appended, high byte first: polynomial x^16 + x^12 + x^5 + 1, the register
   cleared at the start, the result inverted. Its check value over the ASCII "123456789" is `0xCE3C`.
3. Four zero tail bits follow, and the whole goes through the convolutional code: rate 1/2, constraint length 5,
   G1 = 1 + D^3 + D^4, G2 = 1 + D + D^2 + D^4 (the code NXDN uses; `core/fec/conv.c`), G1's bit first.
4. The coded bits are interleaved two at a time (a dibit): coded dibit i goes to channel position
   (i mod c) x 20 + i / c, where c is the channel's column count.
5. The channel's positions are spread over the five payload blocks, 4 x c symbols in each, at the channel's offset in
   the block.

| Channel | Content | Input bits (with CRC and tail) | Columns | In each block |
|---|---|---|---|---|
| FICH | 4 octets | 48 + 48 Golay parity + 4 | 5 | (symbols 20-119 instead) |
| CSD1 | destination, source (10 bytes each) | 160 + 16 + 4 | 9 | symbols 0-35 |
| CSD2 | downlink, uplink | 160 + 16 + 4 | 9 | symbols 36-71 |
| DCH | 10 bytes, by FN (4.1) | 80 + 16 + 4 | 5 | symbols 0-19 |

The decoder is the shared soft-decision Viterbi decoder. A received symbol's soft value gives its two bits: the first
from its sign, the second from its size against the level between inner and outer.

### 3.3 Whitening

The content of the CSD, the DCH and the VCH is XORed with one sequence, from its first bit for each channel: the
outputs of x^9 + x^5 + 1, each the XOR of the outputs 5 and 9 before it, the first nine being 1 0 0 1 0 0 1 1 1. Its
first 160 bits:

```
93 D7 51 21 9C 2F 6C D0 EF 0F F8 3D F1 73 20 94 ED 1E 7C D8
```

### 3.4 Voice channel (VCH)

A VCH carries one 20 ms frame of the AMBE+2 vocoder at 2450 bit/s: 49 parameter bits, in the order DMR's voice
frames carry them (parameter bits 0-11 first; `core/dmr/ambe/ambeFec.h`). The same 49 bits go in both systems: only the
protection around them differs.

1. Parameter bits 0-26, each sent three times in a row (81 bits), then bits 27-48 once (22 bits), then a zero bit:
   104 bits.
2. Whitened (3.3).
3. Interleaved 26 rows by 4 columns: bit i goes to position (i mod 26) x 4 + i / 26.

Received, each of the 27 repeated bits is the sign of the sum of its three copies' soft values (the whitening
undone by turning a copy's sign); bits 27-48 have no protection. The 49 bits then go to the DMR side's voice path in
its 72-bit frame (`ambeFecEncode`), which carries them without loss either way.

### 3.5 VW

A VW voice frame is 20 ms of the full-rate vocoder (7200 bit/s with its code, the vocoder of P25 Phase 1): 88 bits, in
144 on air by P25's code ([p25.md](p25.md), `core/fec/imbe_frame.c`; the words, scrambling and interleaving are in
[ysf-air.md](ysf-air.md) 8). It is not whitened. The code never refuses a frame: it says how many bits it corrected,
and the decoder repeats the last good frame where that is too many ([p25.md](p25.md) 5).

CSD3 (the four remarks, 20 bytes: spaces, the radio ID last) is coded as a CSD (3.2), in one piece over symbols 0-179
of the payload; the next 36 symbols are zero bits.

### 3.6 V/D mode 1

Received only: RadioFoundry sends DN (V/D mode 2). The standard ([ysf-air.md](ysf-air.md) 9.4) gives each block 72 bits
of the DCH and one 72-bit voice frame.

| Channel | Rule |
|---|---|
| DCH | 20 bytes a frame, coded and placed as a header's CSD1 (3.2): symbols 0-35 of each block. By FN: 0 CSD1 (destination, source), 1 CSD2 (downlink, uplink), 2 CSD3 (the remarks, the radio ID last), 3 to 7 data in 20-byte units; FT 2 without data |
| Voice | Symbols 36-71 of each block: the AMBE+2 half-rate frame with the codec's own code (49 bits and 23), taken to be the DMR side's 72-bit frame as it is (`core/dmr/ambe/ambeFec.h`), not whitened: the standard whitens only DN's voice (3.4). It goes to the DMR side's voice path unchanged; its code is decoded only to count |

The standard says no more on the voice frame's layout, and no capture has it yet. `ysf.vd1_bits` and `ysf.vd1_bad`
tell on air: a strong V/D mode 1 signal with many would say the layout differs.

## 4. A DN or VW call

### 4.1 The transmission

| Part | Frames | Contents |
|---|---|---|
| Preamble | 100 ms | `0x77` (+3 -3 +3 -3): the receivers' level and timing reference |
| Header | 1 | FI 0, FN 0; CSD1 = destination and source, CSD2 = downlink and uplink |
| Communications | as long as PTT is held | FI 1, DT 2, FN 0, 1 ... 6, 0, 1 ... (with a position to 7); the DCH by FN, five VCH |
| Terminator | 1 | FI 2; the header's channels again |

A communications frame goes on air only once its first voice frame is in; an over that ends before then sends the
terminator straight after the frame before. A frame still short of voice when the air would run dry is filled with
silence.

The DCH cycle:

| FN | DCH content (10 bytes) |
|---|---|
| 0 | destination |
| 1 | source: our callsign, space padded |
| 2 | downlink: spaces |
| 3 | uplink: spaces |
| 4 | remarks 1-2: spaces |
| 5 | remarks 3-4: five spaces and our radio ID |
| 6 | the fixed block of 4.2 (FT 6) |
| 6, 7 | with a position: its message, 20 bytes (FT 7) |

A VW transmission differs in the frames between header and terminator (which carry DT 3, FN 0, FT 0):

| Frame | FN / FT | Contents |
|---|---|---|
| First | 0 / 1 | CSD3, two voice frames |
| Second | 1 / 1 | five voice frames |
| The rest | 0 / 0 | five voice frames |

### 4.2 The fields as one maker's handheld sends them

RadioFoundry fills every field as a commercial portable does (recorded on air), so that repeaters, room nodes and
other radios take its transmissions as they take that radio's. What the handheld sends that a minimal transmitter
would leave blank:

| Field | What we send, as the handheld | Why it matters |
|---|---|---|
| FICH CM | 1 | Says the destination field holds `*****` and the radio ID rather than a callsign |
| FICH CS | 2 | Every radio heard sends 2 |
| Destination (header CSD1, DCH FN 0) | `*****` and our radio ID, e.g. `*****K7Q2Z` | Carries the radio ID (6) from the header on |
| Remarks 3-4 (DCH FN 5) | five spaces and the radio ID | Gives the radio ID to a receiver that missed the header (late entry) |
| DCH FN 6 | `01 22 61 5F 2B 03 11 00 00 00` | Copied from the handheld byte for byte |
| FICH DEV, VoIP, SQL | 0 | As the handheld |

The CM and destination layout tell a radio-ID sender from a callsign-only one. The FN 6 block is the radio's data
message ([ysf-app.md](ysf-app.md) 2): sequence 1, in voice, no position, the recorded portable's model byte `0x2B`,
the end and the sum. It is sent as recorded, never changed per radio. With a position the message of
[ysf-app.md](ysf-app.md) 3 takes its place (5.6), under the same model byte. A receiver reads none of it except the radio ID and the position.

Received, the caller's radio ID comes from a destination that starts with `*****`, or from the last five characters of
remarks 3-4, whichever arrives first; five characters that aren't all letters (either case) or digits are no radio ID.
Commercial radios have lower case letters in theirs; ours never does (6.3).

### 4.3 Receive

| Event | What the call layer does |
|---|---|
| Header | A new call (one already running ends: its terminator was lost); the callsigns from CSD1 |
| Communications frame, no call | A late entry: the call starts, its fields come from the DCH as the FNs pass |
| Communications frame | The DG-ID, DT and MR from the FICH; the DCH by FN (DN's or V/D mode 1's: 3.6); five voice frames if DT is 0, 2 or 3, else none (shown as not DN voice). A sender may switch between V/D mode 1 and 2 in a call: the call goes on, each frame read by its own DT. A VW frame with FN 0 and FT 1 is the first: CSD3 and two voice frames |
| A frame whose FICH fails | Taken as the communications frame due, for up to three in a row: its DCH as the next FN, its voice played. In VW it holds CSD3 only straight after the header: its place must not be taken by DN's count |
| Terminator | The callsigns from its CSD1 if none are known (a VW call joined late: nothing between the first frame and the terminator names the caller), then the call ends |
| Test frame (FI 3), any DT | Ignored: no call starts and its payload is not read; whether a frame whose FICH fails is placed stays as before it. Four in a row (400 ms) end a call, as a lost signal does |
| 400 ms without a sync | The call ends |

## 5. The radio core

| Item | Rule |
|---|---|
| Mode | `RADIO_MODE_YSF`, a channel's mode only: the board stays in its digital mode, its DMR stack stopped, as for P25 and NXDN. Offered where the board's air interface fits the profile (`radio_ysf_fits`) |
| Channels | A stored channel of kind 103 runs in YSF with its own DG-IDs ([ysf-codeplug.md](ysf-codeplug.md)); the VFO and a channel in YSF for now take the RAM settings (DG-ID 0 both ways until the debug link sets others) |
| Memory | The engine runs in P25's memory where P25's isn't lent to the vocoder, else in one block it shares with NXDN (`radio_air_mem.c`): one air mode runs at a time |
| Voice | The DMR side's voice path, shared with NXDN (`radio_air_voice.c`, [air-interface.md](air-interface.md) 7.1): the vocoder the board hosts, or on a board whose baseband plays the voice (`CAP_MODEM_VOICE`) the modem's play and record hooks, with the speaker path opened while a call plays, as [nxdn.md](nxdn.md) 5 describes (`radioCoreTestAirModemVoice`) |
| PTT | Refused without a callsign (`TXDENY_NO_CALLSIGN`, 5.2), without the vocoder where DN is sent (`TXDENY_NO_CODEC`; VW needs no stock codec), and where the provider can't transmit the profile |
| Scan, dual watch | As NXDN: a stop holds on a call it would play. Dual watch pairs a YSF channel with any other mode's (FM, DMR, P25, NXDN, YSF): one receiver alternates, each look starts that channel's engine or the DMR stack and stops the other first, never two at once (`radioCoreTestAir`); a radio with a second receiver gives it the FM or DMR channel and alternates the main one only between two air channels |

### 5.1 The DG-ID squelch

| Receive DG-ID | Played |
|---|---|
| 0 | every DN and VW call, whatever its DG-ID |
| 1-99 | DN and VW calls with that DG-ID only; the rest show as "Other DG-ID: not played" |

PTT sends the transmit DG-ID. A channel stores both, and the channel editor and quick settings set
them apart: a gateway or a parrot may answer on another DG-ID (often 00) than the one it was called on, so the usual
setting sends a group's DG-ID and hears 00. Quick settings tile 8 sets the one sent, tile 2 the one heard. On a stored
channel they hold for now: another channel taken (of any mode, the VFO too) drops them, dual watch's looks don't.

The FM squelch doesn't gate YSF. The soft modem demodulates all the time and a call starts on the frame sync and a good
FICH, so a weak signal is decoded whatever the squelch level, and noise never plays (no sync, no call). The squelch
level matters only where the radio has to judge a channel by its noise reading before a call is decoded: scan and dual
watch stop on a carrier by that reading (or by signal strength), as on P25 and NXDN. The CTCSS a repeater sends under
C4FM isn't a squelch here either, nor a DCS code: the receiver finds them and takes them out (5.4), and the channel's tone settings
aren't used on YSF. What decides whether a call plays is the DG-ID above. A data transmission (room data) shows as a call
from its callsign ("DATA: N0RPT") and goes into Recent, with nothing to play.

### 5.2 Callsign

The callsign sent is the codeplug's YSF callsign ([ysf-codeplug.md](ysf-codeplug.md) 1), and only that: it is never
taken from the radio name, which is a label, so nothing goes on air under a callsign nobody set. Without one, Home says
"No callsign", and PTT and a room command are refused with `TXDENY_NO_CALLSIGN` ("No callsign set", "Set callsign in
My radio"). Settings > My radio > YSF callsign writes the record on the radio (text
entry, letters, digits, `-` and `/`, folded to upper case), over the front of it: what a later version keeps past the
callsign stays. Saved empty, it removes the record, or clears the callsign of one that holds more. A record written
takes effect on the running channel at once; during a transmission, when that ends.

### 5.3 Debug link

The `ysf`, `ysf_rx` and `ysf_rooms` view sections ([debuglink.md](debuglink.md) 3.7): the call heard (`ysf.src`, `ysf.src_rid`,
`ysf.dgid`, `ysf.played`, `ysf.late`, `ysf.not_dn`), who we are (`ysf.callsign`, `ysf.rid`, `ysf.rid_weak`), the
DG-IDs set and in force, the provider's fit and the counters (`ysf.frames`, `ysf.fich_fail`, `ysf.dch_fail`,
`ysf.csd_fail`, `ysf.voice`, `ysf.fec_bits`, `ysf.vch_fixed`, ...) and the receive options (5.4: `ysf.rx_eq`,
`ysf.rx_tone_on`, `ysf.rx_tone` the tone notched, `ysf.rx_eq_center`). RADIO op 45 sets the RAM DG-IDs: u8 transmit,
u8 receive, 0-99 each, and optionally u8 bench: bit 0 turns the equalizer off, bit 1 the tone notch, bit 2 the DCS
remover, for an A/B (0xFF: as they are), and optionally u8 vw: 1 sends VW, 0 or left out DN. The
callsign and the radio ID can't be set there.

The HIL tests (`tests/hil/test_ysf.py`, feature `ysf`) use them: the mode switch, the DG-IDs through op 45, a stored
channel written over CPS (opt-in), and, opt-in with `--ysf-mhz`, both directions on air through
`tools/bench/ysftool.py`, the firmware's own framer and call layer built for the host. The radio's DN and VW
transmissions, and DN with its position, are decoded by the bench's 4FSK receiver; the bench sends DN, VW, V/D mode 1
and DN with a position for the radio to receive. ysftool builds V/D mode 1 from the frame codec's channels as 3.6
places them, so that test checks the receiver against this spec's layout, not against another maker's radio.
`decode --voice` writes the voice frames a transmission handed on, DN's as AMBE+2 frames and VW's as full-rate
frames, so a bench tool can measure the decoded level; `gen --voice-file` sends speech from `tests/data/voice` in DN
or VW.

### 5.4 Receive through a repeater

A repeater's chain can cut the upper band of the 4FSK (inter-symbol interference; captures of one repeater show no
more of it than radios direct, [ysf-air.md](ysf-air.md) 10) and some repeaters send a CTCSS tone under C4FM, which
other YSF radios ignore. A DCS code under C4FM is expected to be extremely rare and may not occur on the air at all
([air-interface.md](air-interface.md) 6.3). YSF's profile asks a soft modem for its equalizer, tone notch and DCS remover
(`AIR_RX_EQ | AIR_RX_TONE | AIR_RX_DCS`, [air-interface.md](air-interface.md) 6.3), and the engine lends their memory
for its session. A board whose provider receives with its own demodulator ignores them.

Measured on a commercial repeater: it sends its CTCSS tone (127.3 Hz) under the C4FM it repeats, also while set to FM
only, and the tone was in every capture through it and in none direct. Operators of other such repeaters report the
same as common practice. The likely reason, not confirmed: the tone opens the tone squelch of radios listening in FM,
and their automatic mode select then finds the C4FM and switches to it. Whatever the reason, a receiver that slices
the 4FSK from the discriminator sees the tone as a slow error on every symbol's level: the notch takes it out. With
the equalizer and the notch the voice bit errors through that repeater fell from 5.6 % to about 1.7 % in the
recordings (measured with the proof of concept's receiver, the same two methods).

### 5.5 DN and VW

What is received doesn't depend on a setting: a call's DT says which vocoder plays it. What PTT sends does: the
channel's flag ([ysf-codeplug.md](ysf-codeplug.md) 2), quick settings tile 6 or the channel editor's Voice row, kept as
the DG-IDs are (5.1).

DN's voice goes through the DMR side's voice path, VW's through the full-rate one (`core/imbe/imbeVoice.c`, P25's too).
Each owns the PCM stream while it runs, and the full-rate one runs in the memory the DMR vocoder lends
(`hal_vocoder_t.lend`), so one is on at a time. A board whose baseband codes the DMR voice lends nothing; with
`BOARD_YSF_VW_OWN` in its `board.mk` the full-rate voice runs in a block beside the YSF engine instead (`radio_air.h`,
up to about 4.5 KB of RAM), and on a board with no PCM path of its own plays and records on the modem's PCM stream as
P25's does ([modem-sct.md](modem-sct.md) 7.3). The radio task hands the stream over:

| When | What |
|---|---|
| The channel is taken | DN's path on |
| A call's header, or its first frame when joined late, is of the other kind | The stream moves at the radio task's next tick. The header comes 100 ms before the first voice, so nothing is lost; of a call joined late, the first frame's voice (100 ms) is (`ysf.voice_waits`) |
| PTT | The stream is with the path of what is sent before the preamble is queued. It is what is set, whatever is being received, which gives way |
| While transmitting | It stays |

A call plays once one frame's five voice frames are queued. VW needs only the lent memory, not a codec in flash, and not
`CONFIG_P25`: YSF links the full-rate codec without it. Which boards play and send VW: [the feature
matrix](../feature-matrix.md). On a board with neither a `lend` nor that block a VW call shows and isn't played, Home
shows DN, and PTT sends it.

A VW transmission has 260 ms of air (preamble, header, CSD3) ahead of its first voice, so the encoder's queue holds
320 ms; what is still queued when PTT is released isn't sent.

### 5.6 Positions in DN calls

The message is [ysf-app.md](ysf-app.md) 3's (`core/ysf/ysf_pos.c`). VW has no data channel after its first frame, so
it carries none. There are no beacons without voice.

| | Rule |
|---|---|
| Sent | With the setting on and a position known (`position_now`, its ambiguity applied), read once, at PTT. Else the fixed block and FT 6 |
| Setting | One for the radio, On or Off (off by default), saved: Settings > Location > Send in YSF calls, and quick settings tile 5 on a YSF channel ([position.md](position.md) 5) |
| Speed and course | Not sent: "standing still" |
| Sequence byte | Counts each message, over the calls on a channel |
| Received | FN 6 and the FN 7 after it, whole by the end and the sum, kinds `0x62` and `0x64` in voice, after an FN 1 (whose it is) in the same cycle. Either lost: the next cycle (800 ms). Another callsign inside a call (the last call's end was lost) drops the position |
| Distance | From our position, worked out again every 500 ms during the call, so a fix that comes in meanwhile counts. Without ours nothing is shown, the coordinates neither. A call that isn't played shows none |
| Kept | Recent keeps the caller's last distance; Home shows the last call's own |
| APRS | With `CONFIG_APRS_RX` the caller goes into Stations heard by its callsign (`aprs_ysf_heard`, up to 7 characters), played or not, our own call coming back not (our callsign with our radio ID, or with none heard yet: another radio with our callsign is heard, and Recent and Home name it) |

Home's talk line says what goes out: `DN`, `DN+GPS` or `VW`. The resolution is 0.01 minute (about 19 m).

## 6. The radio ID (RID)

### 6.1 What it is and why it must be unique

Every YSF radio sends a radio ID: five characters, each 0-9 or A-Z, in the header's destination and again in
the DCH (4.2). Repeaters, room nodes and other radios keep it with the callsign, and whatever picks out one radio
from another goes by it: lists of radios heard, a node's view of who is on it, a repeater's list of the radios it
lets in. Two radios with the same radio ID look like one radio to all of them: their entries merge, one's calls are
shown as the other's, and a list that admits one admits both.

**Every radio running RadioFoundry therefore has a radio ID of its own, different from every other radio's**, and
nothing a user does can make two radios share one. That is the whole design of this section.

### 6.2 Where it comes from

The radio ID is made from the MCU's factory-unique ID (`hal_chip_t.uid`, 96 bits: set when the chip is made and
different for every chip) and from nothing else:

| Rule | Why |
|---|---|
| Made from the MCU's unique ID | The one value that differs from radio to radio by construction |
| Never stored in the codeplug | A codeplug is copied from radio to radio (a CPS file, zone sharing, a club's file): a stored ID would be copied with it |
| Never typed or set: no menu, no editor field, no debug link command | A hand-set ID is copied from a radio to another sooner or later |
| The same on every start, after every update and codeplug write | It is a function of the chip alone |
| Not carried by zone sharing | Zone sharing never sends the radio's own IDs ([zone-share.md](zone-share.md)) |

### 6.3 How it is made

`core/ysf/ysf_id.c`, `ysf_rid_from_uid`:

1. h = `0x9E3779B9`.
2. For each of the ID's three 32-bit words, lowest first, then the number 3: h = mix(h, word), where mix(h, w) is
   h ^= w; h x= `0x85EBCA6B`; h ^= h >> 13; h x= `0xC2B2AE35`; h ^= h >> 16 (32-bit arithmetic).
3. h modulo 36^5 (60,466,176), written as five base-36 digits, the most significant first, with the digits 0-9 then
   A-Z.

The mixing gives a full avalanche: chips whose IDs differ in one bit (neighbors on a wafer) get unrelated radio IDs,
and every one of the 60,466,176 values is about as likely as any other (`ysfTest` checks both).

| Radios that hear each other | Chance that any two of them share a radio ID |
|---|---|
| 2 | 1 in 60 million |
| 10 | 0.0001 % |
| 100 | 0.008 % |
| 1,000 | 0.8 % |

Five characters is all the field holds: the chance can't be made smaller without changing the format. It is the same
for any maker's radios whose IDs are spread evenly over the field.

### 6.4 A board without a unique ID

A board whose MCU gives no usable unique ID (none, or all zeros or all ones) falls back to a radio ID made the same
way from its DMR ID and radio name (`ysf_rid_fallback`). That one is only as unique as those two, which a copied
codeplug shares, so it is marked everywhere it shows: a `?` after it in Settings > My radio, `ysf.rid_weak=1` on the
debug link, `RADIO_YSF_RID_WEAK` in the radio view. Which boards have a unique ID: their hardware pages.

### 6.5 Where it shows

| Place | Shows |
|---|---|
| Settings > My radio > YSF RID | The radio ID; OK says it is made from the chip and can't be edited |
| Settings > About | `YSF RID:` and the radio ID |
| Debug link | `ysf.rid`, `ysf.rid_weak` |

Home and the last-heard list don't show it: it identifies the radio, not the call, and the owner rarely needs it. A
caller's radio ID shows as `ysf.src_rid` on the debug link.

## 7. Choices

| Choice | Why |
|---|---|
| The engine shares NXDN's memory | One air mode runs at a time; a block of its own cost 1.9 KB of RAM |
| No transmit level, preamble or field-layout settings | The values here are the measured ones; a setting would only let a radio drift from them |
| Transmit and receive DG-ID set apart, each with its own quick tile (8 and 2) | One value both ways kept a gateway's answer on 00 from playing; receive 00 still hears a group on its own DG-ID |

## 8. Scope: what this first version does and doesn't

This is a first version: it covers the basic use a handheld such as the one in 4.2 gives, DN and VW voice direct and through
repeaters with callsign, radio ID and DG-ID, and the room basics (9). Not supported yet:

| Function | Why |
|---|---|
| Periodic Group Monitor presence beacons | Incoming GM beacons (`0x47 / 0x63`) record the station for text messaging (10) and are answered at most once every 12 s only when **Settings > Connections > Answer YSF beacons** is enabled (off by default); periodic background polling is not sent |
| News, voice messages and pictures from a repeater or node | Not written |
| Sending V/D mode 1; data at full rate other than room commands and Group Monitor text messages | Not written. V/D mode 1 is received (3.6) |

Planned next, once this is in the main line:

1. Group Monitor.
2. A repeater's or node's news: voice messages and pictures.

## 9. Rooms (node commands)

A radio controls the room node it hears (a repeater, or a gateway linked to the network) with short data
transmissions, and the node answers with one. The layout is what nodes accept and send; RadioFoundry's proof of
concept was checked against a hotspot gateway's node (status, connect and their replies). Not checked yet with this
code: the radio's bring-up record lists the on-air checks.

### 9.1 The transmission

Data at full rate (FICH DT 1), the same both ways: a header (FI 0) and FN 0 carry CSD1 and CSD2 as a DN header does
(destination with the radio ID, source, downlink, uplink); FN 1 carries the remarks in its first channel (spaces, our
radio ID last) and data bytes 0-19 in its second; each later FN carries 40 bytes, 20 in each channel, space padded.
The two channels of a frame are coded as CSD1 and CSD2 (3.2). FT is the last FN, at most 7; then the terminator
(FI 2). A reply longer than a block (FN 1 to 7: 260 bytes) goes on in further blocks, each counted by BN (two bits,
wrapping), each block's FN 1 starting with a 0x00 before its 19 bytes (259 a block).

A command is a transmission the radio core keys like a short PTT (about 500 ms: preamble, header, FN 0, FN 1,
terminator) and the engine ends by itself; it is refused as PTT would be. On a board whose baseband carries the voice
(`CAP_MODEM_VOICE`), the baseband's encoder runs for a command too and its frames are discarded: a soft modem that
transmits through the baseband's record path gets its samples onto the air only while that path runs.

### 9.2 Commands

A sequence byte (a commercial portable counts it; RadioFoundry sends 0x00), three bytes of command, 0x27 (the model
byte of the radio the layout was recorded from; other radios send their own, [ysf-app.md](ysf-app.md) 2), the
parameters in ASCII, space padded as a commercial portable sends them (checked against an off-air recording), 0x03,
then the byte sum of everything before the sum:

| Command | Bytes 1-3 | Parameters |
|---|---|---|
| Status (DX) | `5D 71 5F` | 10 spaces |
| Connect | `5D 23 5F` | the room's 5 digits and 5 spaces |
| Disconnect | `5D 2A 5F` | 10 spaces |
| Room list | `5D 66 5F` | `01` and the first entry in 3 digits |
| Search | `5D 66 5F` | `11`, the first entry in 3 digits (3 spaces for the first page), and the text in 16 characters, upper case, space padded |

### 9.3 Replies

A node's reply has 0x26 where a command has 0x27. The end is the last 0x03 followed by the byte sum of everything
before that sum (the sum may itself be 0x03, and frames are padded past it). A reply with a frame lost is dropped
whole. Parsed as its bytes come (`core/ysf/ysf_wx.c`), with no buffer for a whole list; the first 80 bytes are kept
for the status fields. A node may first send a short transmission without data (a header and a terminator), then its
reply up to a few seconds later:

| Reply | Bytes 1-4 | Fields |
|---|---|---|
| Status, connect, disconnect | `5D 52 5F 26` (status), `5D 42 5F 26` (connect and disconnect): a commercial repeater's node | [5..22] not read ([5..16] is the node's position, [ysf-app.md](ysf-app.md) 5.2); from [23]: the node's ID (5), its callsign (10), its name (14), the link state, the room's ID (5), its name (16). The state is `12` with no room, `15` in a room on a commercial node, `13` on a hotspot gateway linked to a reflector, and `10` on a gateway when a connect failed (no such room; it is then out of any room): `13` and `15` count as in a room |
| The same, shorter | `5D 51 5F 26`, `5D 41 5F 26` | the same fields from [5] |
| Room list, search | `5D 46 5F 26` | [7..11] the node's ID, [12..21] its callsign, [22] `1` for a search's result, [23..24] rooms on the page, [25..27] in all (a search: the matches); from [29], 50 bytes a room: [1..5] its ID, [6..21] its name, [22..24] its users. A node may pad the page to 20 with blank entries: the page ends at the first entry without an ID, and at the count. Whether it is a search's result is taken from the command sent |

### 9.4 On the radio

| Item | Rule |
|---|---|
| Where | Tools > Rooms (key 0 there, while no zone offer waits), # on Home and quick settings tile 3 on a YSF channel (Tone's place: YSF has no tones), a key set to Rooms (`KEYFN_YSF_ROOMS`). Off a YSF channel: "Rooms: on a YSF channel" |
| The page | Refresh (asks for the status, as OK on the next three rows does), Node, Room, Room ID (the room the node is in, as it said), Connect (the room ID to go to: digits type it anywhere on the page, kept while the radio runs; OK connects), Disconnect, Rooms (the list, 20 a page), Search (text entry; its result pages like the list) |
| Transmitting | As PTT: in dual watch on the selected channel, and a scan ends as PTT ends it |
| Waiting | Until the node answers what was asked: "Waiting..."; "No answer" after 8 s |
| State | `radio_ysf_wx`: the last reply's fields, what was asked; `radio_ysf_wx_room`: the page of rooms. The provider's task writes them, the screens read them under a sequence count. A list shows once it is whole and its end checked: while one comes in over the list held, and after one that broke off, there is none. The list on the screen stays until another is asked for (another station's answer isn't taken); a page asked for and not answered leaves it, so Next page asks for the same page again |
| Memory | The reply's parser runs in the engine's memory (about 0.7 KB); the published state and page of rooms in the radio core (about 0.6 KB) |

## 10. Group Monitor text messages

Group Monitor (`0x47`) packets are built behind `CONFIG_YSF_GM` (on by default with `CONFIG_YSF`) and travel in short
full-rate data transmissions (DT 1), sharing the framing and checksum of 9.1 ([ysf-app.md](ysf-app.md) 4;
`core/ysf/ysf_gm.c`):

| Packet | Bytes 1-3 | Length | Behavior |
|---|---|---|---|
| Beacon | `47 63 5F` / `47 64 5F` | 8+ B (FT 1) | Records the sender's callsign and 5-character radio ID in the heard-peer table (`RADIO_YSF_PEER_MAX` = 8). When **Settings > Connections > Answer YSF beacons** (`UI_SET_YSF_GM_BEACON`, off by default) is enabled, triggers one `47 63 5F` beacon reply after 90 ms (at most once every 12 s while idle) so commercial GM transceivers list the radio |
| Text message | `47 65 5F` | 132 B (FT 4) | 6-character message ID (`000010`..`999990`), two 12-character timestamps, 5-character destination radio ID (`"     "` for All), 10-character destination callsign (`"**********"` for All), 80-character space-padded ASCII body. Messages addressed to All or to our radio ID are stored in the shared text message inbox (`sms_inbox_*()` / `dmrDataMessage_t`, format `DMR_SMS_FORMAT_YSF`), raise `DMR_DATA_EV_SMS_RECEIVED` (`UI_EV_MESSAGE`), and (when addressed individually to us) key an automatic `47 30 5F` acknowledgment 65 ms after the reception ends |
| Acknowledgment | `47 30 5F` | 28 B (FT 2) | Echoes the 6-character message ID together with the original sender's radio ID and callsign. Matching our pending direct transmission raises `"Delivered to ..."` (`UI_EV_MESSAGE_SENT`); otherwise `"No answer from ..."` after 3.5 s |

On the radio, received YSF messages live in the shared **Messages** inbox (`OK`, `2`) with `DMR_SMS_FORMAT_YSF`, update the
status-strip unread counter, and support canned replies (sent back over YSF), `#` to open the composer addressed to the
sender (also from YSF entries in **Recent**), and **New YSF message** (`To: All` or any recently heard YSF station,
presets or **Write...** up to 80 characters). Debug link keys in the `ysf` view section: `ysf.gm_packets`, `ysf.sms_rx`,
`ysf.sms_tx`, `ysf.ack_rx`, `ysf.ack_tx`.

