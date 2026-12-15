<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# Packet layer

The packet layer moves AX.25 frames between the air (1200 baud Bell 202 AFSK on FM), the host's KISS port and the
protocols that use them. APRS ([aprs.md](aprs.md)) and the KISS TNC (section 5) are its sources. They decide what to
send and check it. The layer queues the frames, builds a transmission, and has the radio core key it. It runs the
receive path and passes frames back. It decides nothing about what a frame means.

Code: `core/packet` (portable, host tested): the codecs `ax25.c`, `hdlc.c`, `afsk.c` and `kiss.c`; the layer
`packet.c`; the TNC `packet_tnc.c`. The radio core's side is the packet job in `core/radio/radio_sm.c` (`pk_*`). The
board's tone path is behind `hal/hal_afsk.h`.

Sources (all public; `CLEANROOM.md`): AX.25 2.2 (TAPR, 1998) for frame formats, I, S and U frames, which carry a
PID, the address field and the FCS; the KISS TNC protocol (Chepponis and Karn, 1987) for DATA, TXDELAY, P, SLOTTIME,
TXTAIL, FULLDUPLEX and the p-persistent CSMA algorithm; Bell 202.

## 1. Switches

| Switch | Set by | Builds |
|---|---|---|
| `CONFIG_PACKET` | derived: on with `APRS_AFSK` or `PACKET_TNC` | the codecs, the queue, the job, the host output |
| `CONFIG_PACKET_RX` | derived: on with `APRS_RX` | the receive path (section 6) |
| `CONFIG_PACKET_TNC` | the user (default `= APRS_AFSK`, needs `APRS_AFSK`) | the KISS TNC (section 5), the larger buffers (section 3) and the layer's parts only the TNC uses: the duty cycle, the stale frame drop and TXTAIL (section 3), on-channel CSMA (section 4) |

A derived switch set by hand stops the build. `CONFIG_PACKET_TNC=n` builds clean and leaves APRS as it was: APRS sets
none of the TNC-only fields, so without the TNC they stay zero and their code is left out. The TNC
needs `APRS_AFSK`: its setting is on the APRS page and the callsign comes from APRS's identity (section 5).

## 2. Sources

A source (`packet_src_t`: `PACKET_SRC_APRS`, `PACKET_SRC_TNC`) tells the layer how its frames go
(`packet_src_set`, `packet_src_cfg_t`) whenever that changes, and queues frames with `packet_send`.

