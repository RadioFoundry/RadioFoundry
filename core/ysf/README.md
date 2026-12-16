# Clean-room YSF/C4FM protocol engine (`core/ysf`)

MIT-licensed, receive-first Yaesu System Fusion protocol engine for the
RadioFoundry RT-4D. It starts at hard-decision C4FM dibits (or unpacked frame
bits) and stops at decoded FICH/DCH metadata, callsigns, and opaque 49-bit
(half-rate) or 88-bit (full-rate) AMBE+2 voice payloads. It also includes
host-side builders that assemble complete 960-bit protocol frames for
TX→RX loopback testing.

No codec, audio, RF, PTT, or hardware transmit path is included; the frame
builders are protocol-level byte/bit assembly only.

## Files

| File | Purpose |
|---|---|
| `ysf.h` | Public API, constants, decoded structures, status codes |
| `ysf.c` | Portable C99 implementation (no heap, no globals, no floating point) |
| `test_ysf.c` | Host tests and synthetic-frame builders |
| `Makefile` | `make test`, `make clean`, `cc -std=gnu99 -O2 -Wall -Wextra` |
| `README.md` | This document |

## Clean-room provenance and licence

All files are original MIT code (`SPDX-License-Identifier: MIT`).

Sources used:

- Yaesu Musen Co., Ltd., *Amateur Radio Digital Standards*, v1.02
  (2015-07-29) (`[YDS]`), read as a reference-only normative document from
  the public mirror linked in `docs/spec/clean-room/ysf.md`.
- `docs/spec/clean-room/ysf.md` (RadioFoundry clean-room specification).

Explicitly **not** consulted or copied: the Lyra GPL tree, MMDVM/MMDVMHost,
DSDcc, OP25, GopherTrunk, or any other third-party digital-voice
implementation. No Yaesu prose or tables are redistributed; the code encodes
only numeric protocol facts needed for interoperability.

**No AMBE/DVSI material.** There is no AMBE/AMBE+2 encoder, decoder, codebook,
table, binary, or object code here. Voice is carried as opaque channel
payloads only:

- V/D type 1 and type 2: 49-bit Enhanced Half-Rate payload per 20 ms block.
- Voice FR: 88-bit Enhanced Full-Rate payload per 20 ms block.

Any future codec module (licensed DVSI, an independently licensed module, or
a validated HF6853 vocoder tap) must carry its own notice and licence review.

## What is implemented

### Physical and frame constants

- 960 bits = 480 symbols per 100 ms frame, 4800 symbols/s, 9600 bit/s.
- FS = `0xD471C9634D` (40 bits / 20 symbols), with the spec dibit vector
  `3,1,1,0,1,3,0,1,3,0,2,1,1,2,0,3,1,0,3,1`.
- `40 (FS) + 200 (FICH) + 720 (payload)` layout.
- C4FM dibit mapping is documented for reference only; slicing and
  demodulation are outside this engine.

### Bit and dibit helpers

`ysf_bits_to_dibits`, `ysf_dibits_to_bits`, `ysf_dibits_pack/unpack`
(4 dibits per byte, first symbol in bits 7:6, matching the RT-4D HF6853
decision stream layout), `ysf_bits_pack/unpack`, `ysf_bits_to_bytes` /
`ysf_bytes_to_bits`, `ysf_field_to_cstr`, `ysf_fs_to_bits`,
`ysf_fs_bit_errors`.

Bit vectors in the public API are unpacked: one bit per `uint8_t` (0 or 1),
in transmission order. Packed helpers use MSB-first bit order.

### FICH

- 32 info bits + CRC-16 (poly `0x1021`, init 0, all bits inverted at end) =
  48 bits.
- Four extended Golay (24,12,8) words from the `[YDS]` Appendix A generator
  matrix.
- Four zero tail bits, rate-1/2 K=5 convolutional code (`G1 = x^4+x^3+1`,
  `G2 = x^4+x^2+x+1`), G1 then G2 per input bit.
- 100-dibit block interleaver (20 rows x 5 columns).
- Golay decoder corrects up to 3 bit errors per 24-bit word by syndrome
  search (no large lookup tables) and flags uncorrectable 4+ error words.
- Hard-decision terminated Viterbi decoder (16 states).
- Field parser for `FI, CS, CM, BN, BT, FN, FT, rsv, Dev, MR, VoIP, DT, SQL,
  SC` from `[YDS]` Figure 4-9 / Table 4-1.

