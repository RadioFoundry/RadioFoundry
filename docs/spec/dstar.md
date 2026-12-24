<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# D-STAR DV

D-STAR digital voice (DV) with its slow data on the air interface ([air-interface.md](air-interface.md)): the air
format, the radio header, voice and data frames, the engine, the radio core's D-STAR mode and the gateway commands.
Switch: `CONFIG_DSTAR`, off by default, which also builds the air interface and the voice codec
([build-config.md](../build-config.md)). A board whose provider can't receive the profile yet builds D-STAR off, as
not written. Which radios could carry it: [feature-matrix.md](../feature-matrix.md). The
codeplug's records: [dstar-codeplug.md](dstar-codeplug.md). Traps: [gotchas 18](gotchas/18-dstar.md).

Sources: the JARL D-STAR standard, "Digitalization Technology Standard for Amateur Radio" (STD 6.0, English edition),
chapter 4.1, chapter 6 and appendices 1 and 2, cited below as "JARL". Written clean room
([CLEANROOM.md](../CLEANROOM.md)). Where the standard is silent, the choice made is stated in place.

D-STAR is a registered trademark of Icom Incorporated. RadioFoundry is not affiliated with or endorsed by Icom.

Code:

| File | Holds |
|---|---|
| `core/dstar/dstar_fec.c` | The header's CRC, convolutional code, interleaver and scrambler; the data frames' scrambling |
| `core/dstar/dstar_frame.c` | The framing both ways: the transmit bit stream, the slow data, the receive deframer |
| `core/dstar/dstar_engine.c` | The engine: the framing on an air interface session, through the shared voice engine |
| `core/dstar/dstar_voice.h` | The voice frame's size and the silence frame |
| `core/dstar/dstar_codeplug.c` | The channel kind and the station record ([dstar-codeplug.md](dstar-codeplug.md)) |
| `core/radio/radio_dstar.c` | The radio core's side: the voice path, the routing, UR, the view and the counters |
| `core/radio/radio_dstar_ur.c` | The link command from a reflector and module as typed, and a UR request's text in its two words: no state, so the UI's host simulator links it and asks by the same rule |

State:

| Part | State |
|---|---|
| Header coding, framing, slow data, the deframer (3) | Written, host tested, checked against headers recorded from two commercial radios |
| The engine on the air interface (2, 5) | Written, host tested, through the soft modem both ways with noise |
| Voice (4) | The 2400 bit/s MBE codec on the PCM voice path, host tested |
| The radio core: mode, PTT, refusals, scan, UR (5, 6) | Written, host tested |
| Home, the D-STAR page, the channel editor, the debug link ([ui.md](ui.md), [debuglink.md](debuglink.md)) | Written, host tested |
| Codeplug channels and the station record, the Codeplug Editor | Written, host tested |
| On air | Untested on air with this code. The HIL tests are written (5.7); see the radio's bring-up record |

## 1. On air

| Item | Value | Source |
|---|---|---|
| Channel | 12.5 kHz | |
| Modulation | GMSK: 2-level FSK through a Gaussian filter, BT 0.5, modulation index 0.5 | JARL 4.1 |
| Rate | 4800 bit/s, one bit a symbol | JARL 4.1 |
| Deviation | ±1200 Hz for a long run of one value | index 0.5 x 4800 / 2 |
| Polarity | Bit 1 is the positive deviation | JARL appendix 1.5 |
| Bit order | Every byte least significant bit first; a pattern written left to right is sent left to right | JARL appendix 1.4 |
| Timing | Continuous, 20 ms frames | |

Buffers in `core/dstar` hold bits in air order: bit i is bit `i % 8` of byte `i / 8`, so a header or data byte is
already in the order it is sent, and a pattern's leftmost bit is bit 0 of its first byte.

## 2. The air interface profile

D-STAR runs as P25, NXDN and YSF do: one air interface session on the board's provider (`board.air`), opened with
`dstar_air_mode`. No board has D-STAR code of its own. What a board gets is what its provider's fit reports for this
profile ([air-interface.md](air-interface.md) 4).

| Field | Value |
|---|---|
| Symbols | 4800 a second, 2 levels. Bit 1 is dibit `01` (the positive level), bit 0 is dibit `11` |
| Shape | `AIR_SHAPE_GAUSS`, parameter 50 (BT 0.5) |
| Deviation | 1200 Hz (`dev_outer_hz`) |
| Timing, bandwidth | Continuous, 12.5 kHz |
| Sync 0 (`DSTAR_AIR_SYNC_RESYNC`) | The resync pattern: 24 symbols, up to 4 errors, 72 symbols into its frame |
| Sync 1 (`DSTAR_AIR_SYNC_FRAME`) | The frame sync: 15 symbols, up to 1 error, `AIR_SYNC_START_ONLY`. The header follows it |
| `sync_every_syms` | 2016: the resync pattern recurs once a superframe (21 frames of 96 bits) |
| Idle | `0x77` (1010), the preamble's pattern |
| `frame_syms`, `lost_frames` | 96, 1 |

