<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# dPMR

dPMR peer to peer voice (ETSI TS 102 490: 6.25 kHz FDMA, 4-level FSK at 4800 bit/s; channel code numbers and the
general channel code rule from TS 102 658), on the air interface ([air-interface.md](air-interface.md)). Switch:
`CONFIG_DPMR`, which needs `CONFIG_NXDN`: it runs on NXDN's memory and voice path
([build-config.md](../build-config.md)). Which radios carry it: [feature-matrix.md](../feature-matrix.md). Clause
numbers below are TS 102 490's unless they name TS 102 658.

State:

| Part | State |
|---|---|
| Frame codec: frame syncs, channel codes, CRCs, Hamming code, interleaver, scrambler, control channel, header and end information, dialed numbers (1, 2) | written, host tested against the standard's tables rebuilt in the test; the standard gives no worked frames (9) |
| Receive, the call layer, the engine (3, 4, 7) | written, host tested |
| Voice (5) | through the DMR side's voice path to the vocoder the board hosts, or to a baseband that plays the voice itself; host tested with made-up frames. Whether a dPMR radio's vocoder frames are the DMR vocoder's bit for bit is unconfirmed (9) |
| The radio core: mode, settings, PTT, debug link, home screen (6) | written, host tested |
| Codeplug channels, the site's Codeplug Editor ([dpmr-codeplug.md](dpmr-codeplug.md)) | written, host tested |
| Channel editor on the radio | written, host tested: channel code, addressing, Common ID or called number, own number, squelch ([ui.md](ui.md) 2.1) |
| Dual watch | a stored dPMR channel on either side, the receiver alternating onto it: a call that plays holds, one for another address or code doesn't. Host tested, not checked on a radio |
| Scan | through the probe the air modes share ([nxdn.md](nxdn.md) 6.4): a carrier probes for a call of the channel code, one that plays holds, a late entry waits for its addresses. A board that can't receive dPMR leaves the channel out. Host tested, not checked on a radio |
| On air | voice calls between RadioFoundry radios have been made. `tests/hil/test_dpmr.py` holds the bench checks: an over decoded off air by the SDR bench, a call from the bench's transmitter received. No call with a dPMR radio of another make has been tried (9) |
| Data, status and short data messages, slow user data, appended data, acknowledgements, packet data (FS4), Tier 2, encryption | not written (10) |

## 1. On air

| Item | Value | Clause |
|---|---|---|
| Modulation | 4-level FSK, 2400 symbols/s; dibit 01 +1050 Hz, 00 +350 Hz, 10 -350 Hz, 11 -1050 Hz | 12.2.2 |
| Pulse | root raised cosine, roll-off 0.2; the profile also asks for the sin(x)/x shaper NXDN has (9) | 12.2.2 |
| Channel | 6.25 kHz; radios set their narrowest filter, 12.5 kHz (9) | |
| Payload frame | 384 bits, 80 ms: 24 bits of FS2 or the channel code, 72 bits of control channel, four 72-bit voice frames | 4.2.2 |
| Superframe | four payload frames, 320 ms: frames 1 and 3 open with FS2, frames 2 and 4 with the channel code | 4.2.3 |
| Header frame | a preamble of at least 72 bits (`5F` repeated), FS1 (48 bits), header information 0 (120 bits), the channel code (24), header information 1 (120) | 4.2.4 |
| End frame | FS3 (24 bits), the end information twice (36 bits each) | 4.2.5 |
| FS1 | `57 FF 5F 75 D5 77` | 6.1.1 |
| FS2 | `5F F7 7D` | 6.1.2 |
| FS3 | `7D DF F5` | 6.1.3 |
| FS4 | `FD 55 F5 DF 7F DD`: a packet data header's, not looked for | 6.1.4 |
| Channel code | 12 bits, each sent as two (0 as `01`, 1 as `11`): outer symbols only, like the frame syncs. 64 codes ([dpmr-codeplug.md](dpmr-codeplug.md) 2.1) | 6.1.5 |

A transmission is the header frame, whole superframes, the end frame. This side sends a 72-bit preamble, the
header, the superframes PTT lasts (the one in hand filled with silence frames at the release), the end frame. A
superframe with nothing on air yet at the release is not sent.

## 2. Fields and FEC (`core/dpmr/dpmr_frame.c`)

