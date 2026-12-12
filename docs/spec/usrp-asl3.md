<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# ASL3 USRP channel driver: observed behavior

Behavioral spec of AllStarLink 3's USRP channel driver for the USRP ADPCM work (#1023, docs/spec/usrp-adpcm.md),
written by a separate spec writer under docs/CLEANROOM.md. Prose and tables only. It was used only to settle the UDP
port, the frame layout and whether the driver accepts ADPCM (it does not). No code was taken from it or from the
sources it lists.

Each statement is tagged: **[S]** from source, **[D]** from docs, **[I]** from issues and discussions, **[N]**
inferred.

## 1. Sources

| Source | Version / location |
|---|---|
| app_rpt repository | https://github.com/AllStarLink/app_rpt, `main` at `a89c70f68f69da60db38473cc8d571b05fc9c081` (2026-12-01, describes as 3.10.8-24) |
| Files read at that commit | `channels/chan_usrp.c` (the whole driver; there is no separate header since 2025), the USRP text branch of `apps/app_rpt.c`, the "send all" text command in `apps/app_rpt/rpt_cli.c`, `configs/rpt/rpt.conf`, `configs/rpt/modules.conf`, `apps/app_rpt/app_rpt.h` (hang time default) |
| Same driver at tag 3.8.3 | `a780af0` (2026-03-26): the app_rpt version in the bench's package `22.8.2+asl3-3.8.3` |
| ASL2 driver, for comparison | https://github.com/AllStarLink/ASL-Asterisk at `d6a4b48d58288978bf2e5bf22e7e9cfcdea8b2f3`, `asterisk/channels/chan_usrp.c` and `.h` |
| asl3-asterisk packaging | https://github.com/AllStarLink/asl3-asterisk at `8b70289f3d166cbb2100d56598b97f00f5af00db`, list of `debian/patches` (no codec patch) |
| ASL3 manual | https://github.com/AllStarLink/ASL3-Manual `docs/config/rpt_conf.md` (rxchannel table) |
| Issues | app_rpt #437, #442 (queue warning), #1223 (queue threshold), #1031 / PR #1033 (text gated by length), #1356 / PR #1358 (binary text), PR #1359 (locking), #420 (DVSwitch Mobile ulaw backlog), #878 and Voter #34 (VOTER ADPCM broken, removed in PR #1315); ASL-Asterisk #92 and PR #11 (DTMF decode) |

Driver history relevant here:

