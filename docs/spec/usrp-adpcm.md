<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# USRP ADPCM voice: design

Status: the radio side of section 5 is built: ADPCM on radios whose IP link is their UART, PCM over USB networking. The
rest is design. Issue: #1023.

USRP voice is 16-bit PCM at 8 kHz today, about 19.5 KB/s with headers. That is more than a 115200 baud PPP link
carries, so USRP is off on radios whose host link is a UART (#912). 4-bit ADPCM is a quarter of the samples' bytes,
about 7.4 KB/s with headers, and fits one direction at a time. This page adds ADPCM to the USRP service
([usb-audio.md](usb-audio.md) 9.1) and makes that service the way a subscriber program hears and makes DMR calls.

## 1. Design goals

| # | Goal |
|---|---|
| 1 | With ADPCM built in and turned on, USRP sends ADPCM by default (USRP voice type 5, `USRP_TYPE_VOICE_ADPCM`) |
| 2 | A subscriber receives decoded DMR (AMBE) voice as ADPCM |
| 3 | A subscriber transmits DMR from an ADPCM stream |
| 4 | Standard signals for 2 and 3: PTT (the host keys the radio) and COR / COS (the radio says a call is being received), as USRP's keyup flag carries them today |
| 5 | Compatible with ASL3 / Asterisk, so a RadioFoundry radio interoperates as an AllStarLink node's radio |
| 6 | Subscriber programs such as takRF receive and send DMR through it |
| 7 | Constraints on DMR are acceptable: one frequency and timeslot at a time, no dual watch, the channel's talk target |
| 8 | Within 7, other voice modes work where they can: P25, NXDN, and FM if possible |
| 9 | Where a choice has to be made, DMR wins (the majority case). DMR is tested first; other modes may follow later |

## 2. What exists

The USRP service already does goals 2 to 4 with PCM ([usb-audio.md](usb-audio.md) 9.1):

| Item | Today |
|---|---|
| Receive | decoded DMR voice (what the speaker gets) or FM audio, 20 ms VOICE frames with keyup 1 while a call is received, a keyup 0 frame at the end |
| Transmit | host keyup 1 keys the radio; DMR: host samples replace the microphone's on the way to the encoder, to the channel's talk target |
| Watchdogs | 300 ms without keyup unkeys; 180 s limit with lockout; 1 s without host audio |
| Formats | VOICE (16-bit PCM); `usrp_ulaw_encode` exists for type 6, not yet selectable |
| Peer | one: the source of the last valid frame, else the host on the link |
| Switch | `CONFIG_NET_USRP` (needs `CONFIG_DMR_IP_GATEWAY`); was not written where the host link is a UART (#912), now written there with ADPCM (5). Off by default on the HR_C7000 platform for RAM (`platform/hrc7000/config.mk`); `CONFIG_NET_USRP=y` turns it on |

## 3. Design decisions to make

| Topic | Question | Leaning |
|---|---|---|
| ADPCM variant | Which ADPCM USRP type 5 means: IMA / DVI (4 bits a sample, step table and index), Dialogic VOX, G.726 32 kbit/s. Block layout: predictor and step index in each frame, or carried from frame to frame | **Decided:** the most mainstream variant that still fits a 115200 baud serial host link one direction at a time. ASL3 interop comes first: if ASL3's USRP channel driver accepts an ADPCM variant, that one; otherwise IMA / DVI, the most widely used. Other clients adopt it. Settled from public documentation, packet captures against ASL3 and Analog_Bridge, and the behavioral spec [usrp-asl3.md](usrp-asl3.md) |
| Frame size | 160 samples (20 ms) = 80 bytes of ADPCM, plus the 32-byte header | 20 ms frames, as PCM: DMR voice is 20 ms blocks (three per 60 ms burst) |
| Format choice | Per radio default, per peer, or negotiated by what the peer sends | **Decided:** by the radio's host link, no setting or switch: ADPCM where the IP link is the UART (115200 baud PPP), 16-bit PCM over USB networking (12 Mbit/s: PCM is about 2 % of it). A client answers in the form the radio sends (section 5) |
| Subscribers | One peer today. takRF and an AllStar node at once? | **Decided:** one subscriber at a time to start, an AllStar node or takRF, as the USRP service's single peer works now. More than one later if a need comes up |
| Metadata | Source ID, talkgroup, talker alias to the subscriber | USRP TEXT (type 2) or TLV (type 4) frames at call start, as Analog_Bridge uses them; check what ASL3 ignores safely |
| Talk target | Transmit to the channel's talk target, or let the subscriber set it | Channel's talk target first; the USRP header's talkgroup field later if peers fill it |
| Modes (goal 8) | P25 and NXDN have the same decoded-voice path as DMR; FM has the I2S tap and the transmit inject | The service is mode-blind past the audio router: whatever the radio plays, it sends. Transmit per mode as the router allows |
| UART links | ADPCM fits one direction at a time on 115200 baud PPP | Half duplex: the radio never sends while the subscriber keys, and the reverse |
| Cost | Encoder and decoder tables and state | **Decided:** built only on radios whose host port is a UART (`USRP_ADPCM` in `core/config.h`, from `CONFIG_NET_USRP` and the platform's `HAL_HOST_PORT_UART`); radios with a USB host port are unchanged, PPP on USB CDC included |

## 4. Research: ADPCM in the AllStarLink world (2026-12-02)

From public documentation and forum pages.

| Source | What it says |
|---|---|
| ASL3 USRP channel driver (`chan_usrp`) | No public page documents any voice format but PCM, and no format setting. Configured only by `rxchannel = usrp/<ip>:<rx port>:<tx port>`. Forum threads cover setup and a receive-queue warning (threshold 320), nothing on ADPCM or mu-law |
| Analog_Bridge.ini (DVSwitch) | "This interface uses PCM to transfer audio information." Its `[USRP]` section (the ASL side) has gain and AGC keys only, no codec key |
| DVSwitch `dvswitch.sh` (as quoted in search results) | "Set the USRP audio codec to {SLIN\|ULAW\|ADPCM}": the leg from Analog_Bridge to DVSwitch Mobile and other USRP clients, not to ASL |
| ASL VOTER protocol 1.0 | ASL's own ADPCM is **IMA ADPCM, Intel/DVI block format**: 320 samples (40 ms) in 163 octets, payload type 3, chosen by the host; mu-law 160 samples (20 ms) otherwise |
| ASL3 IAX2 (node to node, DVSwitch Mobile) | `adpcm`, `ulaw`, `slin` are IAX2 codecs; with ADPCM or SLIN a DVSwitch Mobile connection completes, with ulaw "server selected" ASL3 logs a backlog warning (app_rpt issue #420) |

Bench test, 2026-12-02: an ASL3 node (asl3 3.17, asl3-asterisk 22.8.2+asl3-3.8.3) with a test node,
`rxchannel = USRP/127.0.0.1:34101:32101`, `duplex = 2` (it repeats what it hears back out the same channel), not
linked. One second of a 1 kHz tone in each format, keyup 1, then keyup 0:

| Sent | Node keyed | Sent back | 1 kHz in the audio back |
|---|---|---|---|
| PCM, type 0 | yes | type 0, 320-byte PCM | the tone |
| mu-law, type 6 | yes | type 0 PCM | none (near silence) |
| IMA ADPCM, type 5: 80 bytes with state carried, 80 bytes reset each frame, nibbles high first, 84-byte DVI block | yes | type 0 PCM | none (silence) |

ASL3's USRP driver plays only 320-byte payloads, as type 0 PCM, and sends only type 0; it keys on those payloads, not
on the keyup flag, which it never reads ([usrp-asl3.md](usrp-asl3.md)). It has no
setting beyond the `rxchannel` line: no `usrp.conf`, nothing in `modules.conf`, `codecs.conf` or the package's
documentation. A peer that sends ADPCM or mu-law to ASL3 keys it with dead air.

Conclusions:

- ASL3's USRP driver takes and sends 16-bit PCM only (the bench test above).
- Where ADPCM is used around ASL (VOTER, DVSwitch clients, IAX2), it is IMA / DVI. By the rule in 3, the radio uses
  **IMA / DVI ADPCM**.
- ASL3 interop then needs no change on the node: the radio's PPP host (needed anyway on a serial host link) runs a
  small bridge that turns the radio's ADPCM frames into PCM USRP frames for ASL3 and back. The serial link is the
  bottleneck; the LAN between the host and the node carries PCM easily. A radio with USB networking sends PCM
  (section 3) and links to ASL3 directly.
- Still to capture: the DMR bridge's USRP traffic (Analog_Bridge to ASL3), for the header fields and the metadata
  frames at a call's start.

| Choice | Leaning |
|---|---|
| Variant | IMA / DVI ADPCM, 4 bits a sample |
| Frame | 160 samples (20 ms), as USRP PCM and DMR's voice blocks; the step index and predictor in each frame so a lost frame doesn't spoil the next |
| Format to the peer | (superseded by section 3: ADPCM always where built in) |

## 5. The ADPCM frame

The form follows the radio's host link (section 3); there is no setting or switch:

| Radio | Sends | Takes |
|---|---|---|
| UART host port: the IP link is PPP on the UART at 115200 baud ([feature-matrix.md](../feature-matrix.md), `USB_NETWORK` off) | IMA / DVI ADPCM, type 5, this section | ADPCM, PCM (a mu-law frame is refused and never keys the radio) |
| USB host port (CDC-NCM, or PPP on CDC; 12 Mbit/s) | 16-bit PCM, type 0, as before this page | PCM, mu-law |

A client answers in the form the radio sends: the type of the radio's frames says which. PCM does not fit the UART
link (the budget below), so ADPCM is what makes USRP possible there.

| Item | Value |
|---|---|
| USRP type | 5 (`USRP_TYPE_VOICE_ADPCM`) |
| Datagram | 116 bytes: the 32-byte USRP header ([usb-audio.md](usb-audio.md) 4.2), then 84 bytes of payload |
| Audio | 160 samples, 20 ms at 8 kHz, as a PCM frame |
| Codec | IMA / DVI ADPCM, 4 bits a sample: the IMA step table (89 entries) and index table |
| Header only | a 32-byte type 5 datagram carries keyup and no audio, as type 0 |

Payload, offsets from the start of the datagram:

| Offset | Size | Field |
|---|---|---|
| 32 | 2 | predictor before the first sample, signed 16-bit, little endian |
| 34 | 1 | step index before the first sample, 0..88 (a decoder clamps a larger value) |
| 35 | 1 | reserved, 0 |
| 36 | 80 | 160 4-bit codes, two a byte; the earlier sample in the low nibble |

Rules:

- The predictor and index are the coder state before the frame's first sample, so a frame decodes on its own. A lost
  frame costs its own 20 ms only. This differs from a WAV IMA block, whose header is the first sample itself.
- The sender carries its coder state from frame to frame within a transmission and starts from rest (predictor 0,
  index 0) at the start of each one. A frame of silence is coded from rest, so it decodes to exact zeros.
- Each code is the standard IMA quantization: sign bit 8, then 4, 2 and 1 against the step, step / 2 and step / 4.
  The decoder adds step / 8 plus the set parts, clamps to 16 bits, and moves the index by -1, -1, -1, -1, 2, 4, 6, 8
  for codes 0..7 (sign bit ignored), clamped to 0..88.
- Header fields, keyup, sequence and the watchdogs are as for PCM ([usb-audio.md](usb-audio.md) 9.1).

Test vector (`tests/host/usrpTest.c`, checked against an independent IMA encoder): a 1 kHz sine, amplitude 8000, phase
0.3 rad (`round(8000 sin(2 pi 1000 n / 8000 + 0.3))`: 2364, 7076, 7643, 3732, ...), coded from rest.

| Frame | State bytes (32..35) | First codes (36..) | State after |
|---|---|---|---|
| 1, samples 0..159 | `00 00 00 00` | `77 77 ff cf 77 a0 ab 28` | predictor -3615, index 66 |
| 2, samples 160..319 | `e1 f1 42 00` | `35 b0 ad 28 25 a0 bc 38` | predictor -3996, index 68 |

Link budget on a 115200 baud host link (about 11.5 KB/s each way), with about 36 bytes of IP, UDP and PPP per frame:

| Form | Datagram | Rate | Share of one direction |
|---|---|---|---|
| PCM | 352 B | about 19.4 KB/s | 168 % |
| ADPCM | 116 B | about 7.6 KB/s | 66 % |

A frame takes about 13 ms to clock out, and DMR audio arrives three 20 ms blocks at a time. While the radio sends
voice, the host link polls every 5 ms, and a poll sends for at most 40 ms. What a poll can't send waits in the receive
ring (128 ms) for the next one; audio is lost only where the ring overflows (`mux.rx_overflow`).

## 6. Plan

1. **Done:** codec and framing in `core/usbaudio/usrp.c` with host tests (`tests/host/usrpTest.c`): encode against an
   independent encoder's vectors, round trip, frame build and parse, both builds.
2. **Done:** format (goal 1) and the switch, the build clean with it off; USRP back on for UART-linked radios with
   ADPCM. Measure the link on the radio.
3. takRF: the same frame (section 5), then a test between the radio and takRF, DMR both ways.
4. HIL test against a reference subscriber.
5. ASL3: capture Analog_Bridge to ASL3 traffic, then decide between a host bridge (`tools/`) and other options.
6. Metadata frames.
7. P25, NXDN, FM: test each where the radio has the mode.

## 7. Tests

- Host: ADPCM encode / decode vectors, frame build and parse, format choice, keyup and watchdogs with ADPCM frames.
- HIL: a DMR call received reaches a reference subscriber as ADPCM with keyup; an ADPCM stream with keyup transmits
  a DMR call (SDR bench, `--allow-rf`).
- Interop: ASL3 node with the USRP channel driver, both directions.

## 8. While a host transmits

A host keys the radio with a USRP frame (keyup 1) and streams 20 ms frames until it unkeys. On a radio whose stock
AMBE codec takes 9-14 ms of each 20 ms frame (an HR_C7000 radio at 168 MHz, [feature-matrix.md](../feature-matrix.md)), everything else the radio did at the
same time added up: in 175 s of ADPCM speech the idle task went 2.9 s without a turn (the hang check is at 3 s), and
the serial link dropped frames.

ADPCM itself was not the cause. Decoding a 116-byte frame every 20 ms measured about 0.25 % of the CPU (about 50
instructions a sample, no stack spills). The load came from everything around it: the stock codec, the serial
receive interrupts and the host link passes they woke (36 % of the CPU before the HR_C7000 UART batching, 8 % after),
and the radio's background services, all at once. USRP showed the problem first because it is the longest-running
serial stream during a transmission; any steady serial host traffic during a DMR transmission (a CPS or debug link
session, a busy web page over PPP) could trigger the same reset.

On a radio whose host port is a UART (`USRP_ADPCM`), the radio now treats a host transmission as the only job it has
(`core/radio/host_tx.h`, `radio_host_tx()`: the USRP session's host audio is on), and goes back to normal at the unkey.
Over USB nothing below is held: the CPU has room, the link carries PCM easily, and the radio's keys and network
services (takRF, the web page) keep working through a host transmission.

| Held | Why it has no use during a host transmission |
|---|---|
| Keypad, PTT and knob (`input_task.c`) | The host keyed the radio and unkeys it. A local PTT cannot key a radio already keyed, and the radio is not at hand of an operator: it is a node for takRF or an AllStarLink bridge. The knob's steps are dropped, not saved for the unkey. The power key or switch is not held: every radio reads it outside the keypad scan (`hal_power_t.switch_off`, polled every 100 ms by `app.c`), and switching off ends the host transmission first |
| APRS (`aprs_poll`) | Neither an FM APRS receive (the receiver is off) nor a beacon (the transmitter is the host's) can run |
| DMR data (`radio_sm_tick`) | It can't send while the host has the transmitter; its requests wait for the unkey. It still runs for a power off (the ARS deregistration) |
| Satellite passes | Nothing to tune while the host transmits |
| Network services other than USRP (HTTP, web control, SNMP, TFTP, mDNS, rigctl, KISS, APRS-IS, the debug link, TCP) | Every request comes from the host, which is busy streaming. An answer shares the host line with the stream: on a cable whose receive line is also the PTT, a reply waits for the line to go quiet, which it never does mid-stream, and the receive ring overflowed meanwhile (57 frames lost to one status request). The gateway takes only UDP to the USRP port (`ipGatewayQuiet`); the rest is dropped with nothing sent back and counted (`net_svc.quiet_drops`). A host should not ask the radio anything while it transmits |
| Display | One frame a second: the transmit timer is all that changes, and a redraw costs the codec 30 ms |

What keeps running: the USRP stream and its watchdogs (keyup time-out, 180 s limit, link down), PPP, the DMR call
stack and the burst timing, trunking (a host key on a trunked channel waits for its grant), an emergency in progress,
the radio's transmit housekeeping (battery, TOT, beeps), the power key or switch, the watchdog and the crash log.

The holds follow the radio, not only the host: when the radio is keyed by the host but has not transmitted for 5 s
(its TOT ended it, the channel is receive only, a local PTT already had the transmitter), the session unkeys
(`usrp.tx_lost`) and the peer is locked out until its keyup 0, as at the 180 s limit. The keypad is not scanned while
the host transmits, except that a key held when the host keyed is scanned until it is released: the hold neither
releases it nor keeps it held, so a local PTT's release ends its transmission and the session unkeys 5 s later. An APRS
"after PTT" beacon does not follow a host transmission (only the user's PTT).

**The level in is the level out.** A DMR frame from the host goes to the encoder exactly as sent
(`ambeVoiceHostAudio`): the mic gain is not applied (before, it raised host audio by the mic step plus the board's
`mic_pcm_db`, +12 dB on some radios, into the limiter), and the encoder options (noise reduction, tone frames, AGC) are
off (1.8 ms a frame saved). Mic gain, Mic AGC and noise reduction stay set and apply to the next microphone
transmission. A host that wants level control applies it before it sends (takRF does its own AGC); peaks near
-6 dBFS are a good level.

Checked on the radio: on an HR_C7000 radio over PPP (ADPCM) and on a USB-network radio (PCM), on the bench and with
takRF, both through a hotspot's parrot. FM both ways on HR_C7000 radios ([usb-audio.md](usb-audio.md) 9.1) with the
SDR bench: the host's 1 kHz tone on air at the board's nominal deviation, and the radio's FM receive audio at the host.

The host sends the radio's form: ADPCM over a UART link. 16-bit PCM (type 0) takes 33 ms of each 20 ms on the line
at 115200 baud, so it never keeps up there.

Measured on an HR_C7000 radio through a hotspot's parrot, 175 s of ADPCM speech (the idle task's longest gap; the hang check is at 3.0 s):

| Build | Longest gap | Idle CPU | Frames lost |
|---|---|---|---|
| Before (codec options and mic gain on host audio, no holds) | 2.92 s | about 0 % | 31 |
| Idle passes cut (HR_C7000 fixes on main) | 0.62-0.64 s | 3.5-3.9 % | 0 |
| With the holds above | 0.32 s | 11 % | 0 |