| Field | Bits | CRC | Coding | Clause |
|---|---|---|---|---|
| Control channel | 41: frame number (2), 12 bits of an ID, communication mode (3), version (2), format (2), 2 bits sent as 0 (emergency priority and a reserved bit), slow data (18) | 7 bits, x^7 + x^3 + 1 | six Hamming (12,8) words, interleaved 12 × 6, scrambled | 5.1, 7.6 |
| Header information | 72: header type (4), called ID (24), own ID (24), mode (3), version (2), format (2), 2 bits sent as 0, call information (11) | 8 bits, x^8 + x^2 + x + 1 | ten words, interleaved 12 × 10, scrambled | 5.2, 7.7 |
| End information | 17: end type (2), acknowledgement request (2), transmit wait (4), status (5), reserved (4) | 7 bits | three words, not interleaved; sent twice, each copy scrambled from the scrambler's start | 5.3, 7.8 |
| Voice | 4 × 72 | the vocoder's | as the vocoder gives it, not scrambled | figure 6 |

The control channel fields of a superframe's four frames carry the called ID's upper and lower half, then the own
ID's upper and lower half.

| Item | Value | Clause |
|---|---|---|
| CRC | the data's bits first to last through a register that starts at zero; the register follows the data, highest bit first (9) | 7.2 |
| Hamming (12,8) | shortened from (15,11), generator x^4 + x + 1; corrects one bit a word | 7.3 |
| Interleaver | the code words written into the columns of a matrix of 12 rows, read by rows | 7.5 |
| Scrambler | x^9 + x^5 + 1, all ones at the start of each coded block | 7.4 |
| What this side sends | mode voice, format peer to peer, version 0, emergency 0, slow data 0, call information 0, header type "communication start"; end type normal, no acknowledgement asked, wait 0 | |

## 3. Receive (`core/dpmr/dpmr_rx.c`)

The framer's table has three patterns: the header's, FS2 and FS3. A pattern is only where a unit may start: the head
hook takes it when the field behind it reads.

| Pattern | Symbols | Errors taken | Unit |
|---|---|---|---|
| The header's | the preamble's last 8 symbols and FS1's first 12 | 1 | the header from FS1: FS1, both header information blocks, the channel code |
| FS2 | 12 | 1 | two payload frames: the one FS2 opens and the next, which opens with the channel code and has no sync |
| FS3 | 12 | 1 | the end frame, when one of its two copies reads |

- FS1's second half is not part of the pattern. The soft modem takes its timing from the fit of a whole pattern,
  and with this pulse all 24 symbols fitted at the limit: one header in eight was missed at a noise level that
  loses no frame after it. The preamble's tail makes the pattern 20 symbols, long enough that payload and noise
  don't match it, which a baseband that sets its symbol timing from a transmission's opening pattern needs
  ([modem-sct.md](modem-sct.md) 8.2).
- A pair whose FS2 was missed is placed by counting from the pair before, once (`COAST_PAIRS`); after that the
  signal is given up until the next FS2.
- A frame is taken into a call only with the receiver's channel code: the header's, or the code at the start of a
  pair's second frame (two symbols may differ). Frames of another code count in `cc_rejects`.
- A pair's first frame carries no code, so a call takes it on the strength of the header or the pair before.

## 4. The call layer (`core/dpmr/dpmr_call.c`)

| Event | What happens |
|---|---|
| A header with our channel code, one of its two information blocks reading | the call starts with its addresses, mode and format |
| A payload frame with our channel code and no call | late entry: the call starts without addresses; the voice is held (`voice_held`) until a superframe's four control channel fields have given both |
| Addresses in a superframe that differ from the call's | taken when the next superframe says the same: a field has only a 7-bit CRC |
| A second frame with another channel code, during a call | the frame is not played and counts in `cc_rejects`; nothing more is played until our code reads again. Two such pairs in a row end the call (one can be noise). A station that takes over without a header is heard for one frame (80 ms) before its code arrives |
| A control channel field that fails | its frame's voice is still handed on within a call |
| A mode other than voice, voice with slow data or voice with appended data | the call is shown, its payload not handed on (`voice_held`) |
| An end frame, the signal lost | the call ends |

