<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# NXDN

NXDN conventional voice (the NXDN Technical Specifications: TS 1-A Common Air Interface, TS 1-B Basic Operation), on
the air interface ([air-interface.md](air-interface.md)). Switch: `CONFIG_NXDN`, which also builds the air interface
([build-config.md](../build-config.md)). Which radios could carry it: [feature-matrix.md](../feature-matrix.md).
Clause numbers below are TS 1-A's unless they say TS 1-B.

State:

| Part | State |
|---|---|
| Frame codec: FSW, LICH, scrambler, SACCH, FACCH1, the four VCH (1, 2) | written, host tested |
| Receive, the call layer, the engine (3, 4, 7) | written, host tested; 4800 bit/s, and 9600 bit/s with half-rate voice |
| Voice (5) | through the DMR side's voice path to the vocoder the board hosts (`hal_vocoder_t`), or to a baseband that plays the voice itself; host tested |
| The radio core: mode, settings, PTT, debug link, home screen (6) | written, host tested |
| Codeplug channels, the site's Codeplug Editor ([nxdn-codeplug.md](nxdn-codeplug.md)) | written, host tested |
| Scan (6.4) | written, host tested; not checked on a radio |
| Dual watch | written, host tested: a stored NXDN channel on either side, the receiver alternating onto it ([radio-features.md](radio-features.md) 2.1); not checked on a radio |
| Channel editor on the radio | written, host tested: RAN, rate, group, unit ID ([ui.md](ui.md) 2.1) |
| On air | transmit checked off air on a radio at both rates (`test_nxdn_tx_off_air`); receive checked at both rates with a bench transmitter, speech frames through the vocoder included (`test_nxdn_rx_from_bench`, `test_nxdn_rx_speech`); the sound at the speaker checked by ear on the HR_C6000 radios, where it goes through the prompt FIFO ([gotchas](gotchas/01-hrc6000-timing.md) 1.14) |
| NXDN Scrambler, 4800 and 9600 EHR | implemented and host tested; [checked on air](../feature-matrix.md) against another radio running RadioFoundry and a commercial portable |
| NXDN AES-256, 4800 and 9600 EHR | implemented behind a build switch and host tested |
| 9600 bit/s full-rate voice (EFR), data, trunking and DES | not written (10). Unsupported encrypted calls are recognized and not played |

## 1. On air

| Item | 4800 bit/s | 9600 bit/s | Clause |
|---|---|---|---|
| Channel | 6.25 kHz | 12.5 kHz | table 2.3-1 |
| Symbol rate | 2400 symbols/s | 4800 symbols/s | table 2.3-1 |
| Deviation of the outer symbols (+3, -3) | 1050 Hz | 2400 Hz | table 3.3-1 |
| Transmit filter | root raised cosine, roll-off 0.2, times the shaper sin(πfT)/(πfT) | same | 3.4 |
| Receive filter | root raised cosine times the inverse shaper | same | 3.5 |

The dibit map is the air interface's (`01` +3, `00` +1, `10` -1, `11` -3; 3.3).

A frame is 192 symbols (80 ms at 4800 bit/s, 40 ms at 9600):

| Symbols | Field | Bits |
|---|---|---|
| 0-9 | Frame sync word (FSW), `CDF59` | 20 |
| 10-17 | LICH | 16 |
| 18-47 | SACCH | 60 |
| 48-191 | four VCH of 72 bits, or a FACCH1 in VCH 1-2 and/or 3-4 | 288 |

