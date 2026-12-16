<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# D-STAR DV clean-room protocol specification

| Field | Value |
|---|---|
| Status | Clean-room specification, feasibility stage. The resident signature detector is specified here; the full D-STAR engine, voice path and mode pack are not yet written. No claim of on-air validation is made. |
| Scope | JARL D-STAR Digital Voice (DV) air interface at 4800 bit/s: GMSK physical layer, radio header, 20 ms voice/slow-data frames, resynchronisation, termination, and the RT-4D resident detector with its optional mode-pack boundary. |
| Out of scope | D-STAR DD (128 kbit/s, 23 cm), repeater/gateway/IP networking, callsign routing, DVSI binary integration, and transmission from the bench radio. |
| Target | Radtel RT-4D: AT32F423 host MCU, BK4819 RF transceiver, HF6853 DMR baseband with the RadioFoundry calibration RX/TX cave patch. |
| RF policy | **Receive-first.** The bench radio must not transmit D-STAR RF as part of this work. No PTT path, TX waveform or RF emission is enabled by this specification. |
| Trademark | D-STAR is a registered trademark of Icom Incorporated. RadioFoundry is not affiliated with or endorsed by Icom. |

## 1. Provenance

Protocol facts below are tagged with the source keys in this table. JARL documents are the normative reference for air-interface facts. Secondary sources are used only to cross-check or to identify constants that JARL does not state numerically.

| Key | Source, version/date, URL | Terms and role | Facts taken from it |
|---|---|---|---|
| J7 | JARL, *Digitalization Technology Standard for Amateur Radio: D-STAR*, Ver. 7.0, May 2025, 106 pp. <https://www.jarl.org/English/7_dstar/STD7_0_E.pdf> | JARL copyright; public standard used as reference only. | §3.1.2: GMSK/QPSK/4-level FSK, 4.8 kbit/s, AMBE-2020 2.4 kbit/s + FEC 3.6 kbit/s, occupied bandwidth ≤6 kHz. §4.1.1–4.1.3: header, voice/data frames, resync, termination. Ap1.3–Ap1.5: scrambling, LSB-first octet order, GMSK sign convention. Ap2.1–Ap2.2: rate-1/2 convolutional code, 660-bit interleaver. |
| J-old | JARL, *D-STAR System Technical Requirements for the Wireless System*, older English edition (undated in the text), <https://www.jarl.com/d-star/shogen.pdf>; ARRL-hosted copy: <https://www.arrl.org/files/file/D-STAR.pdf> | JARL document; ARRL copy used only as a convenience mirror. | Cross-check of 64-bit bit sync, 15-bit frame sync, 660-bit error-correction span, 20 ms / 72-bit voice / 24-bit data frames, 10-bit + two 7-bit resync sequence and 48-bit termination. |
| MARC | MARC, *D-STAR Radio Frame Structure Notes* (club presentation), 7 Jan 2015, <https://www.marcclub.org/mweb/doc/MARC_D-STAR_Pres_01072015c.pdf> | Secondary public overview; not normative. | Cross-check of 6.25 kHz channel convention, variable-length preamble (may exceed 64 bits), resync at frame 1 and every 21st frame, 32-bit + 16-bit terminating flag. |
| UT | Utah VHF Society, *Using conventional analog test gear to evaluate D-Star system performance* and *Analysis and recommendations of channel spacing for D-Star*, <https://utahvhfs.org/dstar_testing.html>, <https://utahvhfs.org/dstar_channel_spacing.html> | Secondary public measurements/overview; not normative. | ±1.2 kHz peak deviation / 2400 Hz total shift (h = 0.5), BT = 0.5 observed in an IC-91AD modulator, flat discriminator audio without de-emphasis, 50 Hz frame-rate component, 6.25 kHz spacing as a common convention rather than a mandatory raster. |
| RF | RadioFoundry MIT project notes/code: [`rt4d-hf6853-patch.md`](../rt4d-hf6853-patch.md), [`rt4d-vfo-auto.md`](../rt4d-vfo-auto.md), `boards/rt4d/vfo_detect.c/.h`, `boards/rt4d/vfo_auto.c/.h` | Project's own MIT material. | HF6853 calibration stream format, hard-dibit sign extraction, detector register/lock/resync constants, `vfo_auto` state and event names. Not a source of D-STAR protocol facts. |