### DCH units

- 360-bit unit (160 data bits) for HC, TC, V/D type 1 CC and Data FR CC.
- 200-bit unit (80 data bits) for V/D type 2 CC.
- Chain per `[YDS]` 4.5(2) / Figures 4-27 to 4-31: PN(9,5) whitening, CRC-16
  addition, 4 zero tail bits, convolutional coding, dibitization, 20x9 or
  20x5 block interleaving.
- Decoder deinterleaves, Viterbi-decodes, checks CRC, de-whitens and reports
  `YSF_ERR_DCH_CRC` on mismatch. A DCH CRC failure does not reject the frame;
  raw best-effort data is still exposed and `dch_ok[unit]` is cleared.

### V/D type 2 voice protection

- 49 voice bits -> 27 triplicated bits (81) + 22 bits + fixed zero = 104.
- PN(9,5) whitening, 4x26 bit interleaver, split into VCH(72) + VeCH(32).
- Decoder deinterleaves, de-whitens, majority-decodes the 27 triples, reports
  the number of non-unanimous triples, and flags a bad fixed zero bit with
  `YSF_ERR_FIXED_BIT` while still returning best-effort voice bits.

### Frame parser

`ysf_frame_parse()` (960 unpacked bits) and `ysf_frame_parse_dibits()` (480
dibits) reject wrong arguments, wrong FS (`YSF_ERR_SYNC`), and invalid FICH
(`YSF_ERR_UNCORRECTABLE` or `YSF_ERR_FICH_CRC`). Valid FICH dispatch:

| FICH | Frame kind | What is extracted |
|---|---|---|
| `FI=00` | `YSF_FRAME_HC` | DCH-1 = CSD1 (Dest+Src), DCH-2 = CSD2 (Down+Up) |
| `FI=10` | `YSF_FRAME_TC` | Same physical layout as HC |
| `FI=01, DT=00` | `YSF_FRAME_CC_TYPE1` | DCH(72)x5 -> 360-bit unit; VCH(72)x5 -> five 49-bit voice payloads + 23 FEC bits each |
| `FI=01, DT=10` | `YSF_FRAME_CC_TYPE2` | DCH(40)x5 -> 200-bit unit (80 bits); VCH(72)+VeCH(32) x5 -> five 49-bit voice payloads |
| `FI=01, DT=01` | `YSF_FRAME_CC_DATA_FR` | Two 360-bit DCH units (2 x 160 data bits); FN=0 -> CSD1/CSD2, FN=1 -> CSD3 + data |
| `FI=01, DT=11` | `YSF_FRAME_CC_VOICE_FR` | Five VCH(144) -> five 88-bit voice payloads + 56 FEC bits each |
| `FI=01, DT=11, FT=1, FN=0` | `YSF_FRAME_CC_VOICE_FR_SUBHDR` | 360-bit DCH unit -> CSD3, reserved 72 bits, two VCH(144) -> two 88-bit voice payloads |
| `FI=11` | `YSF_FRAME_UNKNOWN` | FICH fields only; payload opaque |

Per-frame callsign extraction follows `[YDS]` Tables 4-2 to 4-5:

- HC/TC: DCH-1 = CSD1 (Dest, Src), DCH-2 = CSD2 (Downlink, Uplink).
- Type 1 CC: FN=0 Dest+Src, FN=1 Downlink+Uplink, FN=2 Rem1..Rem4, FN>=3
  opaque text/data in `dch_data[0]`.
- Type 2 CC: FN=0 Dest, FN=1 Src, FN=2 Downlink, FN=3 Uplink, FN=4 Rem1+2,
  FN=5 Rem3+4 (each 80 data bits).
- Data FR: FN=0 CSD1 + CSD2, FN=1 CSD3 + opaque 160-bit data block, FN>=2 two
  opaque 160-bit data blocks.
- Voice FR sub-header: CSD3 (Rem1..Rem4) from the 160-bit DCH payload.

Callsign fields are 10 bytes (80 bits), remarks are 5 bytes (40 bits),
normally space-padded ASCII. `cs.valid_mask` marks which of CSD1/CSD2/CSD3
this frame populated. `cm=1` (Radio ID mode) is not split further: the
10-byte Dest area holds the 40-bit destination ID then the 40-bit source ID.

