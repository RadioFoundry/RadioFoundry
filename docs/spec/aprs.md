<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# APRS

APRS (Automatic Packet Reporting System) on RadioFoundry: our position, status and messages as AX.25 UI frames in
Bell 202 AFSK on FM; positions over DMR to an APRS gateway ID; automatic beaconing from several trigger sources; a
KISS TNC on the host port (and on TCP port 8001 in USB network mode); the iGate rules, with the APRS-IS connection
held by a host helper or by the radio's own client (`tcp-services.md` 4, 7); and, on radios that can sample their
received audio, a demodulator, a station list, messages to us and a digipeater.

Code: `core/aprs` (portable, host tested). On FM, APRS is a source of the packet layer (`core/packet`,
[packet.md](packet.md)): the AX.25, HDLC, AFSK and KISS codecs, the frame queue, the radio core's packet job in
`core/radio/radio_sm.c`, the receive path and the host's KISS output are the layer's. The board's tone path is behind
`hal/hal_afsk.h`, the UI in `core/ui/ui_aprs.c`, the debug link in `core/debuglink/debuglink_aprs.c`, the
host helper `tools/aprs_gate.py`. Build switches: `CONFIG_APRS` (the engine, and positions over DMR with
`CONFIG_DMR`), `CONFIG_APRS_AFSK` (AX.25 on FM; the two ways out are in section 2), `CONFIG_APRS_RX`, `CONFIG_APRS_IGATE`, and on the USB network link
`CONFIG_NET_KISS` and `CONFIG_NET_APRSIS` (`docs/build-config.md`). Where our position comes from is the position
service's ([position.md](position.md)); DMR GPS Info and LRRP use it too and need no APRS.

Sources (all public, read for the formats only; no implementation was used as a source, `CLEANROOM.md`):

- AX.25 Link Access Protocol for Amateur Packet Radio, version 2.2 (TAPR, 1998): address field, UI frames, FCS,
  bit stuffing (sections 3, 6).
- APRS Protocol Reference 1.0 (APRS Working Group, 2000), "APRS101", and the APRS 1.1 and 1.2 addenda: data types,
  positions (plain and compressed), Mic-E, status, messages and acks, the third-party format, tocalls, paths,
  position ambiguity.
- The KISS TNC protocol (Chepponis and Karn, 1987): framing, escapes, the command bytes.
- aprs-is.net: "IGate Design", "q Construct", "Connecting to APRS-IS" (login, passcode, filters).
- SmartBeaconing as published by Tony Arnerich KD7TA and Steve Bragg KA9MVA (HamHUD), released for anyone to use.
- BrandMeister's APRS documentation: the location service IDs (the retired 5050-5059 and the MCC999 gateway) that turn Motorola (LRRP) and
  Hytera position reports into APRS positions ("Position reports of Hytera and Motorola radios can be forwarded to
  APRS", wiki.brandmeister.network/index.php/APRS, last edited 2020-07-03).
- Bell 202: 1200 baud, mark 1200 Hz, space 2200 Hz, NRZI (a 0 bit is a tone change).

Black-box oracles (never read for code): Direwolf decodes the WAV that `aprsTest --wav` writes
(`tests/host/aprs_wav_check.sh`) and the radio's transmission on the SDR bench (section 13); APRSdroid, Xastir or
aprx can stand in.

## 1. What each radio does

| Feature | Needs |
|---|---|
| FM AFSK transmit | `CONFIG_APRS_AFSK` and `board.afsk->tx_*` (5.1) |
| FM AFSK receive, station list, digipeater, messages to us | `CONFIG_APRS_RX` and receive audio: `board.afsk->rx_*`, or FM receive audio on the PCM stream (`AUDIO_TAP_FM_RX`) (5.3) |
| Positions over DMR (LRRP / UDT) | `CONFIG_APRS` with `CONFIG_DMR`, on a DMR channel |
| KISS TNC on the host port (UDP 3334 and TCP 8001 in network mode) | `CONFIG_APRS_AFSK` (TX path; RX frames only with RX) |
| iGate | RX for RF -> IS; IS -> RF messages only once RX exists |
| Position | the position service ([position.md](position.md)): the board GPS, host NMEA or the fixed position |

What a board provides:

| Path | AFSK transmit | AFSK receive | GPS |
|---|---|---|---|
| RF chip with a tone generator (AT1846S) | The tone generator retuned per symbol | FM receive audio on the PCM stream (`AUDIO_TAP_FM_RX`, 5.3) | `CAP_GPS` |
| HR_C7000 | 8 kHz PCM through the modem's prompt FIFO into the FM modulator ([modem-hrc7000.md](modem-hrc7000.md) 8.4) | The modem's FM receive audio, ungated (8.5) | `CAP_GPS` |
| No tone path written | None (DMR positions still work) | None | `CAP_GPS` |

[feature-matrix.md](../feature-matrix.md) shows which radios have AFSK transmit (`APRS`) and receive (`APRS_RX`).

Everything is host tested. On the SDR bench (section 13): positions over DMR (LRRP and UDT) decode, and FM AFSK
decodes with a valid FCS.

## 2. Model

The engine (`core/aprs/aprs.c`) runs in the radio task: `aprs_tick` from `radio_sm_poll` every 25 ms. The UI, the
debug link and the host link reach it through the "any task" calls, which take a lock the radio task sets up
(`aprs_set_lock`, the scheduler suspended for short copies). Settings and codeplug reads take the storage mutex and so
happen outside that lock.

The engine sends through two backends. Each has its own switch and works without the other:

| Part | Switch | File | Holds |
|---|---|---|---|
| Engine | `CONFIG_APRS` | `aprs.c` | the settings, the beacon triggers, the view, "Send position now" |
| AX.25 on FM | `CONFIG_APRS_AFSK` (needs `APRS` and `FM`) | `aprs_ax25.c` | the callsign, our frames for the packet layer, status and messages, the host's frames in APRS mode and APRS-IS lines, what is heard |
| Positions over DMR | `CONFIG_APRS` with `CONFIG_DMR` | `aprs_dmr.c` | the LRRP or UDT report to the gateway ID (section 8); turns on the DMR data core |

- `CONFIG_APRS=y` needs at least one backend; the build stops otherwise.
- `CONFIG_APRS_RX`, `CONFIG_APRS_IGATE`, `CONFIG_NET_KISS` and `CONFIG_NET_APRSIS` need `CONFIG_APRS_AFSK`.
- The halves share one state block (`aprs_int.h`). The engine calls the AX.25 half through `aprs_ax25_*`, which are
  empty inline functions when it isn't built. Calls other modules make into it (`aprs_send_message`,
  `aprs_host_frame`, ...) answer "nothing there" the same way, so callers need no switch.