| Direction | What the provider does |
|---|---|
| Receive | The provider's own symbols where its chip demodulates the profile. Where the chip gives no symbols at this deviation and sync spacing, the shared soft modem on the provider's receive copy ([air-interface.md](air-interface.md) 6) |
| Transmit | The provider's raw-symbol path, or the soft modem's transmitter with the Gaussian pulse table ([air-interface.md](air-interface.md) 6.2). A chip whose own pulse filter is fixed sends the symbols through that filter and reports `AIR_FIT_SHAPE_APPROX` |

There is no flat FM audio path, no demodulator of D-STAR's own and no per-board calibration for D-STAR.

The framer does not cut D-STAR's frames. The resync pattern is the only pattern that recurs, once in 21 frames, so the
framer could not coast from one frame to the next. The mode sets `air_mode_t.rx_stream` (`CONFIG_AIR_STREAM`,
[air-interface.md](air-interface.md) 5): every received chunk goes to the engine whole, and the deframer (3.4) finds
the frame sync, the header, the frames and the end itself. The profile still lists both patterns, because a soft modem
sets its timing and levels on them.

`dstar_engine_fit` returns the provider's fit for the profile, 0 when the board can't carry D-STAR. `radio_dstar_fits`
is true when the fit has `AIR_FIT_RX` or `AIR_FIT_TX`.

## 3. Framing

### 3.1 Radio header

41 bytes, each sent least significant bit first:

| Offset | Size | Field |
|---|---|---|
| 0 | 3 | Flag 1, flag 2, flag 3 |
| 3 | 8 | RPT2: the destination repeater |
| 11 | 8 | RPT1: the departure repeater |
| 19 | 8 | UR: the station called (`CQCQCQ  ` for a general call) |
| 27 | 8 | MY: the sender's callsign |
| 35 | 4 | MY suffix |
| 39 | 2 | P_FCS, low byte first |

Callsign fields are ASCII, padded with spaces and not terminated.

| Flag 1 bit | Meaning (JARL 4.1.1 c) |
|---|---|
| 7 (`0x80`) | Data. Clear: voice |
| 6 (`0x40`) | Via a repeater. Clear: direct between terminals |
| 5 (`0x20`) | Break-in |
| 4 (`0x10`) | Control |
| 3 (`0x08`) | Emergency |
| 2-0 | Repeater control, auto reply, resend request, ACK, no reply, unrelayable, null |

RadioFoundry sends bit 6 as 5.3 gives and every other flag bit 0. Flags 2 and 3 are sent 0. Received, only bits 7 and
6 of flag 1 are read.

P_FCS is CRC-CCITT, x^16 + x^12 + x^5 + 1, over the first 39 bytes. The standard names the polynomial and its
bit-reversed form `0x8408`, but not the preset or the final inversion. It is the ISO 3309 / X.25 FCS: preset `0xFFFF`,
the reflected polynomial, the result complemented ("123456789" gives `0x906E`). `fec_crc_x25` computes it, the same
function APRS's AX.25 frames use. Headers recorded from two commercial radios check with it (`dstarTest`).

A received field or message is shown with its trailing spaces cut and every byte outside printable ASCII as `?`: such
a byte is a bit error or a radio's own character set, and a control byte would reach the text layer as one of its
codes.

### 3.2 Header coding (JARL appendix 2)

| Step | Rule |
|---|---|
| Convolutional code | Rate 1/2, constraint length 3, from zeroed registers: G1 = 1 + D + D^2, then G2 = 1 + D^2, for each of the 328 header bits least significant first, then two zero bits. 660 coded bits |
| Interleaver | A 24-row matrix filled column by column (coded bit 24c + r in row r, column c; 28 columns in rows 0-11, 27 in rows 12-23) and sent row by row |
| Scrambler | S(x) = x^7 + x^4 + 1 from all ones: s[n] = s[n-4] XOR s[n-7], XORed into the 660 bits as sent. The sequence starts 0000111 0 1111001 0 (`70 4F 93` packed in air order) |

The code is `core/fec/conv.c`, the convolutional code every mode shares. It reads and writes bits most significant
first, so `dstar_fec.c` turns the bit order around it.

The receiver keeps the 660 bits as 4-bit soft values (-7 to 7, 330 bytes) and runs the shared soft-decision Viterbi
decoder over them, reading each coded bit through the interleaver and the scrambler in place. The result carries the
number of coded bits the decoder disagreed with (`hdr_corrected`), 0 on a clean signal. Measured by `dstarTest`: 12
random errors in 660 decode 95 % of the time or more, a 24-bit burst (5 ms) always, and a random quarter of the bits
erased still decodes.

### 3.3 The transmission