`ysf_frame_t` is about 2.7 KiB and fully caller-owned. Deepest parser stack
use is roughly 3 KiB (dibit wrapper -> type-1 parser -> DCH decoder ->
Viterbi). `ysf_frame_parse()`/`ysf_frame_parse_dibits()` zero the result
struct first. `ysf_frame_t.fich` diagnostics (`crc_ok`, `golay_ok`,
`golay_errors`, `conv_metric`) remain available after FICH rejection.

### Encoders

`ysf_fich_encode`, `ysf_dch360_encode`, `ysf_dch200_encode`,
`ysf_voice_type2_encode`, plus the Golay, convolutional, CRC, whitening and
interleaver primitives are public. They exist for host tests and future
host-side capture analysis. They are not a transmit/RF path.

### Frame builders (TX-side assembly, host use only)

Public builders assemble complete 960-bit frames (unpacked air bits:
FS + FICH + payload) from caller-provided fields into caller-owned buffers,
using the same FICH/DCH/VCH/CRC/Golay/convolutional/interleaver encoders as
the receive path. Call `ysf_bits_to_dibits(frame, YSF_FRAME_SYMBOLS, dibits)`
for the 480-dibit form accepted by `ysf_frame_parse_dibits()`. No heap,
mutable global state, codec, audio, RF modulation, deviation shaping, or PTT
control is involved; voice inputs remain opaque 49-bit/88-bit values (plus
caller-provided FEC bits where applicable).

| Builder | Frame | Inputs / behavior |
|---|---|---|
| `ysf_frame_build_hc` | HC | Forced `FI=00`; DCH-1 = CSD1 (dest+src), DCH-2 = CSD2 (downlink+uplink) from `ysf_callsigns_t` |
| `ysf_frame_build_tc` | TC | Forced `FI=10`; same callsign/CSD layout as HC |
| `ysf_frame_build_cc_type1` | CC V/D type 1 (`DT=00`) | 160-bit DCH data + five 49-bit voice + five 23-bit FEC blocks |
| `ysf_frame_build_cc_type2` | CC V/D type 2 (`DT=10`) | 80-bit DCH data + five 49-bit voice payloads; VCH/VeCH generated by `ysf_voice_type2_encode` |
| `ysf_frame_build_cc_data_fr` | CC Data FR (`DT=01`) | Two raw 160-bit DCH-1/DCH-2 data units (FN-dependent callsigns/data remain caller-framed) |
| `ysf_frame_build_cc_voice_fr` | CC Voice FR (`DT=11`) | Five 88-bit voice + five 56-bit FEC blocks; rejects `FN=0/FT=1` (sub-header case) |
| `ysf_frame_build_cc_voice_fr_subhdr` | CC0 Voice FR sub-header | Forces `FN=0/FT=1`; 160-bit CSD3 DCH data, zero-filled 72-bit reserved field, two 88-bit voice + 56-bit FEC blocks |

All builders force `FI=01` (and the matching `DT` for CC builders) so the
frame parses as the requested kind, and return `YSF_ERR_ARG` on NULL
arguments (plus the Voice FR `FN=0/FT=1` case above).

## What is verified (host tests)

Run:

```sh
make test     # builds with cc -std=gnu99 -O2 -Wall -Wextra and runs ./test_ysf
make clean
```

Expected summary: all groups `PASS`, `7336 checks, 0 failures`, runtime a few
milliseconds (well under the 2 s budget; the test harness also fails if
elapsed time exceeds 2000 ms).

Verified by `test_ysf.c`:

1. **Constants/packing**: frame sizes, FS value and dibit vector, packed and
   unpacked bit order, 4-dibit-per-byte packing, byte/bit conversion,
   callsign string trimming.
2. **CRC-16 and Golay**: CRC anchor `"123456789"` -> `0xCE3C`; Golay row 0
   against the Appendix A matrix; full 4096-word weight enumerator
   (1, 759, 2576, 759, 1); 1/2/3-error correction and 4-error uncorrectable
   detection.
3. **Convolutional/Viterbi**: impulse response `1101011011...` proving the
   G1/G2 tap order; terminated roundtrips; exhaustive single-bit correction
   at all 200 coded positions of a 100-bit block; deterministic 3-bit error
   correction; argument validation.