**Clean-room statement for this document.** This specification was authored in a dedicated session using only the JARL documents and secondary overviews listed above, plus RadioFoundry's own MIT notes. The GPL-3.0-or-later `DM32-nxdn-p25-Lyra` tree, MMDVM/MMDVMHost, DSDcc, OP25 and other third-party D-STAR implementations were **not opened, searched, or used** to author it. No code, tables, identifiers or comments were copied from them. Search results mentioning third-party projects were not used as sources. mbelib was not consulted for protocol facts; it is named only in §6 as a packaging/licensing candidate. Project-wide provenance, including earlier exposure recorded in [README.md](README.md), remains as stated there.

## 2. Clean-room and implementation rules

1. **Implement from this written specification.** Source code must be written from the facts and interfaces recorded here (and in JARL/Ap2 tables transcribed as protocol data), not from a GPL or other third-party implementation.
2. **Keep certainty levels visible.** A fact marked *normative* comes from JARL. A fact marked *working* is a secondary cross-check awaiting capture or JARL confirmation. Items listed in §7 are gates, not settled behaviour.
3. **No vendor codec binary.** No DVSI AMBE-2020 firmware, binary, library or extracted bitstream may enter the MIT tree. Voice is a separately reviewed component (§6).
4. **Keep codec modules separate.** Any mbelib-derived table or open AMBE2400 module must be a separately noticed component with verified provenance, license text and attribution, or be replaced by a clean-room implementation.
5. **No GPL code.** No GPL-licensed source, table, comment or derived work may enter this MIT repository or its release images.
6. **The bench radio stays receive-only.** Do not add a D-STAR PTT action, TX test mode or RF waveform path under this work. A future TX path needs its own safety and regulatory review.

## 3. Physical layer

| Item | Value used by this specification | Basis / status |
|---|---|---|
| Modulation | GMSK, two-level, 1 bit per symbol, constant envelope. JARL's transmitter clause also lists QPSK and 4-level FSK, but this specification covers GMSK DV only. | Normative, J7 §3.1.2; J-old §1.1.2. |
| Bit rate | 4800 bit/s = 4800 symbols/s (one bit per symbol). | Normative, J7 §3.1.2(4); J-old §1.1.2. |
| Occupied bandwidth | 6 kHz or less for DV transmitting equipment. | Normative, J7 §3.1.2(7); J-old §1.1.2. |
| Channel raster | Approximately 6.25 kHz is the common D-STAR tuning convention. It is not stated as a mandatory tuning raster in J7 and does not guarantee adjacent-channel rejection; secondary testing recommends wider spacing in practice. | Working/operational, UT. |
| Modulation index | h = 0.5, giving 2400 Hz total shift and nominally ±1200 Hz peak deviation at 4800 bit/s. | Working, UT. J7 does not state h numerically. |
| Gaussian shaping | BT ≈ 0.5. A secondary source reports BT = 0.5 for an IC-91AD modulator. Exact filter truncation, scaling and deviation calibration are not stated in J7 and are a capture gate. | Working, UT; confirm by capture/standard clarification. |
| Bit polarity | Transmitted logical `1` is a positive frequency deviation and `0` a negative deviation. | Normative, J7 Ap1.5. |
| Receive representation | Flat FM discriminator/baseband, not de-emphasised audio; the 50 Hz frame-rate component and low-frequency content must not be removed by a voice band-pass filter. A receiver or slicer may invert the discriminator polarity, so both polarities must be recognised. | Informative, UT; JARL polarity plus RT-4D polarity uncertainty. |