A transmission opens with a preamble: the reference deviation pattern (`5F` three times, 3.6), then `5775FD` (4.4.3),
24 symbols. Every frame but the FSW is scrambled (4.6: X⁹ + X⁴ + 1, starting at `0 1 1 1 0 0 1 0 0`, one bit per
dibit's high bit).

The LICH (4.5.1, figure 4.5-7): seven bits (RF channel type 2, functional channel 2, steal option 2, direction 1) and
even parity over the first four, each bit sent as an outer symbol (0 as `01`, 1 as `11`). A conventional voice
channel's frames are RDCH (`10`); a trunked system's voice channel sends RTCH (`01`) with the same functional
channels, so receive takes both.

| Functional channel (USC) | Meaning |
|---|---|
| `00` | SACCH non-superframe: a call's first and last frames |
| `10` | SACCH superframe: a call's voice frames; four make a superframe |
| `11` | SACCH superframe whose FACCH1 frame is idle (9600 bit/s, TS 1-B 4.1.2.1) |
| `01` | UDCH (data): refused |

| Steal option | VCH 1-2 | VCH 3-4 |
|---|---|---|
| `00` | FACCH1 | FACCH1 |
| `01` | FACCH1 | voice |
| `10` | voice | FACCH1 |
| `11` | voice | voice |

## 2. Fields and FEC (`core/nxdn/nxdn_frame.c`, `core/fec/conv.c`)

| Field | Content | Code | Clause |
|---|---|---|---|
| SACCH | SR (structure 2 bits, RAN 6), 18 bits of message | CRC6 (x⁶+x⁵+x²+x+1), 4 tail bits, rate 1/2 K=5, punctured to 60 bits (`111111 / 110110`), interleaved in rows of 12 | 4.5.3 |
| FACCH1 | one 80-bit layer 3 message | CRC12 (x¹²+x¹¹+x³+x²+x+1), 4 tail bits, rate 1/2 K=5, punctured to 144 bits (`11 / 01`), interleaved in rows of 16 | 4.5.4 |
| VCH | 72 bits of voice with the voice frame's own FEC | none on the frame level (5) | 4.5.2, 7.2 |

The convolutional code is G1 = 1 + D³ + D⁴, G2 = 1 + D + D² + D⁴ (4.5.3). The CRCs start with all ones and are sent
highest register bit first (figures 4.5-10, 4.5-11).

The Viterbi decoder is shared (`core/fec/conv.c`): any rate 1/2 code of constraint length 5, soft or hard, punctured
bits as erasures. Its memory is the caller's: one `uint16_t` of decisions per input bit (192 bytes for a FACCH1),
plus 64 bytes of path metrics and 32 of branch outputs on the stack (160 bytes of stack on Cortex-M4 at `-Os`). About
160 operations per input bit:

| Decode | Input bits | Operations |
|---|---|---|
| SACCH | 36 | about 5,800 |
| FACCH1 | 96 | about 15,400 |
| A voice frame (SACCH) | | about 5,800 per frame: 72,000/s at 4800 bit/s |
| A header or FACCH1 frame (SACCH, two FACCH1) | | about 36,500 |

Soft values come from the frame's soft symbols: a dibit's high bit by the sign, its low bit by the distance from the
inner level. The free distance after puncturing is 5 (SACCH) and 4 (FACCH1).

## 3. Receive (`core/nxdn/nxdn_rx.c`)

The framer looks for two patterns:

| Pattern | Symbols | Errors | Where |
|---|---|---|---|
| FSW | 10 | 2 bits | every frame (5.3.1.2, N5) |
| Preamble tail and FSW | 19 | 3 bits | a transmission's start only (N6 = 1) |

A 10-symbol pattern turns up in noise and in payload, so the head hook decides whether a frame is there:

| Case | Result |
|---|---|
| LICH parity holds, RDCH or RTCH, not UDCH, at most one LICH symbol inner | the frame is taken; the SACCH is decoded |
| SACCH CRC holds and its RAN is not ours (unless ours is 0) | refused, counted (`ran_rejects`): another system on the channel |
| LICH lost inside a call's superframes | up to two frames in a row are placed by the call's order |
| Five frames without a sync (N7) | the signal is lost |

The profile: 4-level, root raised cosine 0.2, the deviations of 1, `bw` 12.5 kHz (the narrowest a radio sets; 6.25
kHz is open, 9), and `sync_any_syms` = 192: a sync opens every frame, though none is 24 symbols long
([air-interface.md](air-interface.md) 2).

## 4. The call layer (`core/nxdn/nxdn_call.c`)

Messages (TS 1-B 6.4): VCALL `01` and TX_REL `08` carry the same octets (type, control option, call type and voice
option, source ID, destination ID, cipher and key ID in VCALL only). VCALL_IV `03` carries an encrypted call's
initialization vector. IDs are 16 bits; `FFFF` is all.

Receive:

| Frame | Effect |
|---|---|
| Header (non-superframe, two FACCH1 VCALL) | a call starts with its fields |
| A superframe frame without a call | a call starts as a late entry; its fields come once the four SACCH parts (structures 1/4 to 4/4) are in, in order (TS 1-B 4.1.6) |
| VCALL_IV in either FACCH1 | an AES or DES VCALL can supply an IV |
| Header VCALL with other fields during a call | the old call ended unseen: a new one starts |
| Superframe VCALL with other fields during a call | taken only when the next superframe's VCALL matches: each SACCH part has a 6-bit CRC, so about one corrupted part in 64 passes |
| A SACCH with another RAN than the call's (heard with RAN 0, or a call started on a header whose SACCH was lost) | the call's RAN changes only when the next SACCH carries the same one, for the same reason |
| TX_REL, or the signal lost | the call ends |

Voice is handed on once the VCALL is known and the voice option is half rate (4800 or 9600 EHR).
Encrypted voice also needs a supported cipher and a configured key. AES requires IV synchronization.
An IV message on its own does not change a clear call. Voice that fails these checks is counted in
`voice_held` and withheld from playback.
Scrambled voice takes its superframe position from the frame's SACCH. A frame whose SACCH fails, and whose LICH was
read, carries the position on from the last valid one once a valid SACCH has followed the one before it in sequence.
A SACCH that breaks a sequence known so far is not followed until the next one agrees with it (its CRC has 6 bits).
Other scrambled voice without a valid SACCH is held.

Transmit (TS 1-B 4.1.3): preamble, a header frame (SACCH IDLE, VCALL in both FACCH1), superframe frames (SACCH VCALL
part 1/4 to 4/4, four VCH), and a release frame (SACCH IDLE, TX_REL in both FACCH1). Frames go out symbol by symbol:
a voice frame's FSW, LICH, SACCH and first VCH leave with its first voice frame, each later voice frame releases the
next 36 symbols. At 9600 bit/s every second frame is a FACCH1 frame (TS 1-B 4.1.2.1). When the key is let go, the
frame in hand is filled with silence; a frame with nothing on air yet is dropped and the release frame follows the
one before. The direction bit is inbound (table 5.2-2).

## 5. Voice

A VCH is one 20 ms voice frame of the half-rate vocoder (3600 bit/s with FEC, 2450 without; 7.2), 72 bits. NXDN
carries it scrambled with the frame (2) and otherwise as the vocoder gives it: its FEC is the vocoder's. The
standard's two FEC test frames (7.2.1) give the same 72 bits through the DMR side's frame FEC (`nxdnTest`), so the
frame is the one the board's DMR vocoder takes.

The voice path is the DMR side's (`core/dmr/ambe/ambeVoice.c`, [dmr-voice.md](dmr-voice.md)): the engine's `rx_voice`
hook hands each 72-bit frame to its sink, which takes the FEC off (`ambeFec`, 72 to 49 bits) and queues the 49
parameter bits for `hal_vocoder_t`; `tx_voice` takes the next frame from its source, which encodes the microphone's
49 bits and adds the FEC. The audio stream runs while the engine does.

A board whose baseband plays the voice (`CAP_MODEM_VOICE`) has no `hal_vocoder_t`. When its modem has the play hooks
(`hal_dmr_modem_t.play_begin`, `play_frame`, `play_end`; [modem-sct.md](modem-sct.md) 7.1), the engine's 72-bit
frames go to the modem unchanged, from the call's first voice frame to its end, and the core opens the speaker path
while the call plays. Descrambling happens before the hook (the call layer re-adds the FEC), so the modem gets clear
frames. To transmit, a modem with the record hooks (`rec_begin`, `rec_frame`, `rec_end`; [modem-sct.md](modem-sct.md)
7.2) encodes the microphone from the header on, and `tx_voice` takes its frames until the release. The encoder ends
once the transmitter is off (`tx_clear`), not at the release: ending the encoder can restore codec outputs that share
the modulator with the samples still queued; a frame not ready yet goes as silence
(`tx_filler`), and `nxdn.modem_tx_frames` counts the modem's. The engine scrambles them as any other frame. Nothing in
the tree encodes or decodes NXDN speech: the engine, the call layer, the tests and `nxdntool` move made-up patterns.

With `CONFIG_NXDN_SCRAMBLER` and a key from 1 to 32767, TS 1-D 5.3.1 and 5.4.4.1 apply a key-seeded 15-bit sequence
to the 49 vocoder bits before FEC. The sequence restarts at each four-frame superframe; the positions of 9600-bit/s
FACCH1 frames are skipped. The VCALL identifies the scramble cipher and key ID. On an
NXDN Conventional system channel the receiver selects the system key by those fields, and holds scrambled voice
when no matching key is available. Transmit uses the channel's selected key and refuses PTT if it is unavailable.
See [NXDN in the codeplug](nxdn-codeplug.md). RX corrects FEC before descrambling and keeps
the channel errors it corrected, so the vocoder still sees them. A frame whose protected bits can't be corrected is
held, as the scrambled bits could play as noise. TX drops a vocoder frame that fails FEC and uses scrambled silence if the air
queue needs a replacement frame. The scrambling is unauthenticated and an
incorrect key cannot be detected. Scrambled voice was checked on air against another radio running RadioFoundry and a commercial portable. See the [feature matrix](../feature-matrix.md).

| Item | State |
|---|---|
| Bit order | settled: the standard's FEC test frames (7.2.1) are what `ambeFecEncode` gives for their parameter bits (`nxdnTest`), so the VCH is the DMR frame bit for bit |
| Silence | the DMR side's silence frame (`dmr_ambe_silence`), which is 7.2.1's second test frame |
| 9600 bit/s full rate (EFR, 144-bit VCH, 7200 bit/s) | out of scope: such calls are held, not played |

### 5.1 AES-256

`CONFIG_NXDN_AES` enables conventional EHR voice at 4800 and 9600 bit/s (`core/nxdn/nxdn_aes.c`, TS 1-D).

| Item | How |
|---|---|
| Key | 32 bytes, looked up by NXDN system, cipher 3 and six-bit Key ID. The channel selects its transmit key ([nxdn-codeplug.md](nxdn-codeplug.md)). |
| Signaling | The header carries VCALL and VCALL_IV. SACCH sends VCALL and the next VCALL_IV in each eight-frame encryption session. |
| Keystream | The TS 1-D generator extends the 64-bit seed to a 128-bit IV. AES-256 OFB feeds back its first block and starts voice at the second. Each EHR slot consumes 49 bits, including slots replaced by FACCH1. |
| RX | Voice FEC precedes decryption. Audio is held until a matching key and a synchronized IV are available. Late entry or lost sync recovers at a session boundary with a complete IV. |
| TX | Encryption precedes voice FEC. TX requires a matching key and a saved IV reservation. An underrun sends encrypted silence. |

#### 5.1.1 The IV sequence

OFB repeats its keystream if a seed is reused with the same key.
`core/crypto/aes_iv64.c` holds the shared seed step and reservation jump. It also provides a reverse step for P25 AES late entry.

| Rule | How (`radio_nxdn.c`) |
|---|---|
| First position | Encrypt a block containing the device UID, an NXDN tag and uptime under the traffic key. Take the first 64 bits as the seed. |
| Reservation | The settings record saves the end of a block of eight calls before any seed is used. Each call gets up to 1024 session seeds. |
| Restart | Skip to the saved end. TX waits for the next reservation to reach flash. |
| Settings reset or restore | The on-radio reset preserves the saved end. A live restore is repaired from RAM before AES TX resumes. Replace the traffic keys after restoring an older raw image, which can rewind the sequence. |

#### 5.1.2 Verification and limits

- Published IV and EHR vectors and encrypted TX and RX pass host tests.
- On-air NXDN96 interoperability and NXDN48 missing-key transmit refusal are verified in the [feature matrix](../feature-matrix.md#radio-and-voice).
- The host suite checks the OFB byte transform with the published UDCH vector. Firmware supports AES voice calls only.
- OFB provides no authentication or replay protection. The shared AES core uses secret-indexed S-box tables.

## 6. The radio core (`core/radio/radio_nxdn.c`)

`RADIO_MODE_NXDN` runs the engine on the board's air interface with the board in its digital mode and the DMR stack
stopped, as P25 does ([p25.md](p25.md) 7). The engine's memory is its own, or with P25 built and no lending vocoder
the memory P25 keeps for itself (one engine runs at a time).

| State | Engine | PTT |
|---|---|---|
| NXDN, the provider's fit has TX at the rate | running | keys: preamble, header, voice, release frame |
| NXDN, the fit has TX only | running, nothing is received | keys |
| NXDN, the fit has RX only | running, receive only | refused, `TXDENY_AIR_NO_TX` ("This mode: receive only") |
| NXDN, the fit has neither | not started (`nxdn.begin_fails`) | refused, `TXDENY_REFUSED` |
| No codec on a board that needs one | running | refused, `TXDENY_NO_CODEC` |
| Leaving NXDN, a retune | stopped, started again on the new frequency | |

Transmit timing, the time-out and the release follow P25's (one table of operations per air mode, `radio_air.h`).
Settings sent while transmitting take effect when the transmission ends; a rate change starts the engine over.

### 6.1 Selecting it

| Where | How |
|---|---|
| VFO | the mode tile: FM, DMR, P25, NXDN, YSF in turn, each where the board runs it (`radio_nxdn_fits`); saved with the VFO |
| A channel | a channel of kind 4 ([nxdn-codeplug.md](nxdn-codeplug.md)), or a temporary mode change (debug link op 31, mode 3), which Save to channel stores as one |
| Debug link | `rfoundry_debug.py radio mode nxdn` ([debuglink.md](debuglink.md) 3.8) |

Refused in the listen-only bands, and where the board's air interface carries neither rate.

### 6.2 Settings

RAM only, one set for the VFO and for channels in NXDN for now (`radio_req_nxdn_settings`, debug link op 43,
`rfoundry_debug.py radio nxdn`). A stored NXDN channel runs on its own: the rate, both RANs, the squelch and the talk
target come from its record. The unit ID comes from the channel, its system, or the radio-wide setting, in that
order ([nxdn-codeplug.md](nxdn-codeplug.md)). The debug settings apply to the VFO. The debug link view shows what is in force (`nxdn.run.*`).

| Setting | Values | Default | Notes |
|---|---|---|---|
| Rate | 4800 bit/s, 9600 bit/s | 9600 | the engine's `rate9600`; a rate change is a new session |
| RAN, receive | 0 to 63 | 0 | 0 takes every RAN (TS 1-B 4.1.7.1) |
| RAN, transmit | 0 to 63 | 1 | |
| Unit ID | 1 to 65519 (9) | 1 | the source of what the radio sends |
| Call | group or unit, ID | group 1 | `tx_call_type`, `tx_dst` |
| Group squelch | 0 (RAN only) or a group ID | 0 | `rx_gid`: group calls to it or to all, unit calls to the unit (TS 1-B 4.1.7) |
| Emergency | on, off | off | the control option's bit |
| Bandwidth | 12.5 kHz | | radios set 12.5 kHz at both rates (9) |
| Talk-around | | | not a setting: the frames are inbound either way (table 5.2-2) |

### 6.3 What it shows

| Where | What |
|---|---|
| Home screen | the mode name, the group or unit PTT calls on the talk line, the power, transmit RAN and rate in the chips; a call heard: who calls whom, or why it isn't played (encrypted, another group) |
| Debug link | the `nxdn` view section ([debuglink.md](debuglink.md) 3.7): the call, the settings, the provider's fit at each rate, counters |

### 6.4 Scan

A zone scan (or a VFO scan in NXDN) stops on a stored NXDN channel as on any other: the tune starts the engine at the
channel's rate. As P25's ([p25.md](p25.md) 7.1): nothing heard moves on after the dwell; a carrier (the noise reading or
the signal strength) probes up to 700 ms for a call of the channel's RAN; such a call probes up to 1.5 s while its
squelch waits for the VCALL (late entry: from the SACCH superframe); a call that plays holds; one that doesn't (another
group, encrypted) moves on. A channel at a rate the board's provider can't receive (`radio_nxdn_receives`: a transmit
only fit) is never a stop.

## 7. The engine (`core/nxdn/nxdn_engine.c`)

`nxdn_engine` is NXDN on a channel: the call layer on an air interface session, as `p25_engine` is P25's
([p25.md](p25.md) 6). The settings are those of 6 plus `silence`, the hooks `rx_start`, `rx_update`, `rx_voice`,
`rx_end` and `tx_voice`. A call that is not played is still tracked: the view says a call is on the channel, from
whom, to whom, encrypted or not. `nxdn_engine_set` changes the RAN and squelch while running; the call in hand is
judged again at its next voice frame.

Transmit follows p25.md 6: prepare (preamble and header queued), the radio core keys, go, voice pulled as the queue
drains (a frame not ready is waited for while the queue holds more than the provider's lead plus a chunk, then
silence goes), stop (the frame on air finished, the release frame), `AIR_TX_DONE`, clear.

Memory on Cortex-M4 (`-Os`):

| Item | Bytes |
|---|---|
| `nxdn_engine_t` (session, call layer both ways, frame buffers) | 1104 |
| of it `nxdn_call_rx_t` / `nxdn_rx_t` / the decoders' memory | 488 / 416 / 384 |
| `nxdn_call_tx_t` | 82 |
| Code: frame codec, receive, call layer, engine, Viterbi | 1658 + 615 + 1659 + 1054 + 712 |
| Deepest receive stack below the framer | about 310 (call layer 80, field decoder 72, Viterbi 160) |

The radio core needs from a board either a modem (7.1) or a provider (`board_t.air`) whose fit takes 2400 or 4800 symbols/s with a 10- and a
19-symbol sync, and its vocoder (`hal_vocoder_t`) for the 72-bit frames (6).

### 7.1 On a modem that runs NXDN itself (`hal_nxdn_modem_t`)

Some basebands run NXDN's air interface and its voice themselves. A board gives one as `board_t.nxdn`; NXDN then runs
on the modem, not on `board_t.air`. `nxdn_engine_begin_modem` starts the same engine on it:

| Engine part | On an air session | On a modem |
|---|---|---|
| Receive | frames through the framer, FEC and the call layer | the modem's decoded frames: LICH, RAN, up to two layer 3 messages (`nxdn_call_rx_decoded`) |
| Call, squelch, view | the call layer and section 6 | the same |
| Voice played | `rx_voice` to the vocoder | the modem plays; the engine turns its playback on and off (`play`) with the squelch |
| Transmit | the call layer's frames, voice from `tx_voice` | VCALL and TX_REL to the modem (`tx_begin`), which sends the preamble, header, microphone voice and release |
| Cipher | Scrambler (`CONFIG_NXDN_SCRAMBLER`) or AES-256 (`CONFIG_NXDN_AES`) | Clear voice only. Encrypted calls stay muted and PTT on an encrypted channel is refused. |

The modem may need time after `begin` (a chip that changes images restarts): a transmission before it is ready is
refused. A frame of another RAN is dropped as in section 3.

## 8. Tests

| Test | Covers |
|---|---|
| `tests/host/fecTest.c` (`test_conv`) | the Viterbi decoder: clean, punctured, soft against hard in noise |
| `tests/host/nxdnTest.c` | the scrambler against its register, the syncs, the LICH and its parity, SACCH and FACCH1 round trips through errors and CRC checks, VCH places, the 7.2.1 FEC frames, messages; calls through the framer: clear, RAN squelch, RAN 0, late entry, a superframe VCALL that one superframe alone does not change, a RAN that one SACCH alone does not change, LICH coasting, symbol errors, a header sync with an error, encrypted, 9600 bit/s |
| `tests/host/nxdnScrambleTest.c` | the complete TS 1-D v1.3 scramble vectors for EHR voice (7.2.1.1) and UDCH user data (7.2.2.1), plus FEC correction and invalid inputs |
| `tests/host/nxdnAesVectorTest.c` | published AES-256 IV, EHR voice and UDCH vectors, the IV reservation jump, and the reverse seed step |
| `tests/host/nxdnEngineTest.c` | two engines on made-up providers at both rates: a call heard with its fields and voice in order, an encoder stall covered by silence, no underruns, late entry, group and individual squelch, a squelch change mid-call, an abort, another RAN, RAN 0, an encrypted call; a call through a modeled discriminator tap and the soft modem at both rates, with the 3.4 pulse and the HR_C6000's, behind a high-pass and with a 2 kHz tone on the tap, eight calls per noise level, false syncs in noise and in random data; on a made-up modem (7.1): a call from decoded frames played and ended, another RAN, another group, a lost signal, late entry from a SACCH VCALL, a transmission refused before the modem is ready, the VCALL and TX_REL it gets, a cipher refused |
| `tests/host/radioCoreTest.c` (`radioCoreTestNxdn`, `radioCoreTestP25Nxdn`) | the radio core against an NXDN engine on a fake provider: a call heard, its voice in order to the vocoder, another RAN, group squelch; PTT heard by the far engine with the settings, settings sent mid-transmission, 4800 bit/s, a TX-only and an RX-only fit, no fit, the time-out; the mode by request, the debug link and the VFO saved; P25 and NXDN in turn in the same memory; a zone scan over a stored NXDN channel: a stop with nothing on air, held on a late entry to its group, not on another group or RAN, never a stop at a rate the provider can't receive (`test_nxdn_scan`); dual watch with it as B: a hold on its group's call, not on another group, refused at such a rate, and with P25 on A one engine at a time (`test_nxdn_dual`) |
| `tests/host/uiFlowTest.c` | the mode tile's order, the home screen in NXDN, the FM-only tiles |
| `tests/hil/test_nxdn.py` | on the radio: the mode switch, the settings, a stored channel written over CPS; opt-in, an over decoded off air by the SDR bench's 4FSK receiver and `nxdntool` (one HR_C6000 radio: 9600 bit/s 78 frames, outer deviation 2399 Hz; 4800 bit/s 40 frames, 1012 Hz; no CRC failure), a stored channel that transmits keyed and decoded the same way with the channel's RAN, unit and group (`test_nxdn_stored_channel_tx`), a call the bench plays received (`test_nxdn_rx_from_bench`), and one whose voice frames are a speech recording's, decoded by the vocoder: every frame into the voice path, none silent, bad or lost, the decoded PCM peaking as speech does (`test_nxdn_rx_speech`, the speech of `tests/data/voice`; on a board with a speaker FIFO also its chunks, gaps and refused blocks), and a zone scan or dual watch that holds on a stored NXDN channel when the bench calls there (`test_nxdn_scan_from_bench`, with `--allow-codeplug-write`; not yet run on a radio). They skip where the fit has no RX. Nothing measures the sound at the speaker itself |
| `tests/hil/test_nxdn_count.py` (no radio) | what the off-air tests count, on calls decoded on the host: static after the call that decodes as frames, one and two failures in the call, a damaged header, a lost end frame |
| `tests/hil/test_nxdn.py` (`test_nxdn_aes_missing_key_refuses_ptt`) | verifies that the radio refuses PTT when the NXDN AES traffic key is missing |
| `tools/bench/nxdntool.py selftest` | the bench tool (below) both ways at both rates, with bit errors and through the soft modem, from bench receiver records, the summary line |

The soft modem test (8 kHz tap, 2000 counts per kHz, so the outer level is 2100 counts and the step between levels
1400): every call whole up to 400 counts of noise; at 500 and 600 two calls in eight miss their header and
are joined late; every call is still found at 800. The HR_C6000's own pulse gives every call whole up to 300. With a
2 kHz tone of 370 Hz deviation on the tap both pulses still give every call whole at 400 and find every call at 800.
Another noise sequence moves these limits by a step or two of 100 counts. The voice bits there are raw channel bits:
their own FEC is the vocoder's.

`tools/bench/nxdntool.py` (built from `tools/bench/nxdn/`) runs the firmware's code on the host: `gen` writes a call as
symbols with an expect file, `mod` turns symbols into discriminator samples, `decode` and `disc` read them back
through the framer (and the soft modem) and compare. `decode` reads what `p25tool.py decode` reads: a dibit file, the
bench receiver's records (`--records`) or `rfoundry_debug.py air rx` records (`--air-jsonl`), and ends with a summary:
RAN, source, destination, call type, frames, voice frames, CRC failures. The receiver takes some static for frames, so
the summary also gives the frames and failures inside the call, where each of those failures is, and whether the call's
release was heard; the off-air tests check these. Voice is made-up patterns, or with
`gen --voice-file FILE` the 72-bit frames of a recording as they came off the air (9 bytes each): the tool never looks
inside a voice frame.

An over checked off air: the radio in NXDN on a test frequency, the SDR bench's 4FSK receiver on it (2400 baud at
4800 bit/s, 4800 baud at 9600 bit/s, root raised cosine, the FSW `CDF59` as a 10-symbol sync), its symbols through
`nxdntool.py decode --records` (`test_nxdn_tx_off_air`).