4. **Whitening/interleaving**: PN9 first 32 bits from the Figure 4-28
   register, double-whitening identity, register reload, 20x5 / 20x9 / 4x26
   interleaver geometry and inverse.
5. **FICH**: field bit map known vector, roundtrip on 20 random words,
   exhaustive 200-position single-bit correction, 3-bit error correction, CRC
   rejection, uncorrectable Golay rejection, all-zero FICH rejection.
6. **DCH**: 360/200-bit roundtrips, exhaustive single-bit correction at every
   coded position, 3-bit correction for DCH360, CRC failure reporting.
7. **Type-2 voice**: roundtrip, single-copy corruption of every one of the 27
   triples (majority still correct, mismatch count 1), fixed-zero-bit flag.
8. **Synthetic 960-bit frames**: HC/TC, V/D type 1 (FN 0..3), V/D type 2
   (FN 0..5), Data FR (FN 0..2), Voice FR normal and CC0 sub-header. Checks
   FICH fields, callsigns, raw payloads, decoded DCH data, 49-bit/88-bit VCH
   voice payloads, FEC bits, and the 4-dibit-packed path.
9. **TX frame builders (`ysf_frame_build_*`)**: builds complete HC, TC, V/D
   type 1, V/D type 2, Data FR, Voice FR and CC0 Voice FR sub-header frames
   with the public builders and loops them back through both
   `ysf_frame_parse()` and the 480-dibit `ysf_frame_parse_dibits()` path.
   Checks forced FICH fields, callsigns/CSD extraction, decoded DCH data,
   all five 49-bit voice payloads + VCH FEC bits (type 1), five 49-bit voice
   payloads with generated VCH/VeCH (type 2), five 88-bit voice payloads +
   VCH FEC bits (Voice FR), sub-header CSD3 + zeroed reserved field + two
   88-bit blocks, and NULL/invalid-argument rejection.
10. **Rejections**: wrong FS, all-zero frame, all-zero FICH, bad FICH CRC,
   uncorrectable Golay, wrong lengths/null arguments, `FI=11` handling,
   recoverable single-bit errors in FICH and both DCH units of one frame.

These tests verify internal consistency and the spec-derived bit placement.
Every frame test uses this engine's own encoders/builders; **no off-air YSF
capture has been parsed yet**, so they do not prove on-air interop.

## What is provisional / needs confirmation

All of the following are taken literally from `[YDS]` text or figures but
still need capture/bench confirmation (see bench gates in
`docs/spec/clean-room/ysf.md` section 7):

1. **Interleaver depth wording.** `[YDS]` prose says FICH "block length
   M = 5 dibits and depth N = 10" yet Figure 4-26 draws 20 rows x 5 dibits
   (= 100 dibits). This implementation follows the figure: write row-major,
   read column-major, `out[col*rows + row] = in[row*cols + col]`, with
   `rows=20, cols=5` for FICH and type-2 DCH, `rows=20, cols=9` for 360-bit
   DCH, and `rows=4, cols=26` for type-2 voice. The FICH/type-2 depth
   wording and the row/column direction need capture confirmation.
2. **CRC bit ordering.** FICH/DCH CRC-16 is computed MSB-first with
   polynomial `0x1021`, zero init, final inversion; the 16 CRC bits are
   appended MSB-first. The polynomial and inversion are stated in `[YDS]`;
   the exact shift direction/bit order is inferred from Figures 4-25/4-26 and
   needs capture confirmation.
3. **Convolutional generator `G1`.** `[YDS]` Appendix B and Figure B-1 give
   `G1 = x^4 + x^3 + 1` (`0x19` with the 5-bit window used here) and
   `G2 = x^4 + x^2 + x + 1` (`0x17`). One task note said `G1=0x13`; that is
   `x^4 + x + 1` and contradicts the primary spec, so `0x19` is implemented.
   The impulse-response test locks in the tap ordering; verify against a
   capture.
4. **PN(9,5) bit order.** Initial state `S08..S00 = 111001001` (`0x1C9`),
   output taken from `S00`, feedback `S04 XOR S00` into `S08`, reloaded for
   each unit, as drawn in Figure 4-28. First bits are
   `1001001111010111...`. Needs capture confirmation, especially whether
   each 72/104-bit unit or each 360-bit DCH restarts the sequence (this
   implementation restarts per coded unit / per 20 ms voice unit).