### 3.1 RT-4D baseband path

The RT-4D does not expose a flat discriminator jack, so this specification uses the patched HF6853 calibration RX stream. The HF6853 cave slices the newest complete 720-sample block of its 24 kSa/s discriminator ring (30 ms) at 4800 symbols/s (five 24 kSa/s samples per symbol) and sends 144 hard dibits per block as 36 packed bytes in a `D1 06` record [RF].

That slicer is a four-level (4FSK) slicer, so D-STAR is not in its symbol domain. However, the MSB of each dibit is the sign of the frequency deviation relative to the slicer centre. Taking that sign bit as a one-bit hard decision yields a 4800 bit/s two-level stream. The baseline resident detector uses only this sign bit and throws away the magnitude bit. It is therefore a signature detector on an existing stream, not a GMSK demodulator: there is no channel equaliser, no soft confidence and no separate symbol-clock recovery beyond what the HF6853 cave already provides.

## 4. Framing

### 4.1 Radio header opening

A transmission opens with an alternating bit-sync preamble, a 15-bit frame sync, and the coded radio header. JARL's standard preamble is 64 alternating bits (`1010...` for GMSK, sent left to right). Some transmitters send a longer alternating preamble before the frame sync [MARC, secondary]. The radio header is common to voice and data packets; Flag 1 distinguishes them.

| Field | Size | Encoding / value |
|---|---|---|
| Bit synchronisation | 64 bits standard | Repeated `1010` for GMSK, left to right. May be longer on air. |
| Frame synchronisation | 15 bits | `111011001010000` = `0x7650`, left to right. Bitwise inverse is `000100110101111` = `0x09AF`. |
| Flags | 3 octets = 24 bits | Flag 1 (8 bits), Flag 2 (8 bits), Flag 3 (8 bits). Flag 1 bit 7 is 1 for data and 0 for voice. |
| Repeater callsigns | 3 × 8 octets = 192 bits | Destination repeater, departure repeater, companion callsign; ASCII, space padded. |
| Own callsign 1 | 8 octets = 64 bits | ASCII, space padded. |
| Own callsign 2 | 4 octets = 32 bits | ASCII, space padded. |
| P_FCS | 2 octets = 16 bits | CRC-CCITT with G(x) = x¹⁶ + x¹² + x⁵ + 1. |
| Header information total | **328 bits** (41 octets) | Protected span Flag 1 through P_FCS. |

The protected header is convolutionally encoded: 328 information bits + 2 zero tail bits, rate 1/2, constraint length 3, generator `0x8408` as given by JARL, producing **660 coded bits**. Those 660 bits are interleaved over 24 bits using the 660-position matrix in J7 Ap2.2.

**Bit-count note.** JARL's "660 bits" label belongs to the coded/protected header block from Flag 1 through P_FCS, *not* to the complete over-the-air opening. Bit sync and frame sync are outside it. The nominal opening is therefore 64 + 15 + 660 = **739 bits** (153.96 ms at 4800 bit/s) before any extended preamble. Implementations must not treat 660 as including the 79 sync bits.

### 4.2 Voice and slow-data frames

| Item | Value | Basis |
|---|---|---|
| Frame period | 20 ms (4800 bits/s × 0.020 s = 96 bits). | J7 §4.1.2; J-old §2.1.2. |
| Voice field | 72 bits per 20 ms = 3600 bit/s: AMBE-2020 at 2400 bit/s with FEC, presented as 72 coded bits. | J7 §4.1.2(b); J-old. |
| Data field | 24 bits per 20 ms = 1200 bit/s: user slow data, or a resynchronisation signal in its place. | J7 §4.1.2(b)–(d). |
| Total | 96 bits per 20 ms = 4800 bit/s. | Arithmetic from the above. |

Voice-packet scrambling covers the radio header and data frames, excluding bit sync, frame sync, the resynchronisation signal and the final frame. The scrambler is S(x) = x⁷ + x⁴ + 1, initialised to all ones [J7 Ap1.3, J-old Ap1]. Header bits are not transmitted as a plain 41-byte block.