Transmit (`dpmr_call_tx_*`) builds one frame at a time and releases its symbols as the voice frames fill it, so the
air queue never waits for a whole frame.

## 5. Voice

A voice frame is 72 bits, 20 ms, four to a payload frame: the vocoder's 49 bits with its own FEC, 3600 bit/s
(9.1.1 names the vocoder class; the frame's inside is not in TS 102 490). The engine moves it unchanged between the
air and the DMR side's voice path, as NXDN's ([nxdn.md](nxdn.md) 5): `rx_voice` hands each frame to the path's sink
and `tx_voice` takes the next from its source, to `hal_vocoder_t` where the board hosts the vocoder, or to the
modem's play and record hooks where the baseband plays the voice (`CAP_MODEM_VOICE`, [modem-sct.md](modem-sct.md)
7.1, 7.2). Silence is the DMR side's silence frame. Nothing in the tree encodes or decodes dPMR speech: the engine,
the tests and `dpmrtool` move made-up frames or a recording's.

## 6. The radio core (`core/radio/radio_dpmr.c`)

`RADIO_MODE_DPMR` runs the engine on the board's air interface with the board in its digital mode and the DMR stack
stopped, as NXDN does ([nxdn.md](nxdn.md) 6), in the memory NXDN's engine uses (one engine runs at a time).

| State | Engine | PTT |
|---|---|---|
| dPMR, the provider's fit has TX | running | keys: preamble, header, voice, end frame |
| dPMR, the fit has TX only | running, nothing is received | keys |
| dPMR, the fit has RX only | running, receive only | refused, `TXDENY_AIR_NO_TX` |
| dPMR, the fit has neither | not started (`dpmr.begin_fails`) | refused, `TXDENY_REFUSED` |
| No codec on a board that needs one | running | refused, `TXDENY_NO_CODEC` |
| Leaving dPMR, a retune | stopped, started again on the new frequency | |

Selecting it: the VFO's mode tile (FM, DMR, P25, NXDN, YSF, dPMR in turn, each where the board runs it,
`radio_dpmr_fits`); a channel of kind 7 ([dpmr-codeplug.md](dpmr-codeplug.md)); a temporary mode change (debug link
op 31, mode 5, `rfoundry_debug.py radio mode dpmr`), which Save to channel stores as one. Refused in the listen-only
bands, and where the board's air interface carries no dPMR.

### 6.1 Per kind of board

| Board | Transmit | Receive | Voice |
|---|---|---|---|
| One whose baseband slices the symbols itself ([modem-sct.md](modem-sct.md) 8.2) | the board's sample-tap provider | the baseband's symbol ring at 2400 symbols/s, as NXDN at 4800 bit/s | the baseband's vocoder through the play and record hooks |
| One whose modem chip sends 4-level FSK at 4800 symbols/s only | the modem at twice the symbol rate, as NXDN at 4800 bit/s (`AIR_FIT_RATE_DOUBLED`) | the soft modem on the receive tap | the vocoder the board hosts (the merged codec) |

Which radio is which: [feature-matrix.md](../feature-matrix.md). What has been tried on air is in the table above.

The soft modem runs its matched receive filter for this profile, the one NXDN has
([nxdn.md](nxdn.md) 9, "The receive filter"): root raised cosine times the inverse shaper at 2400 symbols/s, after the
tap's high-pass compensation and the board's table where it gives one.

### 6.2 Settings

RAM only, one set for the VFO and for a channel made dPMR for now (`radio_req_dpmr_settings`, debug link op 47,
`rfoundry_debug.py radio dpmr`): the nine bytes of a channel's block. A stored dPMR channel runs on its own block.
The debug link view shows the RAM set and what is in force (`dpmr.run.*`).

| Setting | Values | Default | Notes |
|---|---|---|---|
| Addressing | a Common ID (initial), 24-bit addresses (configured) | Common ID | 8.1, 8.2 |
| Channel code | 0 to 63, or from the frequency | from the frequency | [dpmr-codeplug.md](dpmr-codeplug.md) 2.1; the only code received |
| Common ID | 1 to 254, 255 all | 1 | what is sent as called and own address, and whose calls play |
| Called ID | a 24-bit address, 0 every station | every station | what PTT calls |
| Own ID | a 24-bit address, 0 the radio's | the radio's | the radio-wide record, else from the DMR ID ([dpmr-codeplug.md](dpmr-codeplug.md) 1) |
| Squelch | by address, or every call of the channel code | by address | [dpmr-codeplug.md](dpmr-codeplug.md) 2.2 |