| Release | Change |
|---|---|
| ASL2 | Same wire behavior as ASL3: PCM only, text accepted only in a 320-byte payload **[S]** |
| 3.0.x (2024) | Queue overflow logged as WARNING with the wrong number (320 instead of 25): the forum "threshold of 320" message **[S, I #442]** |
| 3.3.0 | Queue overflow message demoted to debug **[S]** |
| 3.8.3 (bench) | Wire behavior as section 3 and 4; text only in a 320-byte payload **[S]** |
| 3.9.0 | Text frames of any length accepted (PR #1033) **[S]** |
| after 3.10.8 (unreleased `main`) | Non-UTF-8 text dropped (PR #1358); channel table locking (PR #1359) **[S]** |

## 2. Configuration

| Item | Behavior |
|---|---|
| Where | Only the channel string, as `rxchannel = USRP/<peer ip>:<peer port>[:<local port>]` in `rpt.conf` **[S, D]** |
| Peer ip | IP address or host name the driver sends to; default 127.0.0.1 if empty **[S]** |
| Peer port | UDP port the driver sends to; default 1234 if empty **[S]** |
| Local port | UDP port the driver listens on; defaults to the peer port **[S]** |
| Bind address | 127.0.0.1 if the peer address starts with "127.", otherwise all interfaces **[S]** |
| Sample in docs | `USRP/127.0.0.1:34001:32001`: the node sends to 34001 and listens on 32001 **[D, S]** |
| Format or codec option | **None.** No config file, no rpt.conf key, no channel string option selects a format **[S]** |
| Module load | The shipped `modules.conf` has `noload` for the USRP module; a node using it must load it **[S]** |
| Channels | At most 16 USRP channels per Asterisk instance **[S]** |
| DTMF | app_rpt turns in-band DTMF detection on for the receive channel through the standard tone-verify channel option; the driver then runs Asterisk's DTMF detector over received audio **[S]** |
| CLI | `usrp show` lists each channel: transmit keyed, the receive key countdown, packets read and written **[S]** |

Note for docs/spec/usrp-adpcm.md section 4, which wrote the string as `<ip>:<rx port>:<tx port>`: the first port is
where the node **sends** (the peer's port), the second where it **listens** **[S]**.

## 3. Receive (peer to ASL)

### 3.1 Datagram acceptance

The socket reads into a 512-byte buffer **[S]**. A longer datagram is truncated by the kernel and so has the wrong
payload length **[N]**. The source address is not checked: any sender on the bound address and port is accepted, and
replies still go to the configured peer **[S]**.

| Check, in order | Result |
|---|---|
| Shorter than 32 bytes | dropped, NOTICE logged **[S]** |
| First four bytes not "USRP" | dropped, NOTICE logged **[S]** |
| Sequence (bytes 4..7, big endian) | compared with the previous one + 1; a gap logs a data-loss NOTICE unless either value is 0. Never used to reorder, drop or detect duplicates **[S]** |
| Type (bytes 20..23) equals 2 **read in host byte order** | TEXT, section 3.4 **[S]** |
| Otherwise, payload exactly 320 bytes | queued as one 20 ms frame of 16-bit PCM, **whatever the type** **[S]** |
| Otherwise | dropped silently: no log, no key, no effect **[S]** |

Header fields never read on receive: memory, **keyup**, talkgroup, mpxid, reserved **[S]**.

Byte order:

| Field | Order |
|---|---|
| Sequence | big endian (converted) **[S]** |
| Type | not converted: compared as the host's native 32-bit word, so on the usual little-endian host a TEXT frame must carry type 2 as little endian (bytes `02 00 00 00`) **[S, N]** |
| PCM samples | passed to Asterisk unconverted as native signed linear, so little endian on the usual hosts **[S, N]** |

DVSwitch Analog_Bridge's metadata text frames are recognized on current nodes (#1356 shows them arriving), so
Analog_Bridge evidently writes the type field little endian **[I, N]**. A peer that writes type 2 big endian gets its
text frames treated as voice if the payload is 320 bytes (noise), and dropped otherwise **[N]**.

### 3.2 Frame types

| Type | Name | Handling |
|---|---|---|
| 0 | VOICE | played if the payload is 320 bytes, else dropped **[S]** |
| 1 | DTMF | no special handling: played as PCM if 320 bytes, else dropped. DTMF reaches app_rpt only by in-band detection on the audio **[S]** |
| 2 | TEXT | section 3.4 **[S]** |
| 3, 4 (PING, TLV), 5 (ADPCM), 6 (mu-law), any other | unknown to the driver: played **as PCM** if the payload happens to be 320 bytes, else dropped silently **[S]** |

A header-only frame (32 bytes, any type, any keyup) has payload length 0: dropped silently, with no effect on keying
**[S]**.

### 3.3 Keying (COS), queue and pacing

Receive keying is derived from the presence of voice frames, not from the keyup flag **[S]**.

| Item | Behavior |
|---|---|
| Queue | every accepted voice frame is appended to an unbounded queue **[S]** |
| Clock | the queue is drained only when app_rpt writes a frame to the channel, one received frame per write **[S]**. app_rpt writes the node's transmit audio (muted when not transmitting) about every 20 ms continuously, so the playout clock is the node's own 20 ms clock **[S, N]** |
| Key | when a frame is taken from the queue and the channel was not keyed, the driver signals Asterisk's radio-key indication to app_rpt (receiver active) **[S]** |
| Hold | each frame taken from the queue rearms a countdown of 4; every write decrements it **[S]** |
| Unkey | radio-unkey is signaled on the third write after the last frame taken, about 60 ms after the last frame plays, if no further frame arrives **[S, N]** |
| Overload | if more than 25 frames (500 ms) are queued at a write, the whole queue is discarded, no audio is played on that write, and if keyed the channel unkeys on that same write **[S]** |
| Overload log | debug level since 3.3.0; WARNING with a wrong number (320) before **[S, I #437, #442]** |
| Jitter buffer | none beyond the queue. No reordering, no loss concealment, no fill: an empty queue plays nothing **[S]** |
| Drift | a peer whose clock runs faster than the node's grows the queue (latency) until it passes 25 frames and is flushed, with an unkey blip; bursty senders hit this often (#1223, Zello bridge) **[I, N]** |

Consequences **[N]**:

- A peer cannot key the node with header-only keyup frames, and cannot unkey it with a keyup 0 frame. Keyup 0 at the
  end is harmless but ignored; unkey follows about 60 ms after the voice stops.
- Sending 320-byte silence frames keeps the node keyed.
- Any 320-byte payload keys the node and is played as PCM, whatever its type.

### 3.4 TEXT frames

| Item | 3.8.3 (bench) | 3.9.0 and later |
|---|---|---|
| Accepted when | type 2 (host order) **and** payload exactly 320 bytes **[S]** | type 2 (host order), payload 1 byte or more **[S]** |
| Text | bytes up to the first NUL **[S]** | bytes up to the first NUL, at most the payload **[S]** |
| Non-UTF-8 | passed on **[S]** | passed on in releases up to 3.10.8; dropped (debug log) on `main` after PR #1358 **[S]** |

app_rpt then broadcasts the text to all linked nodes as a node-to-node text message of the form "M <node name> 0
<text>" (the node name upper-cased) **[S]**. It does not parse it; it does not affect keying, talkgroup or caller
display in app_rpt **[S, N]**. Analog_Bridge's `exportMetadata` sends DMR metadata this way, partly binary (#1356)
**[I]**.

No TLV, talkgroup, memory or mpxid metadata is read anywhere in the driver **[S]**.

## 4. Send (ASL to peer)

| Item | Behavior |
|---|---|
| Voice | one datagram per Asterisk voice frame written while app_rpt has the channel's transmitter keyed: 32-byte header + the frame's samples (normally 320 bytes, 160 samples, 20 ms) **[S]** |
| Sample format | Asterisk signed linear 16-bit, 8 kHz, native byte order (little endian on usual hosts) **[S, N]** |
| Frame length | the Asterisk frame's length, up to 320 bytes; a longer frame is refused with a WARNING. app_rpt delivers 20 ms frames, so 352-byte datagrams in practice **[S, N]** |
| Header on voice | "USRP"; sequence big endian; memory 0; keyup 1 (big endian); talkgroup 0; **type 0**; mpxid 0; reserved 0 **[S]** |
| Sequence | per channel, starts at 0 when the channel is created, +1 for every datagram sent (voice and end frames), never reset **[S]** |
| Pacing | one datagram per app_rpt write, about every 20 ms on the node's clock; no batching **[S, N]** |
| Not keyed | nothing is sent. No silence frames, no keepalive, no ping **[S]** |
| End of transmission | on the next radio-key or radio-unkey indication after at least one voice frame was sent, one 32-byte header-only datagram: "USRP", sequence, all other fields 0 (keyup 0, type 0) **[S]** |
| TEXT | never sent: text Asterisk hands the channel is only logged at debug **[S]** |
| DTMF | never sent: digit begin and end from Asterisk are ignored (the end is printed on the console) **[S]** |
| Send errors | the first one per channel logs a WARNING, later ones are silent **[S]** |

## 5. Asterisk formats

| Item | Behavior |
|---|---|
| Native format | signed linear 8 kHz ("slin") only; raw and translated read and write formats all set to slin **[S]** |
| Channel requests | a request whose format set doesn't include slin is refused **[S]** |
| Writes in another format | refused with a WARNING; in practice Asterisk's core translates to slin before the write **[S, N]** |
| Translators | none involved: received audio enters Asterisk as slin, transmit audio leaves as slin. codec_ulaw and codec_adpcm are never in this path **[S, N]** |
| Could the channel carry ADPCM? | Only by declaring an Asterisk ADPCM format, and Asterisk's "adpcm" format is Dialogic/OKI ADPCM, not IMA/DVI **[I #878]**. ASL3 ships stock Asterisk codecs (no codec patch in asl3-asterisk) **[S, N]**. So an IMA/DVI payload passed to Asterisk as "adpcm" decodes wrong; the driver must decode IMA itself to slin **[N]** |

The ASL project hit exactly this with the VOTER/RTCM: VOTER payload 3 is IMA/DVI ADPCM (40 ms, 163 bytes with a
3-byte predictor/index trailer); ASL2 carried a modified ADPCM codec for IMA (also used for IRLP), ASL3's channel
driver handed the packets to Asterisk's stock Dialogic translator, and it never worked. ADPCM was removed from the
VOTER driver in 3.10.8 (PR #1315, issue #878, Voter #34). The maintainers' discussion there says ADPCM isn't used
much and mu-law is preferred **[I]**.

## 6. Bench result explained

The bench (docs/spec/usrp-adpcm.md section 4, package 3.8.3) reported: type 0 keyed and played; type 6 (160-byte
payload) and type 5 (80, 84 byte payloads) keyed with dead air; only type 0 ever sent.

| Observation | Source behavior |
|---|---|
| Type 0 PCM keys and plays | as expected: 320-byte payload **[S]** |
| Only type 0 sent back | the driver can send nothing else **[S]** |
| Type 6, 160-byte payload | wrong length: **dropped silently, cannot key** **[S]** |
| Type 5, 84 or 116-byte payloads | wrong length: **dropped silently, cannot key** **[S]** |
| "Keys on any frame's keyup flag" | **not so**: the keyup flag is never read. Keying comes only from 320-byte non-TEXT payloads **[S]** |

So the "node keyed" result for mu-law and ADPCM was not caused by those frames **[N]**. Likely causes, in order **[N]**:

1. The node's own transmitter still up from the PCM run: with `duplex = 2` app_rpt holds the transmitter through
   its hang time (default 5 s) and courtesy tone, and the USRP channel streams type 0 frames (silence, tones) the
   whole time. A test that ran the formats back to back, or judged "keyed" by frames coming back, sees this.
2. Node telemetry or ID on the same channel, which also key the transmitter and produce type 0 frames.
3. A test harness that inferred "keyed" from its own keyup flag or from frames returned, not from the node's
   receive state.

A bench rerun can tell them apart **[N]**: wait more than the hang time between formats; watch `usrp show` (the
receive countdown and read count) or Asterisk debug level 1 ("RX ON" / "RX OFF" per channel) or `rpt show variables`
(receive keyed). Prediction from the source: type 6 at 160 bytes and type 5 at 84 bytes never show RX ON; a type 5
or type 6 frame padded to 320 bytes keys and plays as noise; a header-only keyup 1 frame never keys.

Also: "mu-law gave near silence, ADPCM silence" fits the sent-back stream being the node's idle or courtesy audio,
not decoded peer audio **[N]**.

## 7. Adding ADPCM upstream

What a change to the ASL3 driver for section 5 of usrp-adpcm.md would involve, conceptually **[N]** unless marked.

### 7.1 Decode and encode in the driver

- Keep slin as the only Asterisk format. Decode IMA/DVI frames to 160 slin samples in the driver and queue them as
  today; encode slin to IMA in the driver on send. Asterisk's ADPCM translator can't be used (Dialogic, section 5).
- Receive: recognize type 5 with an 84-byte payload; decode with the frame's own predictor and index; everything
  else (queue, key countdown, overload) unchanged, since a decoded frame is a normal 20 ms frame.
- Send: encoder state carried within a transmission, reset to rest at its start, written into each frame's 4 state
  bytes; type 5 in the header; 116-byte datagrams. The end frame stays header-only.
- Byte order of the type field must be settled first: today the driver reads type in host order (little endian on
  real hosts) and writes 0. If RadioFoundry writes header words big endian, a type 5 frame reads as 0x05000000 on the
  node. The new code would have to accept both, or the radio must match what the node reads (little endian type,
  as Analog_Bridge evidently does). Note the existing mix: sequence and keyup big endian, type host order.

### 7.2 Where the format choice comes from

| Option | Notes |
|---|---|
| Config option in the channel string (a fourth field) or a channel config file | explicit, no surprise for existing peers; the channel string parser already splits on ':' so a fourth field is natural. Needs a doc and a default (PCM) |
| Detect from received type | receive: always safe to decode type 5 at 84 bytes, since today such frames are dropped. Send: switch to ADPCM only after the peer has sent ADPCM, per channel, and keep it until the channel is rebuilt. Risk: a peer that only listens never selects it; a peer that sends both gets a flapping format |
| Both | accept any known format on receive always; send in the configured format, with "auto" (mirror the last received voice type) as an option. Most likely acceptable upstream |

### 7.3 Compatibility

- Existing peers (Analog_Bridge, GNU Radio scripts, usrp2m17-style bridges, Zello bridge) send type 0 at 320 bytes
  and expect type 0 back: unaffected if send stays PCM by default and receive only adds a type 5 branch.
- Type 5 and 6 already mean ADPCM and mu-law in DVSwitch's USRP clients (usrp-adpcm.md section 4 cites DVSwitch's
  "SLIN | ULAW | ADPCM" codec choice). **Nothing in the AllStarLink repositories defines or mentions USRP types above
  2**; the ASL driver knows only 0 (voice), 1 (DTMF) and 2 (text) [S]. Whether DVSwitch's type 5 payload layout is
  the same as ours (state bytes, nibble order, frame length) is not answered by any ASL source; it must be checked
  against DVSwitch separately before reusing the number.
- A DVSwitch peer sending its own type 5 to a node with our decoder would be misdecoded if the layouts differ; a
  length check (84 bytes exactly) limits the damage. Type 6 (mu-law, 160 bytes) is a smaller, uncontroversial change
  with Asterisk's own mu-law tables and could go first.
- The receive queue and 25-frame overload rule are unchanged by format; ADPCM doesn't help or hurt jitter.
- Bandwidth is the stated motive; the ASL maintainers argued in #878 that few links still need low bandwidth. An
  upstream PR should lead with the serial-link use case.

### 7.4 Alternative with no upstream change

A host bridge between the radio and the node that converts type 5 to type 0 PCM and back (as usrp-adpcm.md section
4 concludes). It must send 320-byte payloads, key the node by sending frames (not by the keyup flag), and needn't
send keyup 0 frames to the node, though they are harmless.

## 8. Relevant issues and PRs

| Item | URL | Point |
|---|---|---|
| app_rpt #437 | https://github.com/AllStarLink/app_rpt/issues/437 | "Receive queue exceeds the threshold of 320" with DVSwitch; mangled audio at a transmission's start |
| app_rpt #442 | https://github.com/AllStarLink/app_rpt/issues/442 | the printed 320 was the frame size, the threshold is 25 |
| app_rpt PR #454 | https://github.com/AllStarLink/app_rpt/pull/454 | overflow message to debug |
| app_rpt #1223 | https://github.com/AllStarLink/app_rpt/issues/1223 | threshold 25 too low for bursty bridges (Zello); asks for a config key; open. Maintainer comment: EchoLink uses 30 frames, TLB 20 |
| app_rpt #1031, PR #1033 | https://github.com/AllStarLink/app_rpt/issues/1031 | text frames gated by the voice length; fixed in 3.9.0 |
| app_rpt #1356, PR #1358 | https://github.com/AllStarLink/app_rpt/issues/1356 | Analog_Bridge binary metadata as TEXT breaks WebRTC links; non-UTF-8 now dropped |
| app_rpt PR #1359 | https://github.com/AllStarLink/app_rpt/pull/1359 | channel table locking |
| app_rpt #420 | https://github.com/AllStarLink/app_rpt/issues/420 | IAX2, not USRP: DVSwitch Mobile with ulaw causes backlog warnings and CPU load; ADPCM or SLIN avoids it |
| app_rpt #878, Voter #34, PR #1315 | https://github.com/AllStarLink/app_rpt/issues/878 | VOTER IMA ADPCM vs Asterisk's Dialogic ADPCM; removed |
| ASL-Asterisk PR #11, #92 | https://github.com/AllStarLink/ASL-Asterisk/pull/11 | in-band DTMF decode on USRP receive |

No issue, PR or doc in the AllStarLink organization asks for or discusses mu-law or ADPCM on USRP (searched for
usrp with ulaw, adpcm, codec) **[I]**.

## 9. Open questions

1. What DVSwitch Analog_Bridge and its clients put in a type 5 frame (state bytes, nibble order, frame length) and
   the byte order of every header word, from a packet capture. The ASL source can't answer it.
2. Rerun the bench as in section 6 to confirm mu-law and ADPCM frames never key the node.
3. Whether the radio should write the type field little endian (what the node reads) while keeping sequence and keyup
   big endian, to have TEXT frames recognized by ASL. RadioFoundry's usb-audio.md says header words are big endian.
4. Whether ASL maintainers would take a format option on USRP, given #878's view of ADPCM; #1223 shows they are open
   to making USRP tunables configurable.
5. The node's 25-frame overload rule with a serial-linked radio: PPP latency bursts over 500 ms flush audio and blip
   COS. A host bridge can smooth this; a direct link can't.