5. **DCH whitening/CRC order.** Whitening is applied to the data unit
   first, then CRC-16 and zero tail bits are appended (Figure 4-27 order);
   CRC is therefore over whitened data and the CRC/tail are not whitened.
   Needs capture confirmation — if real transmitters differ, both encoder
   and decoder in `ysf_dch*` must change together.
6. **Golay output ordering.** `[YDS]` Appendix A is implemented literally as
   `[d11..d0 p11..p0]` for 12-bit groups taken in order from the 48-bit
   CRC-protected FICH word.
7. **Type-2 voice triple grouping.** "3 bit creation" is implemented as
   consecutive triplication of each of the first 27 voice bits
   (`a,a,a,b,b,b,...`), followed by the last 22 bits and one zero. The
   grouping order (consecutive vs. three 27-bit planes) and per-20 ms-unit
   whitening need capture confirmation.
8. **VCH payload split.** VCH(72) = leading 49 voice bits + 23 FEC bits
   (type 1); VCH(144) = leading 88 voice bits + 56 FEC bits (Voice FR); for
   type 2 the 49-bit result comes from VCH(72)+VeCH(32) deinterleaving.
   Whether the voice bits are on air in exactly this order (and their
   packing for a future codec) still needs capture/codec-module validation.
9. **Callsign byte packing.** Callsigns are assumed to be 8-bit bytes,
   MSB-first per byte, 10 bytes per callsign field and 5 bytes per remark,
   space-padded (`0x20`). `cm=1` Radio ID fields are left in the raw Dest
   bytes.
10. **Voice FR sub-header discrimination.** The parser is stateless and
    classifies `DT=11, FN=0, FT=1` as the CC0 sub-header (`YSF_FRAME_CC_VOICE_FR_SUBHDR`);
    any other `DT=11` frame is a normal full-rate frame. `[YDS]` says only
    the first CC after HC is the sub-header while later frames may reuse
    `FN=0`, so a stream-level caller may need to override this if later
    normal frames also carry `FT=1/FN=0`.
11. **Callsign extraction vs. `CS` field.** Callsign decoding follows the
    frame-layout/FN tables and reports `cs` as metadata; it does not require
    `CS == 2` to populate fields. `BN/BT` are parsed but no multi-block Data
    FR reassembly is attempted.
12. **On-air physical details.** C4FM wide/narrow slicer thresholds, polarity,
    timing, and the HF6853 symbol stream mapping are not validated by this
    engine; only the 4-dibit-per-byte packing helper matches the documented
    stream layout.

## Remaining limitations

- No vocoder: no AMBE/AMBE+2 decode, encode, or codebook. Voice is exposed
  only as 49-bit / 88-bit payloads plus raw VCH/VeCH FEC bits for a future
  codec or HF6853 tap.
- No audio output, PCM conversion, resampling, jitter buffer, or mute
  handling.
- No C4FM demodulation, RRC filtering, symbol timing, deviation estimation,
  or hard/soft slicer. Input is already hard-decision bits/dibits.
- No stream-level state machine: no `N1`/`N2` sync acquisition/loss tracking,
  no call assembly across frames, no late-entry callsign cache, no multi-block
  Data FR reassembly, no TC-based call teardown. Each call parses one frame.
- No TX/RF path: no C4FM modulation, RRC filtering, deviation calibration,
  PTT/PA control, or hardware transmit integration. The unit encoders and
  full-frame builders are for host tests/loopback only and do not make a
  transmit implementation. No codec or audio is included; voice remains
  opaque 49-bit/88-bit payloads with caller-supplied FEC bits.
- No HF6853 `0x52`/`0x53`/`0x54` vocoder-tap integration and no calibration
  capture validation.
- Not yet compiled or measured on the AT32 toolchain. Fixed buffers keep the
  engine heap-free; resource numbers above are host-side estimates (about
  2.7 KiB for `ysf_frame_t`, about 3 KiB deepest stack path, plus code size).
- Hard-decision Viterbi only, with a fixed maximum of 180 decoded input bits
  (360 coded bits) per call to cover FICH/DCH; larger codes are rejected
  with `YSF_ERR_ARG`.
- FICH `FI=11` Test Channel payload is not decoded. FICH/DCH CRC failures are
  detected and reported, not corrected (the convolutional/Golay layers may
  already have corrected channel errors before the CRC check).