| Field | APRS | TNC |
|---|---|---|
| `block` | its reason (aprs.md 3), else 0 | its reason (section 5), else 0 |
| `hz`, `narrow` | the APRS frequency, its bandwidth setting | the channel's transmit frequency and bandwidth |
| `on_channel` | no: retune, no subtone | yes: no retune, the channel's subtone |
| `settle_ms` | 50 | 0 |
| `persist`, `slot_ms` | 63, 100 | the host's P and SLOTTIME (defaults 63, 100) |
| `txdelay`, `txtail` | the APRS TX delay setting, 0 | the host's TXDELAY and TXTAIL |
| `level` | the APRS level | the APRS level |
| `power` | the APRS power setting (0: the radio's current level) | 0: the radio's current level, as PTT |
| `tries`, `retry_ms` | 3, 15 s | 1 (the host retries) |
| `stale_ms` | 0 (never) | 10 s |
| `duty_ms` | 0 (no cap) | 30 s in 60 s |

A frame is taken only while its source's `block` is 0. APRS's block includes "packet mode" while the TNC is on
(aprs.md 9.2), so the two never send at once.

## 3. Queue and transmission

One queue for all sources, in order. `packet_tx_take` takes the head frame's source and as many of that source's
frames back to back as the tone buffer holds: its TXDELAY of flags before (never fewer than 8), one flag between
frames, its TXTAIL of flags plus 3 tail flags after. With a long preamble and a long frame the preamble shrinks to 8
flags; a frame that can't fit at all is dropped (`rf_failed`). A frame that doesn't fit waits for the next
transmission.

| Buffer | Without the TNC | With the TNC |
|---|---|---|
| Queue | 2 frames in 480 bytes | 4 frames in 1344 bytes |
| Tones | 512 bytes (4096 symbols, 3.4 s) | 768 bytes (6144 symbols, 5.1 s) |
| Host output ring | 512 bytes (256 without `PACKET_RX`) | 1024 bytes |

With the TNC, two frames of 256 bytes of information and no digipeaters (274 bytes with the FCS, at most 2630
symbols stuffed) fit after a 300 ms TXDELAY (360 symbols).

The queue packs its frames in one pool, each behind a header (length, source, tries; with the TNC also the time it
was queued), so a short frame takes only its own size. Without the TNC the pool holds the longest frame (8
digipeaters, 256 bytes of information) and one of APRS's messages with a 3-hop path (121 bytes), but not two of the
longest; with it, four of the longest. A frame the queue has no room for is refused (`packet_send` returns false):
APRS counts it in `aprs.txq_dropped` (aprs.md 6).

A failed try's wait (`retry_ms`) ends once, at the first poll after it (`packet_poll`); its time is not compared
again later, where 24.8 days on it would read as still to come.

How a transmission ends (`packet_tx_done`, `packet_tx_result_t`): sent; busy (no clear slot in 10 s); aborted;
`no_key`, `no_afsk` or `timeout` (the step that failed). A sent frame is dropped. A failed one is kept for another
try after the source's `retry_ms`, up to `tries`; a source with one try loses it at once. A frame waiting longer than
its source's `stale_ms` is dropped and counted busy.

**Duty cycle.** With `duty_ms` set, the keyed time of the source's transmissions in any 60 s
(`PACKET_DUTY_WINDOW_MS`) stays under it. A transmission that would pass it waits and is checked again a second
later; each wait counts once in `duty_holds`. Sent, aborted and timed-out transmissions count; one that never keyed
doesn't.

## 4. The radio core's job

`radio_sm.c` runs one job at a time (`packet_job_t`, phases `PK_LISTEN`, `PK_KEYUP`, `PK_SEND`). It starts one when
the radio is idle (no PTT, no call heard or sent, no zone or VFO scan, no hotspot, no monitor, no TX inhibit, battery
not critical) and `packet_tx_pending` says one waits.

1. LISTEN. Retuned job: the radio tunes `hz` in FM, no subtone, waits `settle_ms`, then each `slot_ms` takes a clear
   channel (noise reading over the squelch line) with p = (persist + 1) / 256. On-channel job: nothing is retuned;
   the channel's receive runs as always (squelch, speaker, demodulator: `pk_on_channel`); each `slot_ms` the channel
   is busy while the squelch is open or the demodulator detects a data carrier (`packet_rx_dcd`, section 6), and a
   clear one is taken with the same p. Either gives up after 10 s (`PACKET_CSMA_GIVE_UP_MS`, busy).
2. KEYUP: keys at `hz` and its bandwidth, at `packet_job_power` (the job's level, else the radio's current one),
   with the channel's transmit subtone for an on-channel job, none otherwise. 25 ms.
3. SEND: `board.afsk->tx_start`; at most 6 s.
4. Back: transmitter off; a retuned job retunes the user's channel exactly as it was.

PTT, a channel change or any request other than beeps, DMR focus and settings aborts a job. During dual watch a
retuned job interrupts the watch (aprs.md 6). The radio's TX timeout applies as for PTT.

## 5. The KISS TNC

With KISS on and the APRS page's KISS mode set to Packet (`CONFIG_PACKET_TNC`, off by default in the setting), the
host port is a plain KISS TNC for any AX.25 traffic on the selected channel: Winlink through PAT, a BBS or node,
keyboard to keyboard, Linux `kissattach`, BPQ. The host runs the link layer (connected mode, windows, timers,
retries); the radio moves frames and makes no link decisions of its own. APRS mode stays the default.

APRS gives the TNC its setting, the receive setting, our callsign, the TX delay and the level (`packet_tnc_config`)
whenever they change. Turning the TNC on or off drops every frame not yet taken, from every source, and resets the
KISS parameters.

**The channel.** The selected channel as the radio is tuned to it: its receive and transmit frequencies, bandwidth
and transmit subtone, in FM. The radio task gives it every poll (`packet_radio_t`). The host's frames are blocked,
with the reason on the APRS page and in `aprs.pk_block`, when:

| Reason | When |
|---|---|
| `no call` | no callsign (aprs.md 3) |
| `not FM` | the channel isn't FM |
| `no frequency` | the channel is receive only |
| `not amateur` | its transmit frequency is outside 144-148, 222-225, 420-450 or 902-928 MHz, or outside the bands the board transmits in (`packet_amateur_hz`, `packet_band_tx`) |
| `no AFSK` | the board has no AFSK transmit path |
| `scanning` | a zone or VFO scan or dual watch runs |

**From the host.** KISS port 0 only; frames for other ports and the Return byte are ignored.

- DATA: any well formed AX.25 frame (I, S, U and UI; the PID follows the control field in I and UI frames only),
  2-10 addresses, at most 256 bytes of information. The source must be our callsign (any SSID): station
  identification. Anything else is dropped and counted in `host_dropped`. There is no burst limit; the duty cycle
  bounds the air time.
- TXDELAY, P, SLOTTIME, TXTAIL (KISS commands 1-4) are held in RAM for the session and never saved. At start-up and
  when the mode changes: TXDELAY the APRS TX delay setting, P 63, SLOTTIME 10 (100 ms), TXTAIL 0. Bounds: TXDELAY
  5-100, SLOTTIME 1-25, TXTAIL 0-10; a value outside is clamped. FULLDUPLEX is ignored (the radio is half duplex).
  SetHardware 'G' and 'N' work as in APRS mode (aprs.md 9).

**Transmit.** An on-channel job (section 4) with the TNC's source settings (section 2). A frame not on the air 10 s
after it was queued is dropped and counted in `rf_busy`: the host's retry timer sends it again. A job that fails or
is aborted drops its frames; they are not retried 15 s later.

**Receive.** While the receive setting is on, the TNC listens on the channel as it is tuned (`PACKET_RX_CHANNEL`),
also during an on-channel job's LISTEN. Every frame with a good FCS goes to the host as KISS DATA; frames as short as
two addresses, a control byte and the FCS (17 bytes) are taken, as S and U frames are. UI frames with no layer 3 also
reach APRS (Stations heard, messages to us).

**Hosts.** USB serial, UDP 3334 and TCP 8001, as in aprs.md 9. The host link's TNC mode still ends after 30 s idle,
but received frames reach the host in idle too, and the next FEND claims the port again, so a long quiet wait for a
connection loses nothing. FX.25 transmissions from other stations decode as the AX.25 frames they carry; the radio
sends plain AX.25 only.

## 6. Receive

`CONFIG_PACKET_RX`. Each source says where it listens and gives a sink for frames (`packet_rx_listen`): 0 for
nowhere, a frequency, or `PACKET_RX_CHANNEL` for the user's channel as it is tuned. The highest source that listens
picks the frequency (the TNC over APRS). The path runs while the radio receives FM there with no retuned job under
way. Where the audio comes from, the squelch hold, battery saving and the mute are in aprs.md 5.3. On the user's
channel the squelch hold applies only while DCD is set, so voice there closes in 50 ms as on any channel.

A decoded frame (`packet_rx_frame`) counts as good when the host gets every frame (the TNC on) and it is well
formed, or otherwise when it is a UI frame with no layer 3. A good frame goes to the host as KISS DATA and to every
source's sink; any other frame counts in `rx_bad`.

**Data carrier detect.** The HDLC decoder sets DCD once it sees two flags back to back, a transmission's preamble,
which noise almost never makes (under 2 % of random bits in `aprsTest`, so an ungated receiver isn't held off an
empty channel). Seven 1s in a row clear it: the end of a transmission, or an idle channel.

`packet_rx_listening()` says whether the path runs; `packet_rx_release()` stops it at once before the radio tunes
away (aprs.md 5.3).

## 7. Host output

The output for the host comes from one ring of frames: received frames as DATA, and APRS's SetHardware 'G' lines. The
ring holds each frame as it is, behind its 16-bit length; KISS escaping is done on the way out, so a frame takes its
own size, not up to twice that. It is on while the KISS setting is (`packet_host_set`). A frame that doesn't fit is
dropped whole and counted in `host_dropped`; the host retries. The host link sends it KISS encoded on the serial or
UDP port (`packet_host_output`); the network services on TCP take it a whole frame at a time
(`packet_host_frame_take`, `tcp-services.md`). A frame the host link has begun is finished on the serial port first.

## 8. Views and locking

`packet_view_t` holds the counters (`rf_sent`, `rf_failed`, `rf_busy`, `rf_fail`, `duty_holds`, `rx_frames`,
`rx_bad`, `host_in`, `host_out`, `host_dropped`) for every source together; the APRS view and the debug link's
`aprs.*` keys show them. The calls from other tasks take the lock set with `packet_set_lock` (the scheduler held,
short copies). A source may call the layer holding its own lock. The layer never calls a source holding the layer's
lock; the receive sinks run outside it.

## 9. Tests

Host: `aprsTest` checks the codecs (AX.25 decode and encode for every frame type, HDLC, DCD, AFSK, KISS).
`aprsRadioTest` runs the layer, APRS and the TNC with the radio core on a fake board: APRS beacons, retries and CSMA
on the APRS frequency, and for the TNC an I frame from the host keyed on the channel's frequency with no retune, S
and U frames both ways, the UI-only rule still enforced in APRS mode, TXDELAY setting the preamble, P and SLOTTIME
deferring on a clear channel, a busy frame dropped at 10 s, the duty cycle holding a job, the not-amateur and not-FM
blocks, PTT dropping the taken frames, a received I frame reaching the host, and APRS's beacons and digipeater held.
HIL: `tests/hil/features.toml` entry `PACKET_TNC`.

## 10. Open decisions

Pending the maintainers on #1199:

- Where the KISS mode setting is stored: `aprs_flags2` 0x80 is the last free APRS bit, and the APRS work in #498
  uses it. Whether the TNC gets its own Tools entry instead of the APRS page's KISS mode row.
- Channels with a transmit offset or subtone: allowed as programmed (now), or simplex with no tone only.
- The duty cycle figure (30 s in 60 s) and whether it should be a setting.
- Scan and dual watch: blocked (now), or packet on the selected channel with the second receiver paused.
- The source rule: kept (now). It rules out host-side digipeating.
- Listening on the APRS frequency from a voice channel by time share (#255) changes the same receive decision; the
  TNC turns that time share off while it is on.