| Part | Bits | Content |
|---|---|---|
| Preamble | 64 or more | 1010..., ending on 0 (JARL 4.1.1 a). RadioFoundry sends 640 (5.5) |
| Frame sync | 15 | 111011001010000 |
| Header | 660 | 3.2 |
| Frames, every 20 ms | 72 + 24 | The voice frame (4), then the data frame |
| End | 48 | 32 bits of 1010..., then 000100110101111, then 0 (JARL 4.1.2 h), not scrambled |

Frame 0, the first after the header and every 21st after it (420 ms, a superframe), carries the resync pattern in its
data frame: 1010101010 1101000 1101000, not scrambled. The other data frames carry slow data (3.5), each scrambled on
its own with the first 24 bits of the scrambler sequence (JARL appendix 1.3).

The end pattern takes the data place of the last frame, straight after that frame's voice (JARL 4.1.2 g). A
transmission with no voice frame at all sends the end pattern straight after the header.

After the end pattern the transmitter sends 48 more bits (10 ms, `DSTAR_END_PAD_BITS`), 1100 repeated. A receiver
takes nothing but the pattern as the end, and an air provider that switches its carrier off within a few ms of the
last symbol it was given would otherwise cut the pattern. The bits are not 1010: that is a preamble, and behind a
preamble the end pattern's last 15 bits are a frame sync inverted (3.4).

### 3.4 Receive: the deframer

`dstar_rx_bit` takes one soft bit at a time and keeps the last 64 hard decisions in a window. Patterns are compared
with an XOR and a bit count, in both polarities. The polarity found holds for the rest of the transmission
(`dstar_rx_t.polarity`: +1, or -1 for an inverted signal).

| State | Leaves on |
|---|---|
| Search | 24 bits of preamble (either phase, up to 2 errors) followed by the frame sync (up to 1 error): Header. The resync pattern (up to 1 error): a late entry, Voice from frame 1, not yet confirmed |
| Header | 660 soft bits in: decoded. CRC good: the header is delivered and Voice starts at frame 0, confirmed. CRC bad: Search, so the voice still arrives as a late entry |
| Voice | The end pattern (up to 5 errors in 48, checked at every bit): the transmission ends. At the end of each frame 0, the resync pattern (up to 4 errors in 24). Three missed in a row (1.26 s): the transmission ends as lost |

A late entry hands nothing on until a second resync pattern arrives where it is due, 420 ms later, because noise
matches a 24-bit pattern about once a minute. A late entry whose second pattern does not come is dropped without an
event. Once confirmed, voice frames are delivered from that frame 0 and the header comes from the slow data (3.5).
A message that was whole before the entry was confirmed (an entry in the transmission's first superframe) is
delivered after the first voice frame.

After a transmission of the radio's own, a duplex repeater or hotspot is still sending it: the radio returns to
receive inside that tail, and with two resync patterns left in it the tail would be confirmed as a late entry and
played, a moment of the operator's own voice. The engine therefore calls `dstar_rx_hold_late` when a transmission
of ours ends (`dstar_engine_tx_clear`, `dstar_engine_tx_abort`): for `DSTAR_OWN_TAIL_BITS` (2304 bits, 480 ms) a resync pattern starts no late entry
(`late_held` counts them); a header starts a transmission as always.

A late entry not yet confirmed hands nothing on, and for its 420 ms the deframer still takes a preamble and frame
sync as a transmission's start (`late_dropped` counts the entries given up that way). Without that a pattern matched
in the noise or in a transmitter's key-up shortly before a transmission cost that transmission its header (seen once
in some twenty transmissions from a bench generator).

A provider whose correlator finds the frame sync says so (`air_chunk_t.sync_at` with `DSTAR_AIR_SYNC_FRAME`), and the
engine passes it on (`dstar_rx_sync_hint`): the deframer then takes the frame sync without the 24 bits of preamble
before it. A soft modem needs this. Its bit clock comes from that sync, so the sync's own bits are right and the
preamble's came out on the clock it had before, which can be any: measured, 8 of 60 headers from a duplex hotspot
and 2 of 4 from a bench generator were missed and the transmission joined as a late entry, 21 frames short (or not
at all when it was shorter than two superframes).

