<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# USRP ADPCM voice: design

Status: design. Nothing on this page is built yet. Issue: #1023.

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
| Switch | `CONFIG_NET_USRP` (needs `CONFIG_DMR_IP_GATEWAY`); off where the host link is a UART (#912) |

## 3. Design decisions to make

| Topic | Question | Leaning |
|---|---|---|
| ADPCM variant | Which ADPCM USRP type 5 means: IMA / DVI (4 bits a sample, step table and index), Dialogic VOX, G.726 32 kbit/s. Block layout: predictor and step index in each frame, or carried from frame to frame | **Decided:** the most mainstream variant that still fits a 115200 baud serial host link one direction at a time. ASL3 interop comes first: if ASL3's USRP channel driver accepts an ADPCM variant, that one; otherwise IMA / DVI, the most widely used. Other clients adopt it. Settled from public documentation and packet captures against ASL3 and Analog_Bridge; no GPL source is read ([CLEANROOM.md](../CLEANROOM.md)) |
| Frame size | 160 samples (20 ms) = 80 bytes of ADPCM, plus the 32-byte header | 20 ms frames, as PCM: DMR voice is 20 ms blocks (three per 60 ms burst) |
| Format choice | Per radio default, per peer, or negotiated by what the peer sends | Answer in the format the peer last sent; ADPCM before the first frame where built in (goal 1); a setting to force PCM |
| Subscribers | One peer today. takRF and an AllStar node at once? | **Decided:** one subscriber at a time to start, an AllStar node or takRF, as the USRP service's single peer works now. More than one later if a need comes up |
| Metadata | Source ID, talkgroup, talker alias to the subscriber | USRP TEXT (type 2) or TLV (type 4) frames at call start, as Analog_Bridge uses them; check what ASL3 ignores safely |
| Talk target | Transmit to the channel's talk target, or let the subscriber set it | Channel's talk target first; the USRP header's talkgroup field later if peers fill it |
| Modes (goal 8) | P25 and NXDN have the same decoded-voice path as DMR; FM has the I2S tap and the transmit inject | The service is mode-blind past the audio router: whatever the radio plays, it sends. Transmit per mode as the router allows |
| UART links | ADPCM fits one direction at a time on 115200 baud PPP | Half duplex: the radio never sends while the subscriber keys, and the reverse |
| Cost | Encoder and decoder tables and state | Behind a switch (`CONFIG_USRP_ADPCM`, needs `CONFIG_NET_USRP`); measure flash and RAM per radio |

## 4. Research: ADPCM in the AllStarLink world (2026-12-02)

From public documentation and forum pages only; no GPL source read.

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

ASL3's USRP driver keys on any frame's keyup flag but plays only type 0 audio, and sends only type 0. It has no
setting beyond the `rxchannel` line: no `usrp.conf`, nothing in `modules.conf`, `codecs.conf` or the package's
documentation. A peer that sends ADPCM or mu-law to ASL3 keys it with dead air.

Conclusions:

- ASL3's USRP driver takes and sends 16-bit PCM only (the bench test above).
- Where ADPCM is used around ASL (VOTER, DVSwitch clients, IAX2), it is IMA / DVI. By the rule in 3, the radio uses
  **IMA / DVI ADPCM**.
- ASL3 interop then needs no change on the node: the radio's PPP host (needed anyway on a serial host link) runs a
  small bridge that turns the radio's ADPCM frames into PCM USRP frames for ASL3 and back. The serial link is the
  bottleneck; the LAN between the host and the node carries PCM easily. A radio on a fast link (USB network) can
  send PCM to ASL3 directly, as today.
- Still to capture: the DMR bridge's USRP traffic (Analog_Bridge to ASL3), for the header fields and the metadata
  frames at a call's start.

| Choice | Leaning |
|---|---|
| Variant | IMA / DVI ADPCM, 4 bits a sample |
| Frame | 160 samples (20 ms), as USRP PCM and DMR's voice blocks; the step index and predictor in each frame so a lost frame doesn't spoil the next |
| Format to the peer | PCM to a peer that sends PCM (ASL3 direct); ADPCM to a peer that sends ADPCM (the host bridge, takRF); ADPCM before the first frame when the link is slow |

## 5. Plan

1. Capture Analog_Bridge to ASL3 traffic: header fields, metadata frames.
2. The host bridge: ADPCM from the radio to PCM USRP for ASL3, and back (`tools/`).
3. Codec and framing in `core/usbaudio/usrp.c` with host tests (`tests/host/usrpTest.c`): encode and decode against
   reference vectors, round trip within a stated error, frame parsing.
4. Format selection (goal 1) and the switch; the build clean with it off.
5. DMR receive and transmit as ADPCM on the radio: HIL test against a reference subscriber, then ASL3 on the bench.
6. Metadata frames, then takRF.
7. Turn USRP back on for UART-linked radios with ADPCM; measure the link.
8. P25, NXDN, FM: test each where the radio has the mode.

## 6. Tests

- Host: ADPCM encode / decode vectors, frame build and parse, format choice, keyup and watchdogs with ADPCM frames.
- HIL: a DMR call received reaches a reference subscriber as ADPCM with keyup; an ADPCM stream with keyup transmits
  a DMR call (SDR bench, `--allow-rf`).
- Interop: ASL3 node with the USRP channel driver, both directions.