### 4.3 Resynchronisation

A 24-bit resynchronisation signal is inserted into the data field of the first frame and then every 21st frame (zero-based frame positions 0, 21, 42, ...). Its structure is a 10-bit alternating sequence followed by two copies of the 7-bit M-sequence `1101000`:

```
1010101010 1101000 1101000   =   101010101011010001101000   =   0xAAB468 (left-to-right bit order)
```

That gives a resync spacing of 21 frames × 96 bits = **2016 bits** = **420 ms**. It is unscrambled and replaces the 24-bit slow-data field for that frame [J7 §4.1.2(c)–(d), J-old §2.1.2(3)].

**Bit-order and polarity gate.** JARL sends octets LSB first (J7 Ap1.4). Applying that order to the publicly quoted slow-data bytes `0x55 0x2D 0x16` produces `10101010 10110100 01101000`, i.e. the same `0xAAB468` bit sequence. References nevertheless also quote the packed value `0x552D16` directly, and an inverted discriminator reverses every bit. The four candidate 24-bit words are therefore:

| Form | Value |
|---|---|
| JARL left-to-right bit sequence | `0xAAB468` |
| Bitwise inverse of `0xAAB468` | `0x554B97` |
| Packed byte-order/public form | `0x552D16` |
| Bitwise inverse of `0x552D16` | `0xAAD2E9` |

The specification does **not** declare one form to be the on-air word until capture validation (§7, G2). The resident detector tests all four and requires two hits at the expected spacing before refreshing; that is deliberately conservative.

### 4.4 Termination

The final frame carries the termination pattern: 32 alternating bit-sync bits, then 15 bits `000100110101111` (`0x09AF`), then a final `0` bit. The total is 48 bits (10 ms), and the pattern is not scrambled [J7 §4.1.2(h); J-old §2.1.2(6); MARC cross-check]. Note that `0x09AF` is the bitwise inverse of the normal 15-bit frame sync `0x7650`; a polarity-agnostic preamble+sync detector can therefore also match the termination tail. That is not a header and must not start a D-STAR call.

## 5. RT-4D resident detector and optional pack

### 5.1 Detection principle

A 47-bit signature fits in one register and adds negligible CPU and RAM to the existing calibration stream. The detector runs at 4800 symbols/s on the sign bit of each hard dibit and checks the last 47 sign bits at every symbol. The full standard preamble is 64 alternating bits; the detector matches only its final 32 alternating bits, which is sufficient to identify the GMSK preamble and keeps the register at 32 + 15 = 47 bits. A successful match locks immediately.

### 5.2 Resident detector requirements (`boards/rt4d/vfo_detect.c`)

| Requirement | Definition |
|---|---|
| Input | Packed hard dibits from the HF6853 4800 sym/s calibration stream: four symbols per byte, first symbol in bits 7–6. Rate must be 4800 sym/s, not the 2400 sym/s NXDN48 mode. |
| Hard decision | One bit per symbol from the dibit sign/MSB. Magnitude is discarded. Do not assume the sign-to-`1` mapping matches JARL's positive-deviation convention. |
| Preamble/sync register | 47-bit shift register (`gmsk_reg`), shifted once per symbol. |
| Lock signature | Exact 47-bit match of 32 preamble bits followed by 15 sync bits. All four polarity pairings are accepted: preamble `0xAAAAAAAA` or `0x55555555`, sync `0x7650` or `0x09AF`. |
| Lock rule | Lock on the first exact 47-bit signature while unlocked at 4800 sym/s; record lock time and emit a D-STAR lock event. No bit-error tolerance is used at lock. |
| Resync word set | 24-bit low window equal to `0xAAB468`, `0x554B97`, `0x552D16` or `0xAAD2E9`. |
| Hold refresh | First resync hit arms a candidate position. A subsequent hit at **2016 ± 8 bits** (`RT4D_VFO_DSTAR_RESYNC_BITS`, `RT4D_VFO_DSTAR_RESYNC_TOL`) refreshes the hold and emits a sync event. A hit outside tolerance replaces the candidate position; it does not refresh. |
| Hold and re-arm | `vfo_auto` holds the detection for 10 s by default after lock or after the last accepted refresh. Expiry re-arms acquisition and clears the detector. Manual retune resets immediately. |
| Not supported | Locking from a mid-transmission resync alone, GMSK equalisation, soft-decision confidence, header decoding and voice decoding are outside the resident detector. |