- The AX.25 half is the packet layer's APRS source (packet.md 2). Every tick, and whenever the identity or the
  settings change, it gives the layer how its frames go, where it listens and the TNC's setting
  (`aprs_ax25_push`).
- With one backend built, "Send via" is not asked: a beacon goes the way there is, whatever the setting stored by
  another build says. The settings record is the same in every build.
- Without the AX.25 half: no callsign, APRS frequency, path, messages or station list; no packet layer and no
  packet job in the radio core; the host port takes NMEA lines only (`$...`, no KISS decoder).

Pure parts, each with host tests in `tests/host/aprsTest.c`: in `core/packet`, `ax25.c` (addresses, frames, TNC2
text), `hdlc.c` (FCS, bit stuffing, NRZI symbols, the receive deframer), `afsk.c` (the tone plan for TX, a
correlator demodulator with a PLL for RX) and `kiss.c`; in `core/aprs`, `aprs_fmt.c` (APRS formats in and out), `aprs_beacon.c` (when to send),
`aprs_igate.c` (gating and digipeater rules). `tests/host/aprsRadioTest.c` runs the engine with the radio core on a
fake board whose AFSK output is demodulated back to frames, in a build without DMR; `radioCoreTestAprsDmr` runs it
with the DMR backend alone.

## 3. Rules

- Transmit is off by default. Automatic beacons need Tools > APRS > Automatic beacons; "Send position now" works
  without it.
- A callsign is required: the debug link's test call, else Settings > My radio's radio name, else the codeplug's
  radio name; its first word, upper case, 3-6 letters and digits with a digit after the first character, not N0CALL.
  Our SSID comes from the APRS settings (7 by default). No callsign: nothing goes out, the page says why.
- RF only on amateur frequencies: the APRS frequency must be in 144-148, 222-225, 420-450 or 902-928 MHz and in a
  band the board transmits in; else the reason is "not amateur" and nothing is keyed.
- A hard minimum of 30 s between automatic beacons (`AUTO_MIN_S`), 10 s for any configuration
  (`APRS_MIN_INTERVAL_FLOOR_S`), and "send now" pressed again within 5 s is ignored.
- Frames from the host (KISS) must carry our callsign (any SSID) as the source and are rate limited: a burst of 3,
  then one per 10 s. In packet mode the TNC takes them instead (packet.md 5): any frame type, the same source rule,
  a duty cycle in place of the burst limit.
- CSMA before every RF transmission (section 6); our own PTT always wins (an APRS transmission is aborted, the
  channel restored).
- iGate transmit (IS -> RF) only for messages to stations heard directly in the last 30 minutes (section 9.1).

## 4. Frames

### 4.1 What we send

- Position: `!` (or `=` when messaging is on), plain `DDMM.mmN/DDDMM.mmW` with the symbol, or compressed (base 91,
  the default), course / speed when known, altitude `/A=` when known, then the comment (the codeplug APRS record's
  comment if any). Position ambiguity 0-4 blanks digits as APRS101 chapter 8 says.
- Status: `>text` (40 characters).
- Messages: `:ADDRESSEE:text{NN` (67 characters), acks `:ADDRESSEE:ackNN`; ours retried at 30, 60 and 120 s
  (3 tries) until the ack. The composer can omit the message number (one transmission, no retry or acknowledgment)
  and append a position snapshot as ` @DD.DDDDN DDD.DDDDW` in the message text. Both are per-message choices; requesting
  an acknowledgment is on and including position is off when the composer opens. A position needs a current GPS, host
  or fixed source. Its text counts toward the 67-character limit; a message that cannot fit is refused.
  The send API accepts printable ASCII text and rejects control bytes. An incoming `rej` stops retries without
  reporting the message as acknowledged.
- Messages > New APRS message appears when APRS is built and our callsign is set. A station in Stations heard has a
  Message action that fills its callsign. The composer asks for an AX.25 callsign with optional SSID, then sends a
  localized preset or typed text through `aprs_send_message`. Presets fold accented letters to printable ASCII; typed
  text holds at most 67 characters. The callsign editor holds at most nine characters (six for the call, a hyphen and
  up to two for the SSID). Received APRS messages appear in Messages; replies use APRS. DMR replies use DMR, and
  Settings > Connections > Message format selects only a DMR encoding. A new outgoing APRS message replaces one still
  awaiting acknowledgment. `aprs_send_message` refuses a message when the RF path is blocked.
- Path: none, WIDE1-1, WIDE1-1,WIDE2-1 (the default), WIDE2-1, WIDE2-2. Set on the APRS page (section 10), over the
  debug link, or in the codeplug's APRS record (section 11).

### 4.1.1 Arithmetic

No libm: the 32-bit math library costs flash on every board and nothing here needs it.

| Value | Method | Accuracy |
|---|---|---|
| Compressed speed byte `round(ln(knots + 1) / ln 1.08)`, at most 89 | table of the lowest speed for each byte value | the formula's byte for all 65536 speeds (the nearest tie is 0.0007 of a step away) |
| Compressed speed read back `1.08^k - 1` | squared table, 32-bit mantissas | the formula's knots for every byte |
| Compressed altitude read back `1.002^n` feet, as meters | the same table method, Q24 | within 1 m |
| Distance (haversine, 6371 km) and bearing | float polynomials (sine and cosine to the 13th and 12th power, arctangent to 1e-5 rad); past a quarter of the globe the arc to the antipode, subtracted from pi | distance under 1 m below 1 km, 14 m to 100 km, 150 m beyond; bearing within the rounding to a whole degree for stations 20 m or more away |

The bearing uses `x = sin(dp) + 2 sin(p1) cos(p2) sin(dl / 2)^2`, which has no cancellation, so a station tens of
meters away gets a true bearing. The longitude difference is wrapped to the short way round first.

### 4.2 Tocall