Settings sent while transmitting take effect when the transmission ends.

### 6.3 What it shows

| Where | What |
|---|---|
| Home screen | "dPMR", what PTT calls on the talk line ("CID 7", a dialed number, "All"), the power and "CC n" in the chips; a call heard: who calls whom ("1234567 > 7654321", "CID 7"), or "Other ID: not played"; an address that is no dialed number in hex |
| Channel editor | Ch code (Auto n, 0 to 63), Addressing (Common ID, 24-bit), Common ID or Call ID, Own ID (24-bit addressing only), Squelch (By ID, Ch code). A number is typed as seven digits; one with a `*` comes from the Codeplug Editor |
| Debug link | the `dpmr` view section ([debuglink.md](debuglink.md) 3.7) |

## 7. The engine (`core/dpmr/dpmr_engine.c`)

`dpmr_engine` is dPMR on a channel: the call layer on an air interface session, on the shared voice-call code of
`core/air/air_voice.c`, as `nxdn_engine` ([nxdn.md](nxdn.md) 7). A call that is not played is still tracked: the
view says a call is on the channel, from whom and to whom. Nothing plays before the addresses are in.
`dpmr_engine_set` changes the channel code, addresses and squelch while running.

Transmit: prepare (the header queued), the radio core keys, go, voice pulled as the queue drains (a frame not ready
goes as silence, `tx_filler`), stop (the superframe on air filled, the end frame), `AIR_TX_DONE`, clear.

## 8. Tests