**Known false-prompt corner.** Because `0x09AF` is both the inverted frame sync and the 15-bit sync inside the termination pattern, the 47-bit signature can match at the end of a transmission. A valid header following the signature has not been checked at this stage. The optional engine must validate Flags, P_FCS and header framing before treating a prompt as a call; the UI prompt itself must be dismissible and must not key the transmitter.

### 5.3 Controller boundary (`vfo_auto`)

While `vfo_auto` is in `RT4D_VFO_AUTO_ACQUIRE`, a resident D-STAR lock does **not** load code, swap the RF mode or start a D-STAR decoder automatically. The controller instead:

1. enters state `RT4D_VFO_AUTO_DETECTED`;
2. mutes the analog FM receive path so digital noise is not sent to the speaker;
3. emits `RT4D_VFO_AUTO_EV_DETECT` with the D-STAR mode and current frequency for a UI prompt;
4. keeps the calibration stream running while it waits.

The full D-STAR engine lives in a compressed optional mode pack named `Radio/D-STAR`. It is loaded only after explicit user confirmation (OK). Declining, the prompt timing out, the 10 s hold expiring, or a manual retune returns to acquisition without loading or swapping anything. No automatic pack load or swap may occur during VFO acquisition. While a pack is active, its validated header/sync events may refresh the same hold; if the hold expires, `vfo_auto` returns to acquisition/FM and re-arms.

The pack is expected to contain: GMSK receive filtering/equalisation with slicing confidence, symbol-clock tracking, header deinterleaving and Viterbi/CRC checking, voice/slow-data demultiplexing, scrambling, the AMBE2400 voice module, and a minimal D-STAR screen (source callsign and receive state). Pack compression, storage, integrity checking and loader format are open items (§7).

### 5.4 Feasibility risks and fallback

- **Sign slicing is the main risk.** The HF6853 four-level slicer was designed for 4FSK levels and may have thresholds, hysteresis and timing offset that are not optimal for the approximately ±1.2 kHz, BT ≈ 0.5 GMSK waveform. Intersymbol interference, discriminator DC offset and carrier frequency error can bias the sign bit.
- **Fallback:** if live captures show that the sign bit from the 4FSK slicer is too unreliable, add a small dedicated two-level slicer/detector in the HF6853 cave: a band-limited or integrate-and-dump bit decision with its own centre threshold and symbol-clock tracking, emitting either sign bits or a matched 47-bit signature. That keeps the AT32 resident cost small while improving the decision point.
- **Full engine needs more than a sign bit.** The pack should use a proper GMSK receive path with timing recovery and equalisation/confidence metrics, because header FEC and voice quality cannot be built on the baseline one-bit slicer alone.
- **TX is a separate future project.** Generating the GMSK waveform requires a future HF6853 cave or audio-path feeder with Gaussian shaping, deviation calibration and a clean PTT/regulatory design. The bench radio remains receive-only for now.

## 6. Voice codec and licensing boundary

JARL specifies AMBE-2020 at 2400 bit/s with FEC, giving the 3600 bit/s voice stream carried in the 72-bit field; J7 also permits a compatible mode declared D-STAR-compatible in the AMBE specification. The codec itself is not specified in enough detail by the open JARL frame document to implement from scratch without a separate codec component.