The profile's frame sync pattern is the sync behind the preamble's last 9 bits, 24 in all: the 15 bits alone turn up
in voice data. The profile lists the resync pattern and the frame sync twice, as sent and inverted, so that a soft modem has a
pattern to take its clock from when a station is received inverted. An end pattern is 1010 and the inverted
frame sync, and the provider marks every one. So the mark for the inverted frame sync replaces the 48 bits of
preamble a polarity not yet confirmed needs only when the provider's timing was coasting before it
(`AIR_CHUNK_FREE_RUN`: no pattern for longer than their spacing, so no transmission that could be ending). On a
timing already locked it replaces the 24 bits only, and the bits before it are good enough to show an end pattern's
short 1010. Without this an inverted station's header was missed whenever the coasting clock spoiled the preamble
(1 of 14 from a bench generator). A late entry needs its second pattern 420 ms
on, so a tail of up to 900 ms stays silent (a hotspot's measured 750 ms). The cost: a station answering at once
whose header is missed is heard at most one superframe later. The holds count bits, and a provider hands in none
while the channel is squelched, so the engine also caps them by the provider's clock (`dstar_rx_hold_cap`): they
never outlast their time on a quiet channel.

The tail ends with the repeater's end pattern, and a repeater may send more 1010 before it than the standard's 32
bits (a hotspot's did), which the 48-bit rule above then takes for an inverted start: one bad header after each
transmission of ours. For `DSTAR_OWN_END_BITS` (5760 bits, 1.2 s) after a transmission of ours a frame sync in the
polarity no header has confirmed is therefore not taken at all. A station received inverted that answers inside
that time on its first transmission comes in as a late entry.

`dstar_rx_lost` ends a transmission in hand as lost and clears the window. The engine calls it for a hole in the
symbols, a retune and a transmission of the radio's own (5).

The end pattern is 1010 followed by the frame sync's 15 bits inverted, so an end pattern seen while searching reads
as the start of a transmission of the other polarity, and the 660 bits after it as a header that fails its CRC. That
happens when a transmitter sends the end pattern more than once, and when the receiver joins a transmission at its
tail: the radio's own, coming back from a duplex repeater as the radio returns to receive. The receiver therefore
keeps the polarity the last good header had (`known`: a coded header with a good CRC, or a late entry's confirmed
one; normal at start-up). A frame sync in that polarity is taken behind 24 bits of preamble as above. One in the
other polarity is taken only behind 48 bits of preamble, which an end pattern's 32 never are. A station received
inverted whose preamble is caught shorter than that comes in as a late entry on its first transmission, which sets
the polarity for the ones after it.

The end pattern starts in the last frame's data place, and that frame is whole 24 bits before the pattern is. A
frame whose 24 data bits are 1010 with at most one bit off is therefore given to the slow data as lost: it is the
end's start and would otherwise close a message block with three characters of the pattern.

Counters in `dstar_rx_t`: `headers`, `headers_bad`, `slow_headers`, `frames`, `syncs`, `sync_misses` (resync patterns
missing in a confirmed transmission; a late entry that never confirms is not counted, nor is the end pattern in a
resync pattern's place, when the last frame is a superframe's first), `late_entries` (the confirmed
ones), `ends`, `losts`, and `last_corrected` (the corrected bits of the last coded header decoded, good or bad).

### 3.5 Slow data (JARL chapter 6)

The data frames 1-2, 3-4, ... 19-20 after the resync frame join in pairs into ten six-byte blocks a superframe. A
block's first byte is its mini header.

| Mini header | Content | Sent | Received |
|---|---|---|---|
| `0x40`-`0x43` | Message block 0-3, five characters each (20 in all) | Blocks 0-3 of the even superframes, when there is a message | Delivered once, when the last missing block arrives. A block that differs from the one held starts the message again |
| `0x51`-`0x55` | 1 to 5 bytes of the 41 header bytes, in order from the first block after the resync frame (JARL 6.4) | Nine blocks (eight of five bytes, one of one) in every superframe that carries no message | Collected in order and delivered when 41 bytes with a good CRC are in, once a superframe. A missing or foreign block spoils that superframe's copy |
| `0x66` | No data: the whole block is `0x66` | The unused blocks | Ignored |

With a message set, the header repeats every other superframe, so a receiver that missed the coded header has it
within 840 ms. The schedule is RadioFoundry's own: the standard fixes the blocks' format and where the repeated header
starts, not how a radio interleaves them. The receiver depends on no schedule.

Blocks with any other mini header are ignored (7).

## 4. Voice frames

A voice frame is 20 ms of 8 kHz speech in 72 bits (3600 bit/s with its error correction, JARL 4.1.2 b): nine bytes in
air order, byte 0 first, each byte least significant bit first (`dstar_voice.h`). The framing never looks inside a
frame. Voice frames are not scrambled.

The codec is the 2400 bit/s MBE codec on the MBE core ([mbe-2400.md](mbe-2400.md), `core/mbe/mbe2400*`). What the
decoder does with a frame is the codec's:

| Frame | What plays |
|---|---|
| A good frame | Decoded. Each Golay word corrects three errors and detects four ([mbe-2400.md](mbe-2400.md) 3.5) |
| A bad frame | The last good frame repeated up to three times, each 1 dB quieter, then silence |
| The silence frame, `9E 8D 32 88 26 1A 3F 61 E8` | Near silence ([mbe-2400.md](mbe-2400.md) 3.6). It is the frame the standard gives for a lost packet (JARL 6.6) and the frame the transmitter sends when the encoder has none ready (`dstar_voice_silence`) |

Voice frames carry voice only. Slow data travels in the data frames between them.

## 5. D-STAR on a channel

`dstar_engine.c` joins the framing to an air interface session through the shared voice engine (`air_voice`,
[air-interface.md](air-interface.md) 7.1). `radio_dstar.c` is the radio core's side. `radio_sm.c` decides when D-STAR
runs and keys the transmitter through `radio_dstar_air` (`radio_air_ops_t`), as for every air mode.

| Item | Rule |
|---|---|
| Mode | `RADIO_MODE_DSTAR`, a channel's mode only: the board stays in its digital mode with its DMR stack stopped, as for P25, NXDN and YSF. Offered where the provider's fit gives receive or transmit (`radio_dstar_fits`) and the frequency allows a digital mode |
| Channels | A stored channel of kind 6 runs in D-STAR with its own routing ([dstar-codeplug.md](dstar-codeplug.md)). The VFO, and a channel whose mode is D-STAR for now, send `CQCQCQ` direct |
| Bandwidth | 12.5 kHz, whatever the base record says |
| Memory | The engine runs in the memory the air modes share (`radio_air_engine_get`): one air mode runs at a time |
| Receive | Each received symbol is a bit. Its soft value, when the provider gives one, feeds the header decoder; a provider with hard symbols only gives full-confidence bits |
| Lost signal | A chunk flagged as a gap or as no signal ends a transmission in hand as lost (`gaps`): the count of bits from the last resync pattern means nothing across a hole. So does a retune, and a transmission of the radio's own when it starts and when it ends |
| Late entry | The transmission starts at the first confirmed voice frame with blank fields. The header and the message follow from the slow data (`RADIO_DSTAR_LATE`) |
| Scan, dual watch | As the other air modes ([radio-features.md](radio-features.md) 2): a stop holds on a transmission that plays. Nothing is waited for, because every voice transmission plays |
| Station or routing changed | A codeplug key written while the radio is on a D-STAR channel is taken at once, or when the transmission in progress ends (`radio_dstar_apply`) |

### 5.1 What plays

| Transmission | Result |
|---|---|
| Voice (flag 1 bit 7 clear) | Played, whatever its UR, RPT1 and RPT2 say |
| Joined late, no header yet | Played from the first confirmed frame |
| Data (flag 1 bit 7 set) | Shown, not played (`RADIO_DSTAR_DATA`). A late entry that was playing stops when its header arrives and says data |

D-STAR has no group or code a receiver must match, and RadioFoundry adds none: there is no callsign squelch and no
digital code squelch (7). The FM squelch does not gate D-STAR: a transmission starts on the frame sync and a good
header, or on two resync patterns, and noise never plays.

A transmission whose MY is the radio's own MY is marked as the radio's own coming back (`radio_dstar_view_t.own`), as a
gateway's echo test returns it. It is played like any other.

### 5.2 Callsign and PTT refusals

The callsign sent is MY from the codeplug's D-STAR record ([dstar-codeplug.md](dstar-codeplug.md) 3), and only that.
It is never taken from the radio name or the DMR settings, so nothing goes on air under a callsign nobody set for
D-STAR.

| Condition | PTT |
|---|---|
| No MY in the D-STAR record (`RADIO_DSTAR_NO_CALL`) | Refused, `TXDENY_NO_CALLSIGN` |
| No memory for the voice codec (`RADIO_DSTAR_NO_VOICE`, 5.4) | Refused, `TXDENY_NO_CODEC` |
| The provider can't transmit the profile (the fit has no `AIR_FIT_TX`) | Refused, `TXDENY_AIR_NO_TX` |
| The channel is receive only, outside the transmit bands, or anything else that refuses any channel | As on any channel |

`RADIO_DSTAR_NO_CALL` is kept current while the radio is on a D-STAR channel, so the UI can say why before PTT is
pressed.

### 5.3 What PTT sends

| Header field | From |
|---|---|
| Flag 1 | Bit 6 (via a repeater) set when the channel's flag says so, or when the channel's RPT1 names a repeater: not blank and not `DIRECT`. Every other bit 0 |
| Flags 2, 3 | 0 |
| RPT2 | The channel's RPT2. Blank goes out as `DIRECT  ` |
| RPT1 | The channel's RPT1, the same way |
| UR | The UR in force (6): a one-transmission command, else the choice for now, else the channel's. A blank channel UR is `CQCQCQ  ` |
| MY, suffix | The station record's |

The slow data carries the station record's message when it is not blank.

An RPT1 or RPT2 that ends in a space and one letter before the eighth place has the letter moved to the eighth place:
`Q1RP B` goes out as `Q1RP   B`. A repeater's field carries its module letter in the eighth place, and a repeater or
gateway compares all eight bytes with its own. Anything else goes as written.

A header that names a repeater in RPT1 while flag 1 says direct may not be routed, so RPT1 alone sets the flag.

### 5.4 Voice path and memory

Voice runs on the PCM voice path that P25 and YSF VW use (`core/imbe/imbeVoice.c`), started with `imbeVoiceBegin2400`
so that the path codes with the 2400 bit/s MBE codec. `CONFIG_IMBE` builds the path. `CONFIG_IMBE_FULL`, the full-rate
codec behind it, stays out of a build where D-STAR is the path's only user.

| Where the path's memory comes from | When |
|---|---|
| The memory the board's vocoder lends while its DMR stack is stopped (`hal_vocoder_t.lend`) | A board that hosts a vocoder on the MCU |
| A block behind the engine (`radio_air_dv_mem_t`, with the modem's PCM stream's block) | A board with no vocoder to lend, whose DMR modem codes the voice and carries the PCM (`RADIO_AIR_DV_OWN`) |
| None (the lent block is missing, too small or not 8-aligned) | Transmissions are shown and not played (`RADIO_DSTAR_NO_VOICE`), and PTT is refused (5.2) |

A transmission plays once four voice frames are queued, because frames arrive a chunk of symbols at a time. The
decoder conceals a missing frame (4). Beeps, the microphone gain and its limiter are the PCM voice path's, as for P25.

### 5.5 Transmit

| Step | What |
|---|---|
| Prepare | The engine queues the preamble, the frame sync and the header from the configuration in force. The encoder starts, so the first voice frames are ready when the header ends. The frames it makes before the framing asks for its first are skipped but the newest two (`imbeVoiceTxTrim`): left queued they would delay the voice by the preamble and the header for the whole transmission, and the last of them would never be sent |
| Preamble | 640 bits of 1010 (133 ms, `DSTAR_TX_PREAMBLE`). The standard asks for 64. A repeater's or gateway's modem needs the carrier settled and its own bit clock locked before the header, and misses a header that comes sooner; commercial radios send the frame sync about 140 ms after key-up |
| Voice | The framing asks for the next voice frame as the frame on air sends the last of its voice bits, and for the first as the header ends. A frame the encoder has not made by then goes out as the silence frame (`tx_filler`), so the air never runs dry |
| PTT released | The frames the engine holds are sent, then the end pattern in the last frame's data place and the 48 bits after it (3.3) |
| Done | The radio core switches the transmitter off and clears the transmission. A one-transmission UR is dropped then (6) |

The symbols go to the session a frame's worth at a time (96). The header on air is fixed at prepare: a change of UR,
routing or station during a transmission takes effect at the next one.

### 5.6 The view and the counters

`radio_view_t.dstar` (`radio_dstar_view_t`) is the live state. Every task that follows the radio keeps a copy of the
radio view, so the view carries no text:

| Field | Meaning |
|---|---|
| `flags` | `RADIO_DSTAR_ON` the engine runs; `RX` a transmission is being received; `PLAYED` its voice plays; `LATE` its header came from the slow data; `DATA` it is data; `HEARD` a header was heard since the engine began; `NO_CALL` the engine runs and no MY is set; `NO_VOICE` no memory for the codec |
| `tx` | The engine's transmit state (`air_tx_state_t`) |
| `fit` | The provider's fit for D-STAR, 0 for none |
| `heard_gen`, `tx_gen` | Move when the text below changed, so a reader's copy of the view changes with it |
| `repeater`, `own` | The transmission heard: sent via a repeater; the radio's own coming back |
| `ur_mode`, `tx_repeater`, `route_temp` | What PTT sends: where UR comes from (6), whether flag 1 says via a repeater, and whether RPT1 and RPT2 are a choice for now (6) |

The text is fetched by the reader, any task:

| Call | Gives | Stored |
|---|---|---|
| `radio_dstar_heard` | `my`, `suffix`, `ur`, `rpt1`, `rpt2`, `msg` of the transmission heard now, or the last one. A new transmission clears them | One copy in the radio core, kept after the engine ends |
| `radio_dstar_sends` | `my`, `suffix`, `ur`, `rpt1`, `rpt2` as the next PTT sends them | Nowhere: built from the station and the channel's routing, which are loaded into the engine's lent block when the engine begins (`radio_dstar_run_t`). All blank while the engine does not run |

The debug link's `dstar` section prints both under the same keys as the view's (`dstar.my`, `dstar.tx_ur`).

`radio_dstar_stats` adds the counters: the air counters every air mode keeps (`radio_air_counts_t`), the deframer's
(3.4), `gaps`, `begins`, `begin_fails`, the polarity found last and the last header's corrected bits.

### 5.7 Debug link, HIL and the bench

The `dstar` and `dstar_rx` view sections ([debuglink.md](debuglink.md) 3.7) carry the view and the counters of 5.6
with the voice path's counters, and `DL_CMD_DSTAR` ([debuglink.md](debuglink.md) 3.34) sets UR as 6 does. The station
is written as a codeplug key, so the debug link has no command for MY.

The HIL tests (`tests/hil/test_dstar.py`, feature `dstar`) use them:

| Test | Needs | Checks |
|---|---|---|
| The feature list, the view's keys, the mode switch, UR | The radio | `DSTAR` is listed where the build and the provider's fit have it; the engine starts and stops with a mode change for now; every form of UR of 6 shows in what PTT sends |
| The station | Opt-in (a codeplug write, `--callsign`) | MY, the suffix and the message written to the D-STAR record show as what PTT sends without a restart |
| PTT refused without a callsign | Opt-in (RF, a codeplug write, `--dstar-mhz`) | With the record taken away PTT never keys and says `no_callsign` |
| Receive from the bench | Opt-in (RF, `--dstar-mhz`) | A transmission with its header, a late entry and an inverted one, each heard with its fields |
| Transmit off air | Opt-in (RF, `--dstar-mhz`) | The radio's transmission decoded by the bench, calling CQ and with the echo command |

`tools/bench/dstartool.py` is the bench's side: `gen` writes a transmission as symbols for the bench's 2-level
transmitter, and `decode` reads one back from symbols or from a discriminator capture. It is built on
`tools/dstar_ref.py`, not on `core/dstar`, so a bench run checks the firmware against a second implementation of the
standard.

## 6. UR and gateway commands

UR is D-STAR's talk target. `radio_req_dstar_ur(mode, ref)` sets it from the radio (`radio_dstar_ur_t`), on a D-STAR
channel only. In dual watch that channel is the selected one, which the receiver tunes first when it is on the other
([radio-features.md](radio-features.md), dual watch). Nothing here writes the codeplug.

| Mode | UR | Lifetime |
|---|---|---|
| `RDSTAR_UR_CHANNEL` | The channel's own (`CQCQCQ` unless the codeplug says otherwise) | Drops any choice below |
| `RDSTAR_UR_CQ` | `CQCQCQ  ` | For now |
| `RDSTAR_UR_REPLY` | The MY of the last transmission heard with a header, as received, on any D-STAR channel since the radio started. Refused when none was heard | For now |
| `RDSTAR_UR_LINK` | The link command for the reflector and module given | One transmission |
| `RDSTAR_UR_UNLINK` | Seven spaces and `U` | One transmission |
| `RDSTAR_UR_ECHO` | Seven spaces and `E` | One transmission |
| `RDSTAR_UR_INFO` | Seven spaces and `I` | One transmission |

Two more modes of the same request are not a UR. `RDSTAR_RPT1` and `RDSTAR_RPT2` replace the channel's RPT1 and RPT2
for now with the text given (the debug link's way to route a transmission through a repeater or a hotspot on a
channel without stored routing; no screen sends them). The text is a field as typed, set as the channel editor sets
one (5.2: the module letter moved to the eighth place). RPT1 `DIRECT` or blank is direct; flag 1 follows RPT1 alone.
The first of the two starts from the channel's own fields, so one can be changed without the other. The view's
`route_temp` is set while they hold, and they last as a UR for now does. `RDSTAR_UR_CHANNEL` leaves them.

| Lifetime | Rule |
|---|---|
| For now | Until another channel is taken (of any mode, the VFO too; dual watch's looks don't count), or `radio_req_clear_temporary` (`BACK` on Home). The radio view's `temporary` is set while it holds. On a stored channel whose mode was changed to D-STAR for now, `radio_req_clear_temporary` undoes the mode too, so D-STAR stops |
| One transmission | The next transmission that keys sends it. When that transmission is cleared, UR is the choice for now again, else the channel's. A refused PTT keeps the command |

A request the radio core can't take (not on a D-STAR channel, no caller to reply to, text that is not a name and a
module) sounds the deny beep and changes nothing. `radio_dstar_link_ok(text)` says from any task whether a link text
would be taken, by the same rule after the same trip through the request, so a screen can ask before it announces a
command (the D-STAR page does, [ui.md](ui.md) 2.6).

The commands are common practice on amateur D-STAR gateways, not part of the D-STAR standard. A gateway may answer
some, all or none of them:

| UR | Command |
|---|---|
| The reflector's name padded to 6 characters, the module letter 7th, `L` 8th (`REF030CL`) | Link the repeater to that reflector's module |
| `       U` | Unlink |
| `       E` | Echo test: the gateway plays the transmission back |
| `       I` | Information: the gateway says what it is linked to |

A gateway compares all eight bytes, so a command's letter must be in the eighth place.

`RDSTAR_UR_LINK` takes the reflector and module as typed:

| Typed | Sent |
|---|---|
| `REF030C` | `REF030CL` |
| `REF030CL` (the closing `L` already on), `ref030c` (lower case), `REF30 C` (a space before the module) | `REF030CL` |
| `REF1C`, `REF30C`, `REF1CL`, `REF1 CL` (a short number) | `REF001CL`, `REF030CL`, `REF001CL`: the number is filled out to three digits |
| A name that is not three letters and one to three digits (a repeater's callsign, up to 6 characters) and a module | The name padded to 6, the module, `L` |
| Text with no module letter, or a name longer than 6 characters | Refused |

Reflectors are named with three letters and three digits. Left as typed, `REF1  CL` names a reflector called `REF1`,
which no gateway knows.

The request carries seven characters without their spaces, the longest a name and its module need. Text of eight
characters ending in `L` after a module letter (`REF030CL`, `Q1RP  CL`) is a command typed whole and goes without
its `L`; any other text is cut to seven. So a name that is not a reflector's is typed as name and module (`Q1RP C`,
`Q1RPC`) or whole at eight characters: in `Q1RPCL` the `L` is read as the module of `Q1RPC`.

A stored channel may also hold a command as its UR, which then goes with every transmission on it
([dstar-codeplug.md](dstar-codeplug.md) 2.3).

## 7. What is not implemented

| Function | State |
|---|---|
| DD mode (high-speed data) | Not written. The profile is DV's |
| Fast data (mini headers `0x8x`, `0x9x`) | Not read, not sent |
| GPS and D-PRS in the slow data (mini headers `0x3x`) | Not read, not sent. No position goes out in a D-STAR transmission |
| Digital code squelch (mini headers `0xCx`) and callsign squelch | Not written: every voice transmission plays (5.1) |
| Sending a data transmission, break-in, emergency and the control flags | Never sent. Received, the data bit is read and the others are ignored |
| Automatic reply, resend requests, ACK | Not written |
| Sending or showing flags 2 and 3 | Sent 0, not read |
| A transmit message per channel, or a list of messages | One message, the station record's |
| Registration with a gateway, DTMF commands, a repeater list or a callsign directory | Not written. UR is typed, chosen from the helpers of 6 or stored on the channel |
| D-STAR in the hotspot (MMDVM) | The hotspot refuses the mode ([mmdvm-protocol.md](mmdvm-protocol.md)) |

## 8. Tests

| Test | Checks |
|---|---|
| `tests/host/dstarTest.c` | The CRC, the scrambler sequence, header coding and the slow data blocks against `tests/vectors/dstar.txt`; the Viterbi decoder against random errors, bursts and erasures; whole transmissions through the deframer: clean, inverted, late entry, a ruined header, errors, a lost carrier; the silence frame sent with no codec; a fuzz loop; received fields as text; two headers recorded from commercial radios; where the end pattern goes; the repeated header through a whole transmission |
| `tests/host/dstarEngineTest.c` | Two engines on two made-up providers, each the other's far end, a chunk at a time: a transmission heard whole with its header, message and voice in order; an encoder that stalls, covered with silence and no underrun; a late entry; an inverted signal and hard symbols only; a key-up with no voice; a hole in the symbols; a data transmission shown and not played; refusals and an abort. Then a transmission through the soft modem's transmitter (the Gaussian pulse), a modeled discriminator tap and the soft modem's receiver, with rising noise |
| `tests/host/radioCoreTest.c` (`radioCoreTestDstar`, `radioCoreTestAirDstar`) | The radio core with D-STAR as the build's only air mode, and beside every other air mode: a far D-STAR engine on the fake provider, the station and a stored channel's routing through the real codec, the voice path in the lent memory, the refusals, UR's lifetimes, a UR changed during a transmission, a zone scan that holds on a late entry |
| `tests/host/debuglinkDstarTest.c` | The debug link's view sections, the D-STAR command and the counter reset |
| `tests/host/uiFlowTest.c` | The D-STAR screens ([ui.md](ui.md)) |
| `tests/hil/test_dstar.py` | On the radio (5.7) |
| `tests/host/dstarCodeplugTest.c` | The codeplug codec against `tests/vectors/channel-modes.txt`, the cleaning of every byte value, loading from tags, what a rewrite keeps, the station record ([dstar-codeplug.md](dstar-codeplug.md)) |
| `tests/host/imbeVoice2400Test.c` | The PCM voice path on the 2400 bit/s codec: encode, decode, and back to the full-rate codec. `imbeVoice2400OnlyTest` is the same file built without the full-rate codec |
| `tests/host/mbe2400Test.c` | The codec ([mbe-2400.md](mbe-2400.md) 6) |
| `tools/dstar_ref.py --self-test` | The independent reference for the header coding, against itself and the CRC catalogue. `make -C tests/host run-dstar` also fails when `tests/vectors/dstar.txt` differs from what the reference writes |
| `site/tests/modes.test.mjs` | The Codeplug Editor's D-STAR module against the same codeplug vectors |

`tools/dstar_ref.py` is written another way than the C, from the same standard: bit lists, an MSB-first CRC register
over the bits as sent, the printed interleaver matrix, and the scrambler figure's seven registers simulated one by one.