| Test | Covers |
|---|---|
| `tests/host/dpmrTest.c` | the frame syncs bit for bit against 6.1 and their distance from each other and the preamble, the 64 channel codes against a second copy of the table and the frequency rule, the Hamming code against its generator matrix and every single-bit error, the CRCs, the scrambler against its register, the interleaver, each field's round trip through bit errors, dialed numbers; calls through the framer: a header, late entry, another channel code, a lost FS2, a lost control channel field, addresses that change, an end frame |
| `tests/host/dpmrEngineTest.c` | two engines on made-up providers: a call heard with its fields and voice in order, an encoder stall covered by silence, no underruns, late entry, squelch by address in both addressing forms, all call, a change mid-call, an abort, another channel code; calls through a modeled discriminator tap and the soft modem, eight per noise level, at an 8 kHz tap and behind a tap's high-pass |
| `tests/host/dpmrCodeplugTest.c` | the channel block and the radio-wide record against `tests/vectors/channel-modes.txt` (the site's tests read the same vectors), a channel loaded from its tag, the own ID's fallbacks, what a channel puts on air, saving |
| `tests/host/radioCoreTest.c` (`radioCoreTestDpmr`, `radioCoreTestDpmrModemVoice`) | the radio core against a dPMR engine on a fake provider: a call heard, its voice in order to the vocoder, squelch; PTT heard by the far engine with the settings, a TX-only and an RX-only fit, no fit; the mode by request, the debug link and its view, a stored channel; with a modem that plays the voice, the frames to and from its hooks |
| `tests/host/uiFlowTest.c` | the mode tile's order, the home screen in dPMR in both addressing forms, a call heard and one not played, the channel editor's rows and typed numbers, saving, the FM-only tiles |
| `site/tests/modes.test.mjs` | the Codeplug Editor's block codec against the shared vectors, dialed numbers both ways |
| `tests/hil/test_dpmr.py` | on the radio: the mode switch, the settings; opt-in, an over decoded off air and a call received from the bench (below). `test_dpmrtool_selftest` needs no radio |
| `tools/bench/dpmrtool.py selftest` | the bench tool both ways, with bit errors, late entry, another channel code, speech frames, through the soft modem at two tap rates with the fitted level, twice and half the deviation refused |

The soft modem test (8 kHz tap, 2000 counts per kHz: the outer level is 2100 counts, the step between levels 1400):
every call whole up to 500 counts of noise, every call found up to 600; behind an 80 Hz tap high-pass, whole up to 400
and found up to 500. The voice bits there are raw channel bits: their own FEC is the vocoder's. The test also checks
that the profile gets the receive filter.

`tools/bench/dpmrtool.py` (built from `tools/bench/dpmr/`) runs the firmware's code on the host: `gen` writes a call
as symbols, `mod` turns symbols into discriminator samples, `decode` and `disc` read them back through the framer
(and the soft modem) and end with a summary: the addresses, the header's channel code, frames, voice frames, fields
that failed, end frames. `disc` also gives the outer level the soft modem fitted at the syncs, which reads as the
deviation for the profile's pulse.

An over checked off air (`test_dpmr_tx_off_air`): the radio in dPMR on a test frequency, the SDR bench's FM
discriminator recording, the samples through `dpmrtool.py disc`. The soft modem locks only at 2400 symbols/s and
to levels within about a quarter of 1050 Hz, so a decode checks the symbol rate, the deviation's range, the three
patterns (the summary counts each), the channel code and both addresses. With an SDR alone, the same works from
any FM discriminator recording at 8 kHz or more: `dpmrtool.py disc IN.raw --rate HZ --full HZ --cc N`.

## 9. Unconfirmed

No other maker's dPMR radio and no reference decoder has seen these frames, and TS 102 490 has no worked example of a coded
field. What the code assumes:

| Item | Assumed | Where |
|---|---|---|
| CRC register form | starts at zero, the data's first bit first, the remainder sent highest bit first | 7.2 |
| Scrambler alignment | the first output bit is the register's last stage before the first shift; it restarts at each coded block, and at each copy of the end information | 7.4, 7.8 |
| Interleaver direction | code words down the columns, sent by rows | 7.5 |
| The pulse | the provider's shaping at the profile's symbol rate and deviation, with NXDN's sin(x)/x shaper asked for. The standard gives the receive filter as H(f) times πfT / sin(πfT); that pair is free of intersymbol interference only with the shaper on the transmit side, so a receiver built to it expects the shaper. Whether every make follows it is unknown: `dpmrtool mod --no-shaper` models a transmitter with root raised cosine alone, and the soft modem takes both | 12.2.2.2 |
| The vocoder frame | the DMR vocoder's 72-bit frame bit for bit (AMBE+2 at 3600 bit/s with FEC), in the vocoder's own order within the 72 bits. A radio whose voice is garbled while its addresses read points here | 9.1.1 |
| Own ID with a Common ID | the Common ID's address, as the called ID | 8.1.1.2 |
| Communication format | peer to peer on every call; "call all" is received and shown, never sent | 5.8 |
| A 6.25 kHz channel | radios set 12.5 kHz: the receive filter is twice as wide as the channel, so a neighbor 6.25 kHz away gets in | |
| Channel code 0 and "any code" | no receive-any setting: a receiver takes its own code only | 6.1.5 |
| Wildcard talkgroups | compared as whole addresses ([dpmr-codeplug.md](dpmr-codeplug.md) 2.2) | A.2.1.1.6 |
| Receive on a baseband's symbol ring | voice calls have worked between a radio that receives through the ring and one other radio. Whether its timing holds over a long call, whose only repeated pattern is the 12-symbol FS2, has not been tested | [modem-sct.md](modem-sct.md) 8.2 |
| Transmit through a modem chip at twice the rate | the modem sends 2400 symbols/s at twice the rate with each symbol doubled, as for NXDN at 4800 bit/s, so the pulse is the chip's (`AIR_FIT_SHAPE_APPROX`). The level is as accurate as the board's DMR calibration ([modem-hrc6000.md](modem-hrc6000.md) 10.5): on two HR_C6000 radios of one model whose outer deviation was within about 3 % of the profile's (one sending dPMR, both NXDN at 4800 bit/s, the same waveform), it was measured off air. A standard receiver is modeled, not measured, to need about 2 dB more signal, and a neighbor 6.25 kHz away to get more power than EN 303 405 allows. No receiver of another make has heard it | [air-interface.md](air-interface.md), [modem-hrc6000.md](modem-hrc6000.md) 10.5 |

## 10. Not written

Emergency priority and other call information, status and short data messages, slow user data, data modes and packet data, acknowledgements and the
transmit wait, the BS-related formats of TS 102 658 (Tier 2), encryption, a receive-any channel code, `*` typed on
the radio, a talkgroup wildcard match.