| Path | Decision |
|---|---|
| DVSI AMBE-2020 binary/firmware | **Not allowed** in the MIT tree or release images. Do not extract, embed or link it. |
| Clean-room AMBE2400 | Permitted only if independently specified and reviewed; no codec source is provided or specified here. |
| Open fixed-point AMBE2400 with mbelib codebooks | Candidate for a future, separately noticed module. The project already carries host-tested 2400 bit/s MBE work (`docs/spec/mbe-2400.md`, `core/mbe/`) and records ISC attribution for mbelib 1.3.0 codebooks in `LICENSES/ISC.txt` and `core/mbe/THIRD_PARTY`. That work is **not enabled for D-STAR and is not cleared** as a D-STAR voice path by this specification. |
| Before any voice build | Verify the exact code and table versions, provenance, ISC notice retention and attribution in About/documentation, and review patent/standards licensing separately from the table copyright licence. Keep the module separately noticed or replace it with a clean-room implementation. |

No statement in this section constitutes legal clearance or a claim that an AMBE-compatible codec may be shipped.

## 7. Open questions and bench validation gates

| Gate | Question to settle | Evidence required before moving on |
|---|---|---|
| G1 — Live header capture | On real D-STAR DV transmitters, which preamble/sync polarity pairing appears, how long is the preamble, and does the 47-bit signature lock from the HF6853 sign stream? | Captures from at least two independent transmitters, decoded flag and P_FCS, lock-rate and false-lock count. |
| G2 — Resync word | Is the on-air word `0xAAB468`, `0x552D16`, or an inverse? Is bit order consistent with J7 Ap1.4? Is spacing 2016 bits, and is ±8 bits the right tolerance over several seconds? | Interval histogram over a long transmission and a recorded polarity/bit-order confirmation. |
| G3 — Sign-slicing quality | How reliable is the HF6853 4FSK slicer's sign bit for BT ≈ 0.5 GMSK at ±1.2 kHz over noise, fading, frequency offset and clock error? | BER/sign-error measurements versus SNR and offset; if inadequate, prototype the dedicated two-level slicer cave. |
| G4 — GMSK constants | Confirm h = 0.5, BT ≈ 0.5, filter truncation, deviation and spectrum. These are not numerically stated in J7. | Capture-derived eye/spectrum fit or JARL clarification; then freeze pack equaliser and future TX constants. |
| G5 — Terminator and late entry | Does the terminator trigger a false prompt? Should the resident detector ignore the `0x09AF` signature, or should only the pack reject it after header/CRC checking? Is mid-call late entry required? | Recorded terminator tests and a decision on late-entry support. |
| G6 — Pack loader | Define the compressed pack format, storage location (candidate: external SPI NOR), integrity check, RAM/flash overlap, power-loss recovery and no-swap rule. | Measured load time and memory map, corrupted-pack rejection, power-cut test. |
| G7 — AMBE2400 on AT32F423 | Can the chosen voice module decode (and later encode) in real time within the 20 ms frame on the 48 KB SRAM / application-flash budget? | Cycle count, worst-case stack, RAM/flash footprint, audio-continuity test on target. |
| G8 — UI and release review | Simplify the prompt to one clear D-STAR detection question with a safe cancel; confirm licence notices and that no TX path exists. | Usability check on the RT-4D and signed-off licence/provenance review. |

## 8. Licence and notice summary

- This specification and RadioFoundry's original implementation are MIT-licensed.
- JARL standards and the secondary pages remain the copyright of their respective authors. They are referenced, not redistributed; no substantial text is copied.
- No GPL code, GPL-derived table, vendor firmware or DVSI binary is included in the MIT tree or release images.
- Any open AMBE2400/mbelib-based voice module requires verified licence and attribution, a separate notice, and its own review. The mbelib name appears here only for that packaging and licensing discussion, not as a source of protocol facts, and the module is not cleared by this document.
- D-STAR is a registered trademark of Icom Incorporated; RadioFoundry is not affiliated with or endorsed by Icom.
