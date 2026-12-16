# RadioFoundry RT-4D clean-room D-STAR DV framing/header engine

<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

Portable C99 implementation of the D-STAR Digital Voice (DV) air-interface
framing, radio-header protection, scrambling and voice/slow-data
demultiplexing needed by the RadioFoundry RT-4D, plus a host-level DV
transmission bitstream builder for TX→RX loopback and future separately
reviewed work. The engine is deliberately narrow: receive turns a
hard-decision, polarity-normalised 4800 bit/s bitstream into a validated
41-octet radio header and a sequence of 96-bit DV frames carrying 72-bit voice
payloads plus 24-bit slow data; transmit builds the matching logical bitstream
(preamble, frame sync, coded/scrambled header, frames/resync and termination)
from structured header/frame data into caller-provided buffers. It does not
modulate or demodulate GMSK, does not contain a vocoder, does not produce audio
and has no PTT, RF waveform or hardware transmit path. Voice remains opaque
72-bit payloads in both directions.

D-STAR is a registered trademark of Icom Incorporated. RadioFoundry is not
affiliated with or endorsed by Icom.

## Files

| File | Purpose |
|---|---|
| `dstar.h` | Public API, protocol constants, structs and status codes, including TX builder types. |
| `dstar.c` | Engine implementation (no `malloc`, no static mutable state). |
| `test_dstar.c` | Host tests, including TX→RX loopback tests using the public builder and low-level synthetic vectors. |
| `Makefile` | `make test` builds with `cc -std=gnu99 -O2 -Wall -Wextra` and runs the tests; `make clean` removes build products. |
| `README.md` | This document. |

## Clean-room provenance

Protocol facts were taken from the public JARL D-STAR standards and the
RadioFoundry clean-room specification
[`docs/spec/clean-room/dstar.md`](../../docs/spec/clean-room/dstar.md):

- **J7** — JARL, *Digitalization Technology Standard for Amateur Radio:
  D-STAR*, Ver. 7.0, May 2025, <https://www.jarl.org/English/7_dstar/STD7_0_E.pdf>.
  Used for §4.1 framing, Ap1 scrambler (including the scrambler diagram),
  Ap1.4/Ap1.5 bit order and deviation sign, and Ap2 convolutional code and
  interleaver matrix.