## 9. Unconfirmed

Facts the frame format and channel coding documents leave open, and what the code assumes. The frame codec checks
its CRC and frame whitening against the clauses. The NXDN Scrambler uses the published vectors in section 8.

| Item | Assumed | Where |
|---|---|---|
| Scrambler: is the first output bit the register's state before or after the first shift | before: the sequence starts `0 1 1 1 0 0 1 0 0` | 4.6 |
| CRC register form (the bit order of the remainder on air) | highest register bit first, as figure 4.5-10 draws it | 4.5.3, 4.5.4 |
| Encoder start state | zero | 4.5.3 |
| What a 9600 bit/s call's FACCH1 frames carry | the VCALL again | TS 1-B 4.1.2.1 |
| The receive filter | the soft modem ([air-interface.md](air-interface.md) 6) filters with root raised cosine times the inverse shaper, fitted for the 3.4 pulse; at 9600 bit/s behind a board's table (`rx_eq`) it keeps a short integrate and dump. A transmitter with root raised cosine alone (the 3.4 shaper left out) leaves the filter about 17% of a level of interference (rms), against 8% for a short integrate and dump. In simulation at 2400 symbols/s, comparing the two filters, this one takes about 2 dB more noise on the 3.4 pulse and about 1 dB less on the HR_C6000's own | 3.4, 3.5 |
| A 6.25 kHz channel | radios set 12.5 kHz; whether a board's filter can do 6.25 is per board | table 2.3-1 |
| A short sync | one wrong symbol in a header's FSW makes the framer miss the header (10 symbols, the fit's limit); the call is joined late at the next superframe | 5.3.1.2 |
| Unit ID range | 1 to 65519 (the top IDs are special) | TS 1-B |
| A board's transmit pulse | the provider's shaping at the profile's symbol rate and deviation, as its fit reports (`AIR_FIT_SHAPE_APPROX`, `AIR_FIT_DEV_APPROX`); whether a receiver of another make takes it is untested | 3.4, 3.5 |
| Voice on air | the VCH bit order is settled against 7.2.1 (5); [manual on-air scrambler interoperability checked](../feature-matrix.md) | 7.2 |

## 10. Not written

Changing an NXDN channel's squelch on the radio, 9600 bit/s full rate, data (UDCH, short data), trunking (RCCH), status and other supplementary messages,
DES encryption, a transmit filter in a provider.