Destination `APRDF?`. The [APRS device identifier list](https://github.com/aprsorg/aprs-deviceid) allocates `APRDF?`
to RadioFoundry as one entry, so APRS apps and aprs.fi name the firmware, not yet the radio. The sixth character tells
the radios apart: each board's `board.toml` sets it (`aprs_tocall`, [board-registry.md](../dev/board-registry.md)), and
`tools/boards.py check` keeps it unique. A character stays with its radio for good, so the list can later name the
model per character. `0` is no radio: the host tests build without a board. The debug link shows the tocall in use as `aprs.tocall`.

### 4.3 Received (RX builds)

Positions (plain, compressed, with and without timestamps), Mic-E (the destination field's latitude and message bits,
longitude, speed and course from the information field), objects, items, status, messages, third-party packets,
queries, weather and telemetry recognized by type (not decoded further).

Third-party packets (`}SRC>DST,PATH:info`, how an iGate puts APRS-IS traffic on RF): a message or ack inside one is
handled as from SRC (`aprs_ax25.c`, `third_party_in`). It is kept, matched to our pending message and acked under SRC; the
ack goes to SRC on our own path. One level only. A packet from our own call is ignored. Nothing else inside is
decoded: the station list keeps the iGate, the station actually heard, so an Internet station never counts as heard
on RF for the iGate rules (section 9.1).

## 5. The radio side

### 5.1 hal_afsk

`hal/hal_afsk.h`: `tx_start(tones, nbits, baud, mark, space, level)` plays a symbol string (one bit per symbol,
1 = mark), `tx_busy`, `tx_stop`; `rx_rate_hz`, `rx_start`, `rx_read`, `rx_stop` deliver received audio samples.
A board with a receiver that decodes the packets itself (an option board's TNC) also sets `rx_frame`: the core takes
its AX.25 frames (FCS checked and removed) from `rx_start` to `rx_stop`, as well as any audio; `rx_rate_hz` and
`rx_read` may then be 0 and NULL. `board.afsk` is NULL on boards without a tone path. A board that can only receive
sets the `rx_*` members and leaves `tx_start` NULL. Without a transmit path the reason is "no AFSK" and only DMR
positions go out. The optional `tx_ready` returns false while the board can't send AFSK, for example when a unit
carries an RF part without the tone path. The core checks `tx_ready` before keying up, so a refusal never leaves a
bare carrier on air.

### 5.2 Transmit

The radio core keys the transmitter in FM, then the board switches the tone at each symbol boundary (a timer at the
baud rate), with phase continuity where the hardware allows, and keeps the RTOS out of its symbol interrupt. While
AFSK runs, the radio core leaves the transmitter alone (`status()` returns its cached reading). The level (0-100, 50
default) sets the deviation around the board's nominal (about 3 kHz peak at 25 kHz bandwidth). A board whose transmit audio
rises with frequency sends the 2200 Hz tone louder than the 1200 Hz one; it gives the mark tone's gain over the space
tone's (`afsk_mod_mark_gain`, Q12, HR_C7000 boards `hrc_afsk_board_t.mark_q12`), so both tones deviate the same on the
air. The level then sets the space tone's deviation. `tests/hil/test_aprs.py` measures on air the phase continuity across a tone change, the deviation the level
gives, the mark / space flatness and the TX delay (section 13). Each board's tone path is on its hardware page (the table in
section 1).

### 5.3 Receive

Received FM audio comes from one of two places (the packet layer's receive path, `packet.c` `rx_service`):

1. The board's own AFSK receive path: `hal_afsk_t.rx_start`, `rx_read`, `rx_stop` at `rx_rate_hz`, set with
   `HAL_AFSK_RX_RATE()`: a rate over the build's `AFSK_RATE_MAX` ([build-config.md](../build-config.md)) fails the build. The HR_C7000 boards
   have one (shared `hrc_afsk`): the modem's FM receive audio at 8 kHz, not squelch gated
   ([modem-hrc7000.md](modem-hrc7000.md) 8.5). While it runs the
   speaker plays FM through the HR_C7000 instead of straight from the RF chip. A board whose RF chip demodulates FM
   and feeds the modem's audio input gives a listen route instead (`hrc_afsk_board_t.listen`, attached by
   `hrc_board_attach`), run around the path's start
   and stop. The hook turns the modem's copy on (`hrc_fm_rx_copy`), holds the RF chip's audio output on at a fixed
   level, and moves the speaker to the modem's playback of the copy (`hrc_fm_rx_play`), which follows the squelch and
   the volume. The demodulator then gets the same level with the squelch closed, the volume at zero or the APRS audio
   muted. A board whose receive audio reaches an
   MCU ADC pin samples it from a timer interrupt into `drivers/audio/adc_pcm`, a ring that `rx_read` returns as
   signed PCM with the pin's bias tracked out; such a path is not squelch gated either. The optional `rx_stats` counts the
   blocks taken and the blocks lost because the radio task read too late (`aprs.rx_src_blocks`, `aprs.rx_src_lost`).
   A board with `rx_frame` hands over decoded frames instead, read on the same polls.
2. Otherwise FM receive audio on the board's PCM stream, when its audio tap has `AUDIO_TAP_FM_RX` (`hal_audio_tap.h`):
   8 kHz, de-emphasized, squelch gated. An HR_C6000 puts it on I2S; that stream exists only while the FM
   feed-through is on, so the volume knob at zero mutes the amp but leaves the feed-through and the RX gain alone. The
   shared stream (`core/usbaudio/audio_mux.c`) gives APRS a ring of its own (1024 samples, 128 ms) next to a USRP
   session's, keeps the stream running while APRS asks for it, and drops whole 20 ms blocks when the radio task reads
   too late.

The path runs while the receive setting is on, the radio receives FM on the APRS frequency (`aprs_cfg_freq`: the
region's, or the custom one) and no APRS transmission is under way. Anywhere else the stream is left alone: a
repeater channel's audio isn't APRS, and battery saving would be blocked for nothing. While it runs, battery saving
(`radio-features.md`) stays off: a sleeping receiver misses packets, and the squelch closes only after 300 ms of
noise readings over the line (`RADIO_SQL_CLOSE_POLLS_APRS`) instead of 50 ms. A board whose decoder audio doesn't
follow the squelch (`hal_afsk_t.rx_ungated`: the path stays open while it runs) skips that hold, and the squelch closes
as on any channel. When the path listens on the user's channel (packet mode, packet.md 6) the hold applies only
while the demodulator detects a data carrier (`packet_rx_squelch_hold()`), because that channel carries voice too and
a 300 ms hold played noise after every voice transmission. A start the board's path refuses (no memory, its audio busy) is tried again 1 s later (`RX_RETRY_MS`), not on every tick, since each try routes the
receiver and back; `aprs.rx_start_fails` counts them. On air, a packet's tones
at full deviation pushed the AT1846S noise reading over the line for a poll or two, the squelch closed, and the
squelch gated audio cut the packet in pieces: the preamble in one opening, the frame in the next.
`packet_rx_listening()` says whether the path runs.

The radio core stops the path when it tunes away from the APRS frequency or out of FM, before the board changes mode
(`radio_sm.c` `tune`, `packet_rx_release()`): on the HR_C7000 a P25, NXDN or YSF engine can't start while the path
holds the FM receive copy interrupt (`dmr_glue.c` `air_take`).

The **mute** setting (`aprs_cfg_t.mute`, the APRS page's "Mute APRS audio", `CONFIG_APRS_RX`) keeps the speaker
silent on the APRS frequency in FM while the squelch is open, unless Monitor holds it open (`radio_sm.c` `outputs`,
`aprs_mute_hz()`). The receive path must keep its audio, so it depends on where the board's decoder reads it:

| Board | How the core mutes |
|---|---|
| `hal_radio_t.speaker_mute` set | `speaker_mute(true)`: the speaker silent, `audio()` left on. For a decoder whose FM audio passes the path `audio()` gates (an I2S tap behind the FM feed-through) |
| no `speaker_mute` | `audio(false)`: for a decoder that takes the FM audio before the speaker path (the board's own AFSK input) |

A muted signal doesn't light the screen (`radio_view_wakes`). The green LED and Stations heard are unaffected, and a
second receiver's speaker isn't held off by a muted carrier.
Off by default.

The receive setting and messaging default to on when the radio can receive (`packet_can_receive()`: the build has
`CONFIG_APRS_RX` and one of the two paths exists).

The demodulator (`afsk.c`): 8-48 kHz samples, a correlator per tone with hysteresis and a PLL that tightens once a
flag is seen. Integer arithmetic only: the float version's soft-float square roots and divisions took most of the
CPU of an HR_C7000 board (no FPU) at 8 kHz.

Two decision paths run side by side on the same samples, each with its own correlators, clock and HDLC decoder: one
on the audio as received, one after a high pass (two first-order stages at 700 Hz). A frame either path finds is
delivered once: the second copy (same length and FCS within a quarter second) is dropped. The correlators span one bit,
so their passbands are wide, and audio under the tones leaks into the mark correlator. A receiver on an HR_C7000 board getting a flat
transmitter at a strong level had 320-400 Hz 1-10 dB under the tones in its receive audio and decoded 50-80 % of
the frames with one path; with both, 12 of 12 (measured). The high pass alone costs weak signals (its phase
shift between the tones moves the tone edges), which is why the received path stays. Both paths together take about
6 % of that CPU at 8 kHz.

The mixers multiply in 32 bits; a 64-bit multiply is a library call on some cores. The high passed path swings to
about twice full scale, and further as the filter's coefficient nears 1 (a faster rate or a lower corner). A build
whose `AFSK_HPF_HZ` is too low for its `AFSK_RATE_MAX` fails to compile, rather than letting the product wrap: with
the firmware's 9,600 Hz limit the corner must be at least 115 Hz.

Host sweep (`aprsTest --sweep`, frames decoded of 100, noise over the full band):

| Audio | 10 dB SNR | 12 dB | 14 dB | 20 dB, 350 Hz 3 dB under the tones |
|---|---|---|---|---|
| Flat | 96 | 100 | 100 | 100 (one path: 7) |
| De-emphasized (flat transmitter, 750 us receiver) | 98 | 100 | 100 | 99 (one path: 57) |
| Pre-emphasized (pre-emphasizing transmitter, flat receiver) | 11 | 51 | 76 | 92 (one path: 0) |

Squelch gated audio loses the start of a transmission until the squelch opens; the sender's TX delay (flags before
the frame) covers that. The debug link's `aprs.rx_peak`, `rx_bits` and HDLC counters
tell missing audio from a demodulator that finds no frame.

A possible later step on an HR_C6000 board: its RX RAM carries the same audio ungated so packets
below the squelch could be decoded. That needs a board receive path (1 above) reading the RAM 31 times a second.

## 6. RF transmission

APRS's frames go out as the packet layer's retuned job (packet.md 4) with APRS's source settings (packet.md 2). When
a frame waits and the radio is idle (no PTT, no call heard or sent, no zone or VFO scan, no hotspot, no monitor, no TX
inhibit, battery not critical), the radio core takes the job (`packet_tx_take`: our queued frames, 1 flag between
them, a TX delay of flags before, 3 after), and:

1. LISTEN: tunes the APRS frequency (25 kHz, or 12.5 kHz when narrow is set), 50 ms to settle, then 100 ms slots with
   p-persistence 64/256 while the squelch is closed; gives up after 10 s (`rf_busy`, retried later).
2. KEYUP: keys the FM transmitter on the APRS frequency at APRS's own power level when one is set (`aprs_power`:
   n = the board's level n - 1), else at the radio's current level (a temporary change included, as for PTT).
   `aprs.tx_power` on the debug link is the level it will use. 25 ms.
3. SEND: `board.afsk->tx_start`; at most 6 s.
4. Back: transmitter off, the user's channel retuned exactly as it was.

While keyed, Home keeps the selected channel on screen. Its status pill says "TX APRS" and its activity says
"SENDING", without elapsed or remaining TX time. The ordinary status and activity return when the APRS job ends or is
aborted.

During dual watch, the job temporarily interrupts the watch and sends on APRS's configured frequency regardless of
which channel is selected or tuned. A call on either receiver defers the job. A second receiver is stopped during the
job. After the channel is restored, dual watch resumes its normal listen dwell; a second receiver is engaged again. A
short look at the other channel finishes before a job starts. Zone and VFO scans still defer APRS transmission until
they stop.

PTT, a channel change or any request other than beeps, DMR focus and settings aborts it (`rf_failed`, the frame
retried after 15 s, 3 tries). A failure counts in `rf_failed` and names its step in `rf_fail`: `aborted`, `no_key`
(the transmitter didn't key), `no_afsk` (`tx_start` refused), `timeout` (the tones didn't finish in 6 s). The settings save waits while a job is pending.

A frame the queue has no room for is dropped and counted in `aprs.txq_dropped`, whatever its source: our beacon,
status or ack, a digipeated frame, a message from APRS-IS or a host frame. Our own message is the exception: the
message stays pending and is offered again on the next tick, so a full queue only delays it and isn't counted. The
digipeater and the IS -> RF gate mark a frame seen (section 9.1) before the queue takes it, so a refused frame's
repeat within the 30 s window is dropped as a duplicate, without another try. The dedup design keeps that: a
digipeater sends a packet once, and a repeat heard over another path is not a second chance.

## 7. Position and triggers

The position is the position service's ([position.md](position.md)): its source setting and the fixed position
are in Settings > Location and serve DMR GPS Info and LRRP as well. The engine reads
`position_fix` every tick; GPS and host fixes carry speed and course. Host NMEA (`$GPRMC`, `$GPGGA` with valid
checksums) comes from KISS SetHardware 'N' or a bare `$` line on the host port.

Triggers (`aprs_beacon.c`), all under the hard minimum:

| Trigger | Default | |
|---|---|---|
| Interval | 10 min when beacons are on | 0 = none |
| SmartBeaconing | on | slow 5 km/h -> 30 min, fast 90 km/h -> 3 min, linear in between; corner pegging: a turn sharper than 28 degrees + 400 / speed sends after 30 s |
| Distance | off | after moving N meters |
| After PTT | off | after our own transmission (the user's PTT, not a DMR data burst list), if the last beacon is 2 min old |
| Manual | | "Send position now" (UI, debug link) |
| Boot | off | the first position after power-up |

Without a known speed SmartBeaconing falls back to the interval. The defaults are an open decision (section 14).

## 8. Positions over DMR

Built with `CONFIG_APRS` and `CONFIG_DMR`. Send via (AFSK / DMR / Both; DMR always in a build without the AX.25 half): DMR
positions go out when the radio is on a DMR channel with the call stack running,
as a private data call to the destination ID (default 310999). With dual watch only while the receiver is on the
selected channel (or a second receiver holds the other one). A beacon due elsewhere (dual watch looking at the other
channel, a scan hop, an FM channel) waits for that up to `APRS_DMR_WAIT_MS` (30 s) and goes out as soon as the
receiver is back; only then does it count as failed. BrandMeister's APRS gateway is a private ID
"MCC999", with MCC replaced by the master's MCC (310999 for US masters, 204999 for a Dutch one). 310999 works from any master; your own master's prefix
(`<MCC>999`) is recommended. The old 5057 is retired (<https://news.brandmeister.network/gps-5057-destination/>,
<https://wiki.brandmeister.network/index.php/APRS>). The default is stored as 0 (`aprs_dmr_dst`), so a radio that kept
it follows a later default; any other ID is stored as it is.

5057 was the default of earlier builds, and they stored it. Other networks have listed it as their own position
destination, and the radio can't tell a leftover from a choice, so it never changes a stored 5057. The destination is a
key of the codeplug's settings area ([codeplug-settings.md](codeplug-settings.md) 3), so a CPS can show and set it. At
start-up the radio writes the key of a stored destination other than the default (`aprs_dst_publish`), and the
Codeplug Editor warns about 5057. Set it there, or over the debug link: `aprs set dmr_dst <MCC>999`.

- Motorola LRRP triggered location report (the default): UDP port 4001, built by `dmrLrrp.c`.
- ETSI UDT location (`dmr_udt` on): `dmrDataBuildUDTLocation`. BrandMeister forwards the position reports of Motorola
  (LRRP) and Hytera radios to APRS, so use LRRP, not UDT, for BrandMeister.
- The position in either report has the ambiguity setting applied (`position_blur`, [position.md](position.md) 3), as
  the AX.25 packets and the other DMR reports do.

### 8.1 LRRP details

An unsolicited report carries request ID 00000001 (no request came). BrandMeister's gateway accepts it with no ARS
registration. Checked on master 3102 through a hotspot: each report to 310999 appeared on APRS-IS as
`<callsign>-7>APBM1D,<callsign>,DMR*,qAR,<callsign>:=<lat>/<lon>[<name> D` (SSID and comment from the BrandMeister
profile, tocall APBM1D).
The retired 5050-5059 IDs chose the SSID and icon; whether MCC999 does is unverified (HIL step, section 13). The APRS settings
on BrandMeister's self care page set the comment.

### 8.2 Positions heard over DMR

Some radios of other makes send their DMR APRS position as an NMEA sentence over UDP port 10110 (compressed UDP/IP
header, SAP 3), as a private data call or to a talkgroup, usually to the APRS gateway's ID (BrandMeister's <MCC>999,
e.g. 310999). As on FM, where every station heard goes into the list, the data service hands each one heard on the
channel to the radio core whoever it is addressed to (only control station passthrough, our own repeated back and a
compressed header for a host behind the radio, DAID 1, are left out; `dmr-data.md` 3; the stock radio sends DAID 0).
The core parses it with `nmea_parse_unchecked` and puts a position with a fix into the station list through
`aprs_dmr_heard`, as a caller's GPS Info. The packet has no callsign and a data call no talker alias, so the station
is named by the DMR ID database (`dmr_iddb_lookup`: its callsign, the record's first word) when the ID is in it,
else by the DMR ID. BrandMeister names the same report on APRS-IS by the callsign registered for the ID, with the
SSID set in SelfCare; no SSID is made up here. What one stock radio sent on air:
`$GPRMC,...,3000.0000,N,8700.0000\0,W,...,A` with no `*hh` checksum, a NUL before `,W`, a NUL from the pad after the
sentence, and the longitude with 4 integer digits. The checksum is optional here (the packet's CRC-32 covered it,
but one that is given is checked), NULs are skipped, and the coordinates are read as numbers, so 8700.0000 is 87
degrees (anything past 90 / 180 degrees, or an integer part too long to scale, is refused, as in `nmea_parse`). Time
and date are not used. Like a caller's GPS Info, it does not depend on the APRS receive setting (`rx_on`, which is
the FM decoder's). Host tests: `aprsTest` (`test_nmea_unchecked`: input classes, the 90 / 180 degree, 60 minute,
32-bit and length edges, a seeded fuzz and a metamorphic check against the strict parse), `dmrDataServiceTest`
(`testNmeaPosition`: the packet heard on air rebuilt with placeholder IDs, its blocks and CRC-32 matching the ones
heard; the packet classes, ports and payload lengths) and `radioCoreTestAprs` (`test_dmr_aprs_position`: through the
radio core into the station list).

## 9. Host port: KISS TNC

With Tools > APRS > KISS on USB, the host link claims KISS frames (0xC0) and `$` lines on the USB serial port (and on
UDP port 3334 in USB network mode, where the host port runs over the network). The host link's TNC mode
(`HOSTLINK_TNC`) holds while frames flow and ends after 30 s idle, like the hotspot and CPS modes.

Port 0 only. DATA frames are checked (section 3) and queued for RF; TXDELAY, PERSIST and SLOTTIME are accepted and
ignored (APRS's own CSMA applies; the TNC honors them, packet.md 5); SetHardware 'G' carries an APRS-IS line, 'N' an NMEA sentence. To the host:
received frames (RX builds) as KISS DATA, and lines for APRS-IS as SetHardware 'G'.

The serial port and KISS over TCP ([tcp-services.md](tcp-services.md) 4) share one KISS decoder. While one input is
in the middle of a frame, the other's bytes are dropped and counted (`kiss.contended`), and that frame is lost. An
input silent for 1 s, or a TCP client that closes, frees the decoder. The serial port keeps track of its own frames
meanwhile, so a `$` or a debug link frame is taken only between them.

Frames from the host share the packet layer's RF queue with our own (section 6, packet.md 3): without the KISS TNC
the longest frame (8 digipeaters, 256 B of information) and a message with a 3-hop path fit together, but not two of
the longest. A frame that doesn't fit is dropped and counted (`aprs.host_dropped` and `aprs.txq_dropped`).

Output to the host goes to the serial port, or to KISS over TCP or APRS-IS while one of them takes the output. Frames
change hands only whole: a frame the serial port has begun is finished there first.

### 9.1 iGate

The rules are in firmware (`aprs_igate.c`, after aprs-is.net "IGate Design" and "q Construct"); the APRS-IS TCP
connection is in the host helper `tools/aprs_gate.py`, which logs in with the callsign and passcode, applies a
filter, and passes lines both ways as KISS SetHardware 'G' frames (serial port or UDP 3334), or, in USB network mode,
in the radio's own APRS-IS client (`CONFIG_NET_APRSIS`, `tcp-services.md` 7), which carries the same lines.

- RF -> IS: never a packet whose path holds TCPIP, TCPXX, NOGATE or RFONLY, nor a query; a third-party packet is
  gated as the packet it carries unless that one came from the Internet; the line gets `,qAR,<our call>`; each
  packet once per 30 s.
- IS -> RF (`igate_tx`, off): only messages and acks, to a station heard directly in the last 30 minutes, from a
  station not heard on RF in the last 10 minutes, not seen in the last 30 s; sent as `}SRC>DST,TCPIP,OURCALL*:info`.
- Our own beacons to APRS-IS (`to_is`): `CALL>APRDF?,TCPIP*:info` over the same channel.
- Digipeater (RX builds, off): fill-in (WIDE1-1 only) or wide (WIDE1-1 and WIDE2-N), also our own call in the path;
  our call inserted before the WIDE entry, marked used (traced), the hop count decremented; duplicates suppressed
  for 30 s.

### 9.2 Packet mode

With KISS mode set to Packet (`CONFIG_PACKET_TNC`), the host port and the air are the packet layer's KISS TNC
([packet.md](packet.md) 5): any AX.25 frame from the host on the selected channel. What changes for APRS:

- The host's DATA frames, TXDELAY, P, SLOTTIME and TXTAIL go to the TNC (`aprs_host.c`); SetHardware 'G' and 'N'
  stay APRS's.
- Automatic beacons, Send position now, messages, iGate (both ways) and the digipeater send nothing: each would key
  on a channel that isn't APRS's. APRS's block is "packet mode" (`APRS_PACKET`), and the APRS page says so. Setting
  KISS mode back to APRS restores them; nothing queued in one mode goes out in the other.
- UI frames with no layer 3 heard on the packet channel still update Stations heard and messages to us.
- The APRS page and `aprs.pk_block` show why the TNC can't send (its reasons as APRS names them); `aprs.pk_hz` is the
  channel's frequency.

## 10. UI

Tools > APRS (`ui_aprs.c`): the body shows the callsign and frequency, why nothing can be sent (no callsign, no
frequency, not amateur, no AFSK), the position and its source, the next beacon and the count sent. Rows: Send
position now, Automatic beacons, Frequency (region: N America 144.390, Europe 144.800, Australia 145.175, New Zealand
144.575, Japan 144.660, China 144.640, Custom; OK steps to the next. The step after China opens a frequency entry
on the row, with the VFO's digit rules (`ui_freq_entry_*`, the board's receive bands) in a buffer of its own (quick
settings can open over the page, and Split types into the VFO's), and the hint "0-9 type  OK set  Back": OK sets the
typed frequency and Custom; OK with nothing typed keeps the custom frequency set before, or with none steps on to
N America; Back takes back a digit, then leaves the entry with the region unchanged; another key leaves the entry
and does its own job. From Custom, OK wraps to N America), Power (As channel, then each of the board's levels), Path (the
digipeater path of RF packets: None, WIDE1-1, WIDE1-1,WIDE2-1, WIDE2-1, WIDE2-2; OK steps to the next and WIDE2-2
wraps to None), Interval (Off, 1, 2, 5, 10, 30 min), SmartBeaconing, Send via (AFSK, DMR, Both), KISS on USB, Stations
heard (RX builds: the list, most recent first, dimmed when heard through a digipeater; a station with a position shows
its distance and compass point from ours, `position_now` as DMR GPS Info uses it, "14.5 km NE" by `sb_range`,
left out first when the row is too narrow, and nothing without a position on either side; that row's age is the
position's, `pos_ms`, else the last packet's. An object's or item's position is not stored as its sender's; a
station's position is dropped at 24 h, `STATION_POS_MS`, so its age never wraps). On a radio without
`board.afsk`, Power, Path and SSID are dimmed, and so is Frequency unless the build receives APRS. SSID (the last
row, so the rows above keep their digits): 0-15, OK steps up and wraps 15 to 0, a long OK steps down.

With `CONFIG_PACKET_TNC`, **KISS mode** (APRS, Packet; 9.2) is the row above SSID, so the rows above it keep their
digits; dimmed while KISS on USB is off, and OK then says "KISS on USB is off". In packet mode the body adds
"Packet mode: APRS waits." and, when the host's frames can't go, the selected channel's reason (`pk_block`:
not FM, not amateur, scanning). The gallery's `aprs_packet` shows it.

The page shows the rows the build has:

| Build | Rows left out | Body |
|---|---|---|
| Both backends | none | callsign and frequency, why RF is blocked, position, next beacon, count |
| No `CONFIG_DMR` | Send via | the same |
| No `CONFIG_APRS_AFSK` | Frequency, Power, Path, Send via, Stations heard, SSID; "KISS on USB" reads "NMEA on USB" | position, next beacon, count |

The digit keys follow the rows shown. Where the position comes from, the fixed position and "Send in DMR calls" are
in Settings > Location ([position.md](position.md) 6).

Selecting a heard station opens `aprs-station`, a scrollable detail list. The UI keeps its callsign,
not its row index, and resolves the current station through `ui_svc_aprs_station_find` on each draw. New packets
can reorder the heard list without changing the open station or Message recipient. Message is the first row and
opens the composer with that callsign. The remaining rows show distance and compass direction when both positions
exist, heard age, Direct or Via digipeater, position age when different from heard age, speed in km/h and course
when the retained position has them, symbol table and code, the retained comment/status text, and packet count.
Unknown speed and course have no row. Text is limited to the engine's 24-byte field; no digipeater identity or
additional comment text is retained. Detail rows scroll with Up / Down and do not perform actions. If the station
is evicted, the screen says "No longer in list" and Message still addresses the saved callsign. This detail code
and the saved callsign are guarded by `CONFIG_APRS_RX`; the engine storage is unchanged.

**Inbound message notification (`CONFIG_APRS_RX`).** When `ui_svc_aprs_msg_poll` (called every UI pass from
`ui_svc_poll`) sees `aprs_view_t.msg_serial` advance, it fires `UI_EV_APRS_MESSAGE` with the sender's callsign and
message text. `handle_event` in `ui_app.c` raises a `UI_BANNER_APRS_MESSAGE` banner (8 s, `BANNER_MS`) that shows
"APRS message from <callsign>" in the title and the message text in the body, wakes the backlight, and plays a
message tone and vibration alert if those are on. `msg_serial` is an integer that wraps; `ui_svc_aprs_msg_poll` saves
the last-seen serial in a static variable and fires only when it changes, so duplicates and retries produce no
additional events. The engine sets `msg_serial`, `last_msg_ms` and `last_msg_from` in `message_in` when a non-duplicate
message addressed to us is accepted (`CONFIG_APRS_RX`, guarded).

**Home screen last-activity (`CONFIG_APRS_RX`).** `draw_activity` reads `aprs_view_t.last_msg_ms` via
`ui_svc_aprs_view`. When `last_msg_ms` is non-zero and either `radio_view_t.last_rx_ms` is zero or
`last_msg_ms + 2000 >= last_rx_ms` (the APRS reception caused the squelch to close, within the squelch tail), the
activity line reads "APRS: <callsign> <age>" instead of the generic "Last activity Xm ago". The 2 s threshold
accounts for the FM squelch tail between packet decode and squelch close.

The rest (symbol, comment, digital destination, ambiguity, iGate, digipeater, fixed altitude) is set over the
debug link (`rfoundry_debug.py aprs set`) and later by qdmr through the native codeplug.

## 11. Settings

`settings_t` (`core/settings/settings.h`), taken only when `aprs_stored` is 1, else the defaults: `aprs_flags`
(TX, SmartBeaconing, compressed, after PTT, boot, KISS, narrow, RX), `aprs_flags2` (iGate, iGate TX, messaging, UDT,
to APRS-IS, mute; the DMR and YSF position bits are the position service's), `aprs_region`, `aprs_ssid`, `aprs_freq_hz`, `aprs_dmr_dst`, `aprs_interval_s`, `aprs_distance_m`,
`aprs_symbol`, `aprs_path`, `aprs_level`, `aprs_power` (0 = the radio's current level, n = the board's level n - 1),
`aprs_txdelay`, `aprs_misc` bits 0-3 (via, digipeater), and outside the block `cp_flags` bit 3 (`SETTINGS_CP_PACKET`:
KISS mode Packet, 9.2; `aprs_flags2` is full). The position fields in the same record (`aprs_lat`,
`aprs_lon`, `aprs_alt_m`, `aprs_pos_src`, the DMR GPS Info flag, `aprs_misc` bits 4-7) are the position service's
([position.md](position.md) 5): APRS never changes them, and its save keeps them. The codeplug's APRS record 1 (EEPROM 0x1588,
64 bytes each) gives the SSID, path, symbol, comment, frequency and ambiguity when present; its fixed position
is not used. Of these the radio takes the comment, the path, the SSID and the frequency.

The path, the SSID and the frequency live in both places, and the one changed last wins, each on its own:

- Codeplug to radio: `aprs_cp_path` holds what was last taken from the record, bits 0-2 the path (`aprs_path_t` + 1)
  and bits 3-7 the SSID (+ 1); 0 = none yet (`settings_aprs_cp_path` / `_ssid`). When the record's path or SSID
  differs from it, it replaces `aprs_path` or `aprs_ssid` and is stored there. Checked at start-up and whenever the
  codeplug serial changes (a CPS write). A path that isn't one of the five (another callsign, a second entry without a
  first) is left alone. The frequency's marker is `aprs_cp_freq`, an 8-bit hash of the frequency
  (`settings_aprs_freq_mark`, 2-255; 0 = none yet, 1 = a record without a frequency seen). A frequency
  in the record (0x37, in either form of [open-firmware-cps.md](open-firmware-cps.md) 7.3.8; 0 = none) whose mark
  differs becomes the region with that frequency, else Custom with the frequency in `aprs_freq_hz`. One outside
  the ham bands is taken too: the APRS page then says why nothing is sent. Two frequencies with the same mark only
  cost a CPS change to the second being missed; the radio keeps its own. On the first look the radio keeps
  its region and frequency, N America included, and only marks the record's frequency as taken: the frequency may be a
  revert channel no one meant for APRS, and firmware before the marker ignored the field. A record without a frequency
  is marked 1 on the first look, so a frequency a CPS writes there later is taken. The mark is the frequency's, not the
  bytes', so the same frequency in the other form is no change.
  `cp_flags` bit 2 (`SETTINGS_CP_APRS_FREQ`) says the first look is done, by firmware that reads both forms. Firmware
  that knew only the BCD form read the CPS's binary one as none, or as another frequency when its bytes are BCD digits
  by chance, and marked that; it leaves the bit 0. So the first start-up after such firmware is a first look too, and
  an update doesn't move the radio's frequency. A codeplug written before that start-up is only marked as well.
- Radio to codeplug: a change of the path, SSID or frequency on the APRS page posts a storage job
  (`aprs_to_codeplug`) that rewrites what differs in the record (the two path entries, callsign 0x00 padded with an
  SSID byte; the SSID byte at 0x08; the frequency in use, a region's too, at 0x37) and sets `aprs_cp_path` and
  `aprs_cp_freq` to match. No record is made when there is none: the radio then keeps them in the settings only. A
  change over the debug link stays in the settings. While the job runs, the record and its markers can differ for a
  moment: the codeplug check waits until the job is done, so a newer change on the page isn't taken back.

The SSID marker uses `aprs_cp_path`'s upper bits, so a record from before it reads "none yet" and the codeplug's SSID
is taken once at the first start-up, unless it is 0: that first time a 0 is marked as taken and the radio keeps its own
SSID (a byte no one set would otherwise drop the SSID from every packet). A later CPS write of another SSID is taken.

Defaults: TX off, region N America, SSID 7, symbol `/[`, path WIDE1-1,WIDE2-1, compressed, interval 10 min,
SmartBeaconing on, level 50, TX delay 300 ms, via Radio, destination 310999; messaging and RX only on boards with a
receive path.

## 12. Size

The flash and RAM cost of `CONFIG_APRS` and `CONFIG_APRS_RX` per radio is in [feature-matrix.md](../feature-matrix.md).
`CONFIG_DMR_GPS` costs about 2.2 KB flash. A build with `CONFIG_APRS_AFSK=n` (positions over DMR only) leaves out
AX.25, the tone plan, KISS, messages and the receive path.

## 13. Tests

Host: `make -C tests/host` runs `aprsTest` (spec vectors: AX.25, FCS, stuffing, KISS, every APRS format, NMEA, the
triggers, the iGate rules, a modulate / demodulate loop; `--sweep` prints the decode rate against SNR, `--wav DIR`
writes `aprs_test_44k1.wav` with three frames) and `aprsRadioTest` (the engine with the radio core: beacons on the
air decoded back, the minimum interval, CSMA on a busy channel, PTT cutting a transmission, the not-amateur block,
manual and after-PTT triggers, KISS and NMEA from the host, messages with acks, the station list, digipeating and
the iGate both ways, the DMR position source, a packet as AFSK audio through the PCM stream into the station list
only on the APRS frequency; the packet layer and the TNC, packet.md 9). `usrpNetTest` checks the stream's APRS ring. `adcPcmTest` checks the ADC ring and a
packet sampled as 12-bit readings off mid-scale, decoded by the demodulator at 9600 Hz. `tests/host/aprs_wav_check.sh` feeds the WAV to Direwolf's `atest`
when it is installed (a black-box check).

HIL (opt-in, `tests/hil/test_aprs.py`, README there): `--allow-rf --allow-service-stop --aprs-call CALL` (a licensed
operator's callsign, set as the RAM-only test call; SSID `--aprs-ssid`, default 15).

Where the AFSK tests transmit, so nothing reaches the APRS network: the custom region on `--aprs-test-mhz`
(a simplex frequency the operator may use, away from the APRS network: 144.390 would be digipeated and gated to
APRS-IS, and every regional APRS frequency is refused), no path, the radio's lowest power (checked through `aprs.tx_power` before keying;
6 RF says APRS keys at the radio's current level). Each transmission is about 0.6 s. Every APRS setting touched is
saved and put back once the queued frames and message retries have gone out on the test frequency.

1. Position, status, message: a bench board decodes Bell 202 / AX.25 itself while the radio sends (an FM receive
   job with APRS decode: frames with a good FCS and their tone measurements, no I/Q). Asserted: a valid FCS,
   `CALL-SSID>` the radio's `aprs.tocall` with no digipeaters, the payload (position within 1e-4 degree, `>status`,
   `:ADDRESSEE:text{N`), `aprs.rf_sent` +1, the radio back on its channel, deviation peak 2.0-4.5 kHz, twist under
   6 dB. Printed: mark and space deviation, TX delay (flags before the frame). The position is sent from the DMR
   channel and from the FM VFO.
2. Digital: on the DMR test channel the position goes to `--aprs-dmr-dst` as an LRRP report and as a UDT location;
   the bench modem's listener hears the header and blocks, the test checks the CRCs, the IPv4 / UDP 4001 / LRRP or
   UDT NMEA layers and the position (within 2e-5 degree). Passed on air (a 70 cm DMR channel, color code 2, 50 mW).
3. Still manual: BrandMeister (`aprs set via dmr` through a BrandMeister repeater or hotspot; the position on aprs.fi
   with the SSID BrandMeister assigns, and the LRRP request ID question, 8.1) and KISS (`aprs set kiss 1`,
   `tools/aprs_gate.py --port PORT --kiss-tcp 8001`, or in USB network mode the radio's own KISS port 8001; a position
   from APRSdroid / Xastir goes out on RF).

Results (SDR bench): DMR LRRP and UDT pass. AFSK decodes off air with a valid FCS on each kind of board with a tone
path, with twist under 1.5 dB and continuous phase (about 6 to 15 degrees residual); the tone level is set per board so
the peak deviation stays near 3 kHz (a transmitter limits at 5.1 kHz peak). `test_aprs.py` on the 2 m amateur band
is still to run on the HR_C7000 boards. Per-radio levels and results are in the hardware specs.

## 14. Open decisions

- Default triggers: SmartBeaconing on with a 10 min interval fallback, after-PTT and boot off.
- The LRRP request ID and token for unsolicited reports to BrandMeister; whether LRRP answers should use the APRS
  position when there is no GPS; whether Settings > Location > Send position should drive APRS.
- Receive from the HR_C6000's ungated RX RAM (5.3).
- Settings and debug link section / command numbers may need renumbering when merged with other branches.
- Packet mode: the open decisions are in packet.md 10.

Future, not done:

- 9600 baud APRS (G3RUH FSK, scrambled NRZI direct FM): needs a flat (discriminator / modulator direct) audio path
  and an FSK modem; a tone generator path can't do it. Not planned for now.
- Settings > Location tied to APRS; GPS Info in the hotspot's own transmissions.
