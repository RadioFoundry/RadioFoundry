<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# ASL3 USRP channel driver: behavior

How AllStarLink 3's USRP channel driver behaves toward a USRP peer, for the USRP ADPCM work (#1023,
[usrp-adpcm.md](usrp-adpcm.md)): the UDP ports, the frame layout it takes and sends, and whether it accepts ADPCM (it
does not). Versions are app_rpt releases; the bench node ran 3.8.3 (package `22.8.2+asl3-3.8.3`). The `rxchannel`
string is documented in the ASL3 manual (`docs/config/rpt_conf.md`).

## 1. Driver history

| Release | Change |
|---|---|
| ASL2 | Same wire behavior as ASL3: PCM only, text accepted only in a 320-byte payload |
| 3.0.x (2024) | Queue overflow logged as WARNING with the wrong number (320 instead of 25): the forum "threshold of 320" message |
| 3.3.0 | Queue overflow message demoted to debug |
| 3.8.3 (bench) | Wire behavior as section 3 and 4; text only in a 320-byte payload |
| 3.9.0 | Text frames of any length accepted (PR #1033) |
| after 3.10.8 (unreleased `main`) | Non-UTF-8 text dropped (PR #1358); channel table locking (PR #1359) |

## 2. Configuration

| Item | Behavior |
|---|---|
| Where | Only the channel string, as `rxchannel = USRP/<peer ip>:<peer port>[:<local port>]` in `rpt.conf` |
| Peer ip | IP address or host name the driver sends to; default 127.0.0.1 if empty |
| Peer port | UDP port the driver sends to; default 1234 if empty |
| Local port | UDP port the driver listens on; defaults to the peer port |
| Bind address | 127.0.0.1 if the peer address starts with "127.", otherwise all interfaces |
| Sample in docs | `USRP/127.0.0.1:34001:32001`: the node sends to 34001 and listens on 32001 |
| Format or codec option | **None.** No config file, no rpt.conf key, no channel string option selects a format |
| Module load | The shipped `modules.conf` has `noload` for the USRP module; a node using it must load it |
| Channels | At most 16 USRP channels per Asterisk instance |
| DTMF | app_rpt turns in-band DTMF detection on for the receive channel through the standard tone-verify channel option; the driver then runs Asterisk's DTMF detector over received audio |
| CLI | `usrp show` lists each channel: transmit keyed, the receive key countdown, packets read and written |

Note for docs/spec/usrp-adpcm.md section 4, which wrote the string as `<ip>:<rx port>:<tx port>`: the first port is
where the node **sends** (the peer's port), the second where it **listens**.

## 3. Receive (peer to ASL)

### 3.1 Datagram acceptance

The driver reads at most 512 bytes of a datagram. A longer datagram is truncated by the kernel and so has the wrong
payload length. The source address is not checked: any sender on the bound address and port is accepted, and
replies still go to the configured peer.

| Check, in order | Result |
|---|---|
| Shorter than 32 bytes | dropped, NOTICE logged |
| First four bytes not "USRP" | dropped, NOTICE logged |
| Sequence (bytes 4..7, big endian) | compared with the previous one + 1; a gap logs a data-loss NOTICE unless either value is 0. Never used to reorder, drop or detect duplicates |
| Type (bytes 20..23) equals 2 **read in host byte order** | TEXT, section 3.4 |
| Otherwise, payload exactly 320 bytes | queued as one 20 ms frame of 16-bit PCM, **whatever the type** |
| Otherwise | dropped silently: no log, no key, no effect |

Header fields never read on receive: memory, **keyup**, talkgroup, mpxid, reserved.

Byte order:

| Field | Order |
|---|---|
| Sequence | big endian (converted) |
| Type | not converted: compared as the host's native 32-bit word, so on the usual little-endian host a TEXT frame must carry type 2 as little endian (bytes `02 00 00 00`) |
| PCM samples | passed to Asterisk unconverted as native signed linear, so little endian on the usual hosts |

DVSwitch Analog_Bridge's metadata text frames are recognized on current nodes (#1356 shows them arriving), so
Analog_Bridge evidently writes the type field little endian. A peer that writes type 2 big endian gets its
text frames treated as voice if the payload is 320 bytes (noise), and dropped otherwise.

### 3.2 Frame types

| Type | Name | Handling |
|---|---|---|
| 0 | VOICE | played if the payload is 320 bytes, else dropped |
| 1 | DTMF | no special handling: played as PCM if 320 bytes, else dropped. DTMF reaches app_rpt only by in-band detection on the audio |
| 2 | TEXT | section 3.4 |
| 3, 4 (PING, TLV), 5 (ADPCM), 6 (mu-law), any other | unknown to the driver: played **as PCM** if the payload happens to be 320 bytes, else dropped silently |

A header-only frame (32 bytes, any type, any keyup) has payload length 0: dropped silently, with no effect on keying
.

### 3.3 Keying (COS), queue and pacing

Receive keying is derived from the presence of voice frames, not from the keyup flag.

| Item | Behavior |
|---|---|
| Queue | every accepted voice frame is appended to an unbounded queue |
| Clock | the queue is drained only when app_rpt writes a frame to the channel, one received frame per write. app_rpt writes the node's transmit audio (muted when not transmitting) about every 20 ms continuously, so the playout clock is the node's own 20 ms clock |
| Key | when a frame is taken from the queue and the channel was not keyed, the driver signals Asterisk's radio-key indication to app_rpt (receiver active) |
| Hold | each frame taken from the queue rearms a countdown of 4; every write decrements it |
| Unkey | radio-unkey is signaled on the third write after the last frame taken, about 60 ms after the last frame plays, if no further frame arrives |
| Overload | if more than 25 frames (500 ms) are queued at a write, the whole queue is discarded, no audio is played on that write, and if keyed the channel unkeys on that same write |
| Overload log | debug level since 3.3.0; WARNING with a wrong number (320) before |
| Jitter buffer | none beyond the queue. No reordering, no loss concealment, no fill: an empty queue plays nothing |
| Drift | a peer whose clock runs faster than the node's grows the queue (latency) until it passes 25 frames and is flushed, with an unkey blip; bursty senders hit this often (#1223, Zello bridge) |

Consequences:

- A peer cannot key the node with header-only keyup frames, and cannot unkey it with a keyup 0 frame. Keyup 0 at the
  end is harmless but ignored; unkey follows about 60 ms after the voice stops.
- Sending 320-byte silence frames keeps the node keyed.
- Any 320-byte payload keys the node and is played as PCM, whatever its type.

### 3.4 TEXT frames

| Item | 3.8.3 (bench) | 3.9.0 and later |
|---|---|---|
| Accepted when | type 2 (host order) **and** payload exactly 320 bytes | type 2 (host order), payload 1 byte or more |
| Text | bytes up to the first NUL | bytes up to the first NUL, at most the payload |
| Non-UTF-8 | passed on | passed on in releases up to 3.10.8; dropped (debug log) on `main` after PR #1358 |

app_rpt then broadcasts the text to all linked nodes as a node-to-node text message of the form "M <node name> 0
<text>" (the node name upper-cased). It does not parse it; it does not affect keying, talkgroup or caller
display in app_rpt. Analog_Bridge's `exportMetadata` sends DMR metadata this way, partly binary (#1356)
.

No TLV, talkgroup, memory or mpxid metadata is read anywhere in the driver.

## 4. Send (ASL to peer)

| Item | Behavior |
|---|---|
| Voice | one datagram per Asterisk voice frame written while app_rpt has the channel's transmitter keyed: 32-byte header + the frame's samples (normally 320 bytes, 160 samples, 20 ms) |
| Sample format | Asterisk signed linear 16-bit, 8 kHz, native byte order (little endian on usual hosts) |
| Frame length | the Asterisk frame's length, up to 320 bytes; a longer frame is refused with a WARNING. app_rpt delivers 20 ms frames, so 352-byte datagrams in practice |
| Header on voice | "USRP"; sequence big endian; memory 0; keyup 1 (big endian); talkgroup 0; **type 0**; mpxid 0; reserved 0 |
| Sequence | per channel, starts at 0 when the channel is created, +1 for every datagram sent (voice and end frames), never reset |
| Pacing | one datagram per app_rpt write, about every 20 ms on the node's clock; no batching |
| Not keyed | nothing is sent. No silence frames, no keepalive, no ping |
| End of transmission | on the next radio-key or radio-unkey indication after at least one voice frame was sent, one 32-byte header-only datagram: "USRP", sequence, all other fields 0 (keyup 0, type 0) |
| TEXT | never sent: text Asterisk hands the channel is only logged at debug |
| DTMF | never sent: digit begin and end from Asterisk are ignored (the end is printed on the console) |
| Send errors | the first one per channel logs a WARNING, later ones are silent |

## 5. Asterisk formats

| Item | Behavior |
|---|---|
| Native format | signed linear 8 kHz ("slin") only; raw and translated read and write formats all set to slin |
| Channel requests | a request whose format set doesn't include slin is refused |
| Writes in another format | refused with a WARNING; in practice Asterisk's core translates to slin before the write |
| Translators | none involved: received audio enters Asterisk as slin, transmit audio leaves as slin. codec_ulaw and codec_adpcm are never in this path |
| Could the channel carry ADPCM? | Only by declaring an Asterisk ADPCM format, and Asterisk's "adpcm" format is Dialogic/OKI ADPCM, not IMA/DVI. ASL3 ships Asterisk's codecs unmodified (no codec patch in asl3-asterisk). So an IMA/DVI payload passed to Asterisk as "adpcm" decodes wrong; the driver must decode IMA itself to slin |

The ASL project hit exactly this with the VOTER/RTCM: VOTER payload 3 is IMA/DVI ADPCM (40 ms, 163 bytes with a
3-byte predictor/index trailer); ASL2 carried a modified ADPCM codec for IMA (also used for IRLP), ASL3's channel
driver handed the packets to Asterisk's standard Dialogic translator, and it never worked. ADPCM was removed from the
VOTER driver in 3.10.8 (PR #1315, issue #878, Voter #34). The maintainers' discussion there says ADPCM isn't used
much and mu-law is preferred.

## 6. Bench result explained

The bench (docs/spec/usrp-adpcm.md section 4, package 3.8.3) reported: type 0 keyed and played; type 6 (160-byte
payload) and type 5 (80, 84 byte payloads) keyed with dead air; only type 0 ever sent.

| Observation | Driver behavior |
|---|---|
| Type 0 PCM keys and plays | as expected: 320-byte payload |
| Only type 0 sent back | the driver can send nothing else |
| Type 6, 160-byte payload | wrong length: **dropped silently, cannot key** |
| Type 5, 84 or 116-byte payloads | wrong length: **dropped silently, cannot key** |
| "Keys on any frame's keyup flag" | **not so**: the keyup flag is never read. Keying comes only from 320-byte non-TEXT payloads |

So the "node keyed" result for mu-law and ADPCM was not caused by those frames. Likely causes, in order:

1. The node's own transmitter still up from the PCM run: with `duplex = 2` app_rpt holds the transmitter through
   its hang time (default 5 s) and courtesy tone, and the USRP channel streams type 0 frames (silence, tones) the
   whole time. A test that ran the formats back to back, or judged "keyed" by frames coming back, sees this.
2. Node telemetry or ID on the same channel, which also key the transmitter and produce type 0 frames.
3. A test harness that inferred "keyed" from its own keyup flag or from frames returned, not from the node's
   receive state.

A bench rerun can tell them apart: wait more than the hang time between formats; watch `usrp show` (the
receive countdown and read count) or Asterisk debug level 1 ("RX ON" / "RX OFF" per channel) or `rpt show variables`
(receive keyed). Expected: type 6 at 160 bytes and type 5 at 84 bytes never show RX ON; a type 5
or type 6 frame padded to 320 bytes keys and plays as noise; a header-only keyup 1 frame never keys.

Also: "mu-law gave near silence, ADPCM silence" fits the sent-back stream being the node's idle or courtesy audio,
not decoded peer audio.

## 7. Adding ADPCM upstream

What a change to the ASL3 driver for section 5 of usrp-adpcm.md would involve, conceptually.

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
  "SLIN | ULAW | ADPCM" codec choice). **AllStarLink defines no USRP type above 2**: the driver knows only 0 (voice),
  1 (DTMF) and 2 (text). Whether DVSwitch's type 5 payload layout is the same as ours (state bytes, nibble order,
  frame length) has to be checked against DVSwitch before reusing the number.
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

No issue, PR or doc in the AllStarLink organization asks for or discusses mu-law or ADPCM on USRP.

## 9. Open questions

1. What DVSwitch Analog_Bridge and its clients put in a type 5 frame (state bytes, nibble order, frame length) and
   the byte order of every header word, from a packet capture.
2. Rerun the bench as in section 6 to confirm mu-law and ADPCM frames never key the node.
3. Whether the radio should write the type field little endian (what the node reads) while keeping sequence and keyup
   big endian, to have TEXT frames recognized by ASL. RadioFoundry's usb-audio.md says header words are big endian.
4. Whether ASL maintainers would take a format option on USRP, given #878's view of ADPCM; #1223 shows they are open
   to making USRP tunables configurable.
5. The node's 25-frame overload rule with a serial-linked radio: PPP latency bursts over 500 ms flush audio and blip
   COS. A host bridge can smooth this; a direct link can't.