- **J-old** — JARL, *D-STAR System Technical Requirements for the Wireless
  System* (ARRL mirror <https://www.arrl.org/files/file/D-STAR.pdf>). Used to
  cross-check frame sizes, resync/termination, Ap1 scrambling range, the
  encoder diagram (G1/G2) and Ap3 interleave directions.
- **JARL Ver. 6.0a and Ver. 4.3C** were consulted only to compare the same
  appendix figures and wording for Ap1.3; no new protocol facts were taken
  from them.
- An independent 2007 conference paper, *VHF Digital Voice Transceiver*
  (Moetronix), was read only to cross-check the prose interpretation that the
  72-bit voice field goes to the AMBE-2020 codec and that only the 24-bit data
  field is scrambled per frame. No code, tables or identifiers were taken
  from it.

The interleaver matrix and convolutional code were derived only from the JARL
pages listed above. The GPL-3.0-or-later `DM32-nxdn-p25-Lyra` tree,
MMDVM/MMDVMHost, DSDcc, OP25 and other third-party D-STAR implementations were
not opened, searched for code, or copied. Search-result snippets that pointed
at implementation repositories were not opened.

No DVSI binary, firmware or library is present, and no mbelib code or table is
included. The existing `core/mbe` module is neither included nor enabled; the
engine only exposes the 72-bit voice payload and header metadata for a future,
separately reviewed codec integration. All code in this directory is original
MIT-licensed work.

## Protocol facts implemented

| Fact | Implementation | Basis |
|---|---|---|
| 4800 bit/s DV, 20 ms frame = 96 bits = 72-bit voice + 24-bit data | `DSTAR_*` constants, frame parser | J7 §3.1.2, §4.1.2; J-old §2.1.2 |
| Bit sync: 64 alternating bits `1010...` left to right; longer preambles allowed | Acquisition accepts any ≥32 alternating bits before the frame sync, either phase | J7 §4.1.1(a); clean-room spec §4.1, MARC note on longer preambles |
| Frame sync: 15 bits `111011001010000` = `0x7650`; inverse `0x09AF` | `DSTAR_FRAMESYNC_WORD`, `DSTAR_FRAMESYNC_WORD_INV`; acquisition matches `0x7650` after configured polarity normalisation, rejects `0x09AF` | J7 §4.1.1(b) |
| Header information: 328 bits = 41 octets: Flag1, Flag2, Flag3; destination repeater (8), departure repeater (8), companion/UR (8), own call 1 (8), own call 2 (4); P_FCS (2) | `dstar_header`, `dstar_header_pack/unpack`; callsigns ASCII space padded and trimmed on decode; Flag1 bits exposed as `DSTAR_FLAG1_*` | J7 §4.1.1(c)–(k); J-old §2.1.1 |
| P_FCS: CRC-CCITT `G(x)=x^16+x^12+x^5+1` (`0x1021`; reflected `0x8408`), init `0xFFFF`, no final XOR, LSB-first octets, P_FCS low octet first | `dstar_pfcs_crc16`; check vector `"123456789"` → `0x6F91`; `dstar_header_unpack` returns `DSTAR_ERR_HEADER_CRC` on mismatch | Polynomial from J7 §4.1.1(k); init/reflection/byte-order convention is *working* (J7 does not state them numerically) |
| Protected header coded with rate 1/2, K=3, G1(D)=1+D+D² (odd), G2(D)=1+D² (even); registers zeroed; 328 info bits + 2 zero tail bits → 330 inputs → 660 coded bits | `dstar_conv_encode`, `dstar_viterbi_decode`, `dstar_header_encode_coded/decode_coded` | J7 Ap2.1–Ap2.2 and encoder diagram; J-old AP2 (G1/G2 explicitly); J7 quotes polynomial `0x8408` |
| 24-bit interleaver over 660 bits: 24 rows × 28 columns, cell (r,c) = `24*c+r` when `< 660`; rows 0–11 have 28 entries, rows 12–23 have 27 entries (660 total); transmit fills columns top-to-bottom then reads rows left-to-right | `dstar_interleave`, `dstar_deinterleave` (rule and provenance comment in `dstar.c`) | J7 Ver 7.0 Ap2.2 p.100 matrix; J-old AP3 directions |
| Scrambler `S(x)=x^7+x^4+1`, initial state all ones (`0x7F`), additive PN7 keystream; first 24 bits packed LSB-first are `0x70 0x4F 0x93` | `dstar_scrambler_*`, `dstar_slow_data_scramble` | J7 Ap1.1–Ap1.3 and diagram; J-old AP1 |
| Scrambling range: 660-bit coded header continuously scrambled after frame sync; each 24-bit slow-data field XORed with the first 24 PN7 bits, scrambler restarted per data field; resync field and final termination frame unscrambled; 72-bit voice payload passed through unchanged (opaque AMBE-2020 + FEC) | `dstar_header_encode_coded`, `rx_finish_frame`, `dstar_tx_build_transmission`; voice bytes packed LSB-first into `voice_bytes[9]` | J7 Ap1.3 figure/range, J-old AP1.3, clean-room spec §4.2; per-field reset and voice passthrough are *working* |
| Resync word: 10 alternating bits + two copies of 7-bit `1101000` = `101010101011010001101000` = `0xAAB468` left-to-right (bytes `0x55 0x2D 0x16` sent LSB-first); candidates `0x554B97`, `0x552D16`, `0xAAD2E9` | `DSTAR_RESYNC_WORD*`, `dstar_resync_classify*`; all four 24-bit values accepted by default as raw MSB-first 24-bit windows, configurable via `resync_accept_mask`; TX config selects any of the four forms | J7 §4.1.2(c)–(d); clean-room spec §4.3 |
| Resync replaces slow data in frame 0 and every 21st frame: spacing 21 × 96 = 2016 bits = 420 ms | `DSTAR_RESYNC_INTERVAL_*`; parser tracks zero-based frame index and reports `is_resync`, `resync_variant`, `resync_expected`, `start_bit`; TX builder emits resync at the same cadence | J7 §4.1.2(c)–(d); J-old §2.1.2(3) |
| Termination: 32 alternating bits + 15 bits `000100110101111` (`0x09AF`) + one `0` bit = 48 bits, unscrambled | Parser checks at every frame boundary before collecting a 96-bit frame; accepts either alternating phase; never treats it as a header; TX builder emits the 48-bit pattern | J7 §4.1.2(h); J-old §2.1.2(6) |
| Octets transmitted LSB first; logical 1 is positive GMSK deviation | `dstar_bytes_to_bits_lsb`, `dstar_bits_to_bytes_lsb`; header/callsign packing; polarity settings in `dstar_rx_config` and `dstar_tx_config` | J7 Ap1.4, Ap1.5 |
| Complete DV transmission bitstream: alternating preamble (standard 64 bits or configurable ≥32) + `0x7650` frame sync + 660-bit protected header + 1 or more 96-bit frames + 48-bit termination, with optional whole-stream polarity inversion | `dstar_tx_build_transmission`, `dstar_tx_required_bits`, `dstar_tx_config_default`; host-level logical bits only, no GMSK/vocoder/audio/RF | J7 §4.1; clean-room spec §4.1–§4.4 (same *working* conventions as RX) |

The matrix itself is represented by its JARL rule (`n = 24*c + r`, `n < 660`)
rather than a copied 660-entry table; `dstar.c` records the full provenance and
row/column counts, and `test_dstar.c` checks the row 0/11/12/13/23 boundary
mappings against the printed J7 matrix.

## API summary

Bit buffers are `uint8_t` arrays holding `0` or `1` in transmission order
(index 0 transmitted first). Octet fields are LSB-first unless a helper is
named `_msb`. All storage is caller-provided; the library never allocates.

- **Bit/word helpers** — `dstar_bytes_to_bits_lsb`,
  `dstar_bits_to_bytes_lsb`, `dstar_bits_to_word_msb`,
  `dstar_word_to_bits_msb`.
- **Header** — `dstar_header_init`, `dstar_header_pack`,
  `dstar_header_unpack`, `dstar_header_encode_coded`,
  `dstar_header_decode_coded`, `dstar_pfcs_crc16`, `dstar_status_string`.
  `dstar_header_decode_coded` fills `dstar_header_diag` (Viterbi path metric,
  received/calculated P_FCS, CRC/tail flags) and returns `DSTAR_OK`,
  `DSTAR_ERR_HEADER_CRC` or `DSTAR_ERR_HEADER_TAIL`.
- **FEC and interleaving** — `dstar_conv_encode`, `dstar_viterbi_decode`
  (hard decision, caller supplies a `n_info_bits`-byte survivor workspace),
  `dstar_interleave`, `dstar_deinterleave`.
- **Scrambler** — `dstar_scrambler_init`, `dstar_scrambler_next_bit`,
  `dstar_scrambler_apply` (symmetric XOR), `dstar_slow_data_scramble`.
- **Resync** — `dstar_resync_classify_word`, `dstar_resync_classify`,
  `dstar_resync_accept_mask`, `DSTAR_RESYNC_ACCEPT_*` masks.
- **Streaming receiver** — `dstar_rx_init`, `dstar_rx_push_bit`. Push one
  polarity-normalised bit; events are `DSTAR_EVT_HEADER`, `DSTAR_EVT_FRAME`,
  `DSTAR_EVT_RESYNC`, `DSTAR_EVT_TERMINATION` and `DSTAR_EVT_ERROR`.
  Recoverable framing/header errors return the receiver to `SEARCH` and set
  `rx->status`. `rx->frame` is valid on frame/resync events; `rx->header` is
  valid after a header event.
- **One-shot helper** — `dstar_parse_transmission(bits, n_bits, cfg,
  header_out, frames_out, max_frames, info_out)` parses a complete or
  truncated transmission, copies up to `max_frames` decoded frames, counts all
  frames in `info_out->frames_total`, and stops after the first termination
  pattern. It returns `DSTAR_OK` only with a valid header and termination;
  `DSTAR_ERR_TRUNCATED` still returns already decoded frames;
  `DSTAR_ERR_BAD_SYNC`, `DSTAR_ERR_NO_SYNC`, `DSTAR_ERR_HEADER_CRC` and
  `DSTAR_ERR_HEADER_TAIL` report rejected streams.
- **Transmission bitstream builder** — `dstar_tx_config_default`,
  `dstar_tx_required_bits` and `dstar_tx_build_transmission`. `dstar_tx_frame`
  holds 72 opaque `voice[72]` payload bits (passed through unchanged) and
  24 slow-data bits as `data[3]` LSB-first octets (ignored in resync slots).
  `dstar_tx_config` selects output `polarity` (`DSTAR_POLARITY_NORMAL` or
  `DSTAR_POLARITY_INVERTED`, applied to every emitted bit), `preamble_bits`
  (standard 64, `0` selects 64, otherwise ≥32) and `resync_variant` (JARL
  default, or any of the four documented forms; `DSTAR_RESYNC_NONE` selects
  JARL). The builder packs the structured `dstar_header` (callsigns, flags,
  P_FCS), convolutionally encodes/interleaves/scrambles the 660-bit header,
  emits the `0x7650` sync, builds 1 or more frames with resync at frame 0 and
  every 21st frame, per-frame slow-data scrambling, voice passthrough, and
  the 48-bit termination. `dstar_tx_required_bits` reports the needed bit
  count; `dstar_tx_build_transmission` writes into caller-provided storage,
  validates all arguments/configuration, returns `DSTAR_ERR_BUFFER` without
  modifying the output when the capacity is too small (reporting the required
  size via its optional `n_bits_out`). It performs no allocation and keeps no
  static mutable state. It is a host-level logical bitstream builder only:
  it contains no GMSK modulator/waveform generator, no vocoder/audio and no
  PTT/RF/hardware control.

Each decoded `dstar_frame` carries the zero-based `index`, input `start_bit`,
raw 72-bit `voice` plus LSB-first packed `voice_bytes[9]`, raw on-air
`data_raw[24]`, descrambled slow data in `data[24]` and `data_bytes[3]`
(or the raw resync word when `is_resync` is set), `data_valid`,
`resync_variant`, `resync_expected` and `is_resync`.

### Receiver configuration

`dstar_rx_config_default()` selects `DSTAR_POLARITY_NORMAL` (input bit 1 is
JARL logical 1 / positive deviation) and `DSTAR_RESYNC_ACCEPT_ALL`. Set
`DSTAR_POLARITY_INVERTED` when the slicer or discriminator polarity is
reversed; the engine then inverts every input bit before sync/header/frame
processing. `resync_accept_mask` can restrict which of the four candidate
resync words are treated as resync fields; an unaccepted resync word is
processed as ordinary slow data and counted in `resync_missing`.

Example:

```c
dstar_rx_config cfg;
dstar_header header;
dstar_frame frames[64];
dstar_parse_info info;
dstar_status st;

dstar_rx_config_default(&cfg);
/* cfg.polarity = DSTAR_POLARITY_INVERTED; // if the capture is inverted */

st = dstar_parse_transmission(bits, n_bits, &cfg,
                              &header, frames, 64u, &info);
if (st == DSTAR_OK) {
    /* header.my, header.ur, header.rpt1/rpt2, flags, CRC valid;     */
    /* frames[0..info.frames_stored-1] hold voice/slow-data frames.     */
}
```

TX→RX loopback using the public builder:

```c
dstar_tx_config txcfg;
dstar_tx_frame txframes[21];
dstar_header header_in, header_out;
dstar_frame parsed[21];
dstar_parse_info info;
uint8_t txbits[2803];
size_t txlen = 0u;

dstar_header_init(&header_in);
/* fill flags/callsigns */
dstar_tx_config_default(&txcfg);
/* txcfg.preamble_bits = 64; txcfg.polarity = DSTAR_POLARITY_NORMAL; */
/* fill txframes[f].voice[72] and data[3] (resync slots replace data) */
st = dstar_tx_build_transmission(&header_in, txframes, 21u, &txcfg,
                                 txbits, sizeof(txbits), &txlen);
if (st == DSTAR_OK) {
    st = dstar_parse_transmission(txbits, txlen, NULL,
                                  &header_out, parsed, 21u, &info);
}
```

## Tests

`make test` builds and runs `test_dstar`. Runtime is about 0.3 s including
compilation (well under 2 s). Current result:

```
15 test groups, 4194 checks, 0 failures
```

Coverage in `test_dstar.c`:

1. **Bit/byte/word helpers** — LSB-first packing/unpacking, 15/24-bit MSB-first
   words, literal JARL resync bit pattern and `0x55 0x2D 0x16` byte form.
2. **P_FCS and header pack/unpack** — CRC check vector, 41-octet layout,
   space padding, callsign trimming, flags, full-width callsigns, payload and
   CRC bit-error rejection (`DSTAR_ERR_HEADER_CRC`), NULL arguments.
3. **Convolutional code and Viterbi** — hand-computed 8-input vector, all-zero
   case, random 330-bit round trip, single-bit error correction at 12
   positions, two-bit error correction (separate symbols and same symbol).
4. **Interleaver** — J7 row-boundary mappings (rows 0, 11, 12, 13, 23),
   forward/inverse round trips, in-place operation.
5. **Scrambler** — first 32 keystream bits `70 4F 93 40`, slow-data mask
   (`0x66...` ↔ `0x16 29 F5`), 127-bit period and balance, explicit-keystream
   equality, symmetric round trip and in-place apply.
6. **Resync words** — all four documented 24-bit forms and their inverses.
7. **Coded header** — encode/decode round trip with callsigns/flags/CRC,
   equivalence of descrambled block to interleave(conv(info)), single-bit and
   double-bit air-error injection, bad P_FCS rejection, non-zero tail bit
   rejection, argument checks.
8. **Synthetic 21-frame transmission** — builder emits 64-bit preamble,
   `0x7650` sync, 660-bit encoded header, 21 × (72 voice + 24 data) frames
   with resync at frame 0, and 48-bit termination. Tests verify raw on-air
   voice passthrough, `70 4F 93` slow-data XOR, resync field bytes, header
   fields/callsigns and all 21 extracted frames (payload bits and packed
   bytes), frame offsets, resync identification and termination.
9. **Resync spacing and variants** — 43-frame transmission with resync at
   frames 0, 21 and 42; checks 2016-bit spacing, slow-data recovery between
   resyncs, JARL/packed/inverse variants; then a 22-frame transmission for
   each of the four documented variants.
10. **Polarity, preamble and streaming events** — inverted-polarity capture
    rejected with normal config (`DSTAR_ERR_BAD_SYNC`) and accepted with
    `DSTAR_POLARITY_INVERTED`; 99-bit (odd phase) extended preamble; exact
    streaming event counts; resync acceptance-mask restriction.
11. **Rejection and truncation** — termination tail alone rejected as a
    header, preamble + other 15-bit sync rejected, sync without alternating
    preamble not acquired, transmission with bad P_FCS rejected at the header,
    truncated streams (missing termination and cut mid-frame), limited frame
    output capacity, no-output-array counting, argument validation.
12. **TX config, required size and bad arguments** — defaults (normal polarity,
    64-bit preamble, JARL resync), zero-init defaults, 64/99/32-bit preamble
    lengths, required-bit calculations, invalid polarity/preamble/resync
    values, overflow frame count, NULL arguments, `DSTAR_ERR_BUFFER` with
    required size and untouched output, omitted `n_bits_out`, and a one-frame
    build/parse.
13. **TX→RX 43-frame loopback** — builds from structured header (flags,
    callsigns, P_FCS) and 43 frames via `dstar_tx_build_transmission`; checks
    raw preamble/sync/coded header, voice passthrough, slow-data `70 4F 93`
    XOR, resync at frames 0/21/42 with 2016-bit spacing, termination bits,
    one-shot header/frame/CRC recovery, packed bytes, and streaming RX event
    counts (1 header, 3 resync, 40 frames, 1 termination, 0 errors).
14. **TX polarity and preamble** — inverted TX config equals bitwise inverse
    of normal output; inverted captures rejected by normal RX config and
    accepted by `DSTAR_POLARITY_INVERTED` in both one-shot and streaming RX;
    normal captures rejected by inverted RX config; 99-bit odd and 32-bit
    minimum preambles parse with the expected header offsets.
15. **TX resync variants and truncation** — each of the four resync forms
    emitted on air at frames 0 and 21, parsed variant identification, spacing
    and slow-data recovery; truncation of builder output (missing termination,
    cut mid-frame, cut after header), limited frame output capacity and
    voice preservation.

The test code also uses deterministic xorshift32 vectors. The updated tree was
additionally compiled cleanly with `-Wpedantic -Wshadow -Wconversion -Werror`
and run under `-fsanitize=address,undefined`.

## Provisional items needing capture confirmation

These items are implemented in a defined, documented way but must be checked
against off-air RT-4D/HF6853 captures before being treated as frozen. The TX
bitstream builder uses the same working conventions as RX and does not change
or resolve any capture-provisional item:

1. **Resync word form and bit order (spec gate G2).** The engine accepts all
   four documented 24-bit forms (`0xAAB468`, `0x554B97`, `0x552D16`,
   `0xAAD2E9`) as raw MSB-first 24-bit windows, and reports which matched.
   A capture must confirm the on-air word, bit order, 2016-bit spacing and
   tolerance.
2. **Polarity (gates G1/G3).** The 4800 bit/s hard decision may be inverted by
   the HF6853 sign slicer or discriminator. Polarity is a configuration item;
   the receiver does not auto-detect both polarities. There is no GMSK
   filtering, equalisation, timing recovery or confidence metric in this
   module.
3. **P_FCS convention.** JARL states only `G(x)=x^16+x^12+x^5+1`. The engine
   uses the established LSB-first/reflected `0x8408` CRC-CCITT with init
   `0xFFFF`, no final XOR and low octet first. Confirm against a real header
   capture.
4. **Scrambler coverage.** Per J7 Ap1.3's figure and the AMBE codec boundary,
   the 660-bit coded header is scrambled continuously, each 24-bit slow-data
   field is XORed with the first 24 PN7 bits (reset per frame, mask
   `0x70 0x4F 0x93`), resync/final frames are unscrambled, and the 72-bit
   voice payload is passed through unchanged. The J7 figure's bracket
   alignment is visually ambiguous (its annotation sits one field to the right
   in the English and Japanese editions), so a live capture should confirm
   that voice payloads are not link-scrambled and that the slow-data mask
   restarts every frame. If a capture proves otherwise, only
   `rx_finish_frame`/the TX frame builder need adjustment.
5. **Preamble/termination details.** Any preamble of at least 32 alternating
   bits (either phase) is accepted before the header sync; the termination
   detector accepts either alternating phase of its 32-bit prefix. Standard
   JARL sends 64 preamble bits and a `1010...` phase; capture should confirm
   actual RT-4D recordings and timeout/re-arm behaviour.
6. **GMSK physical constants (gate G4).** Bit rate 4800 bit/s, GMSK, h=0.5
   (±1200 Hz), BT≈0.5 and filter truncation are outside this engine and remain
   capture/standard-clarification items.

## Remaining limitations

- No GMSK demodulator or modulator, matched/Gaussian filter, equaliser,
  DC-offset or symbol-clock recovery, or waveform/sample generation; RX input
  is already-sliced hard bits at 4800 bit/s and TX output is logical bits only
  at 4800 bit/s.
- No soft-decision Viterbi; hard-decision decoding of the K=3 rate-1/2 code
  reliably corrects up to two bit errors per 660-bit coded header block.
- No vocoder, no AMBE-2020/AMBE2400 decode or encode, no audio output, no
  `core/mbe` linkage; voice is exposed only as 72-bit payloads and packed
  bytes in both RX and TX for a future separately reviewed codec integration.
- No slow-data application decoding (text/GPS/header-repeat blocks, etc.);
  only the 24-bit descrambled/slow-data field is exposed or accepted.
- No PTT, RF, hardware transmit control or audio-path transmit driver.
  `dstar_tx_build_transmission` only builds a host-level logical DV bitstream
  into caller-provided buffers for TX→RX loopback/tests and future separately
  reviewed modulation/RF work; it does not key a radio or emit RF.
- No off-air capture validation yet; all tests use synthetic transmissions.
- No mid-call late entry without a valid header; acquisition requires a
  preamble + `0x7650` frame sync. The streaming parser can be re-initialised
  after a termination to process another transmission, and the one-shot helper
  stops at the first termination.
- Out of scope: D-STAR DD, fast data, repeater/gateway/IP networking, callsign
  routing, CSQL/D-PRS and DVSI binaries.
- Memory use is bounded and static-free: the streaming `dstar_rx` is roughly
  1 KB and the header decoder uses about 2 KB of stack; no dynamic allocation
  is performed. This is suitable for later AT32F423 integration, subject to
  target stack/RAM review.
