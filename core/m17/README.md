# M17 clean-room protocol engine (RadioFoundry RT-4D)

Portable C99, receive-first implementation of the unencrypted M17 Stream Mode
protocol for the RadioFoundry RT-4D. It consumes hard 4FSK symbols / 384-bit
frames and produces validated LSF metadata and raw 128-bit Stream payloads. It
also includes a protocol-only TX transmission builder for host loopback tests
and future pack use. It does **not** include a vocoder, audio code, or any
radio/RF/PTT path.

- License: MIT (`SPDX-License-Identifier: MIT`) on all files in this directory.
- Status: host-tested protocol engine; not yet integrated with firmware,
  capture hardware, or an audio/codec pack.

## Files

| File | Purpose |
|---|---|
| `m17.h` | Public API, constants, frame/LSF/TYPE/session types, status codes |
| `m17.c` | Original C99 implementation (no heap, no mutable static state) |
| `test_m17.c` | Self-contained host tests (no external framework) |
| `Makefile` | `make test` / `make clean` (`cc -std=gnu99 -O2 -Wall -Wextra`) |
| `README.md` | This file |

## Build and test

```sh
make test     # builds m17.o/test_m17.o/test_m17 and runs ./test_m17
make clean
```

Last host run (Apple clang, macOS arm64): **1215 checks, 0 failures**, about
0.011 s. Also clean under `-std=c99 -pedantic -Wall -Wextra` and under
AddressSanitizer/UBSan.

## Implementing API

All functions are declared in `m17.h`; bad arguments return `M17_ERR_ARG` and
diagnostics are available through `m17_strerror()`.

### CRC and addresses

- `m17_crc16()`, `m17_crc16_update()`, `m17_lsf_crc_residue_ok()` — CRC-16,
  polynomial `0x5935`, init `0xFFFF`, MSB-first, no reflection. Spec vectors:
  empty `0xFFFF`, `"A"` `0x206E`, `"123456789"` `0x772B`, bytes `00..FF`
  `0x1C31`.
- `m17_address_encode()` / `m17_address_decode()` — M17 base-40 callsigns
  (up to 9 characters, case-insensitive input), `@ALL` broadcast, and
  `#`-prefixed hash addresses (up to 8 characters after `#`). Reserved and
  non-hash extended addresses are reported as `M17_ERR_RESERVED_TYPE`.

### Physical-layer helpers

- `m17_sync_word()`, `m17_sync_type()`, `m17_frame_type_from_sync()` — LSF
  `0x55F7`, BERT `0xDF55`, Stream `0xFF5D`, Packet `0x75FF`.
- `m17_sync_to_symbols()` / `m17_sync_from_symbols()` — exact and
  error-tolerant (symbol Hamming distance, e.g. 1-symbol tolerance) sync
  recognition.
- `m17_preamble_generate()` / `m17_preamble_validate()` — LSF `(+3,-3)` and
  BERT `(-3,+3)` alternating outer-symbol preamble, minimum 192 symbols, even
  length, last preamble symbol opposite the first following sync symbol.
- `m17_eot_generate()` / `m17_eot_validate()` — 192-symbol EoT (`0x555D`
  repeated 24 times).
- `m17_dibit_to_symbol()`, `m17_symbol_to_dibit()`,
  `m17_frame_to_symbols()`, `m17_frame_from_symbols()` — 4FSK mapping
  `01→+3, 00→+1, 10→-1, 11→-3` and 48-byte frame ↔ 192-symbol conversion.
- `m17_bytes_to_bits()` / `m17_bits_to_bytes()` — MSB-first unpacked-bit
  helpers.

### FEC and Golay

- `m17_conv_encode()` — K=5, rate 1/2, `G1=1+D^3+D^4`, `G2=1+D+D^2+D^4`,
  four appended zero tail bits, G1 first.
- `m17_viterbi_decode()` — hard-decision Viterbi with zero start and forced
  zero end state; `-1` input marks an erasure. Maximum 256 input steps
  (LSF needs 244, Stream 148). Optional path-metric output.
- `m17_puncture_p1()` / `m17_depuncture_p1()` — 488→368 LSF puncturing
  (61-entry pattern: leading `1` plus 15 × `(1,0,1,1)` repeated 8 times).
- `m17_puncture_p2()` / `m17_depuncture_p2()` — 296→272 Stream puncturing
  (drop every 12th bit).
- `m17_interleave()` / `m17_deinterleave()` / `m17_interleave_index()` — QPP
  `pi(x) = (45x + 92x^2) mod 368`, `out[pi(x)] = in[x]`.
- `m17_randomize_bits()` / `m17_derandomize_bits()` — 368-bit XOR with the
  46-byte randomizer sequence; in-place safe.
- `m17_golay_encode()` / `m17_golay_decode()` — systematic extended
  Golay(24,12), `g(x)=0xC75`, 12 data bits, 11 check bits, even parity.
  Corrects 0–3 errors, reports 4+ errors (and any ambiguity) as
  `M17_ERR_GOLAY` without returning guessed data.

### LSF, TYPE policy, LSF frames

- `m17_lsf_encode()` / `m17_lsf_parse()` — 30-byte LSF
  (DST 6, SRC 6, TYPE 2, META 14, CRC 2). `parse` returns `M17_ERR_CRC` on
  mismatch (fields remain populated for diagnostics).
- `m17_type_decode()` / `m17_type_encode()` — TYPE bit fields: Packet/Stream
  (bit 0), Data Type (2..1), Encryption Type (4..3), Encryption
  Subtype/META type (6..5), CAN (10..7), Signed Stream (11), reserved (15..12).
- `m17_lsf_check_stream()` — receive policy. `M17_OK` only for unencrypted,
  unsigned Stream mode with Data Type Data/Voice/Voice+Data. Returns
  `M17_ERR_PACKET_MODE`, `M17_ERR_ENCRYPTED`, `M17_ERR_RESERVED_TYPE`
  (reserved Data/Encryption Type), or `M17_ERR_SIGNED_STREAM`. Reserved TYPE
  bits and reserved META type (when Encryption Type is none) are ignored.
- `m17_lsf_frame_encode()` / `m17_lsf_frame_decode()` /
  `m17_lsf_frame_decode_stream()` — full 384-bit LSF frame: convolution → P1
  → interleave → randomize → prepend `0x55F7`, and exact inverse. Bad sync,
  uncorrectable FEC, and CRC failure are rejected.
- `m17_lsf_frame_encode_raw()` — FEC-encode 30 given bytes without recomputing
  the CRC (negative tests / prebuilt frames).

### Stream frames, LICH, late entry, session

- `m17_lich_pack()`, `m17_lich_cnt()`, `m17_lich_encode_bits()`,
  `m17_lich_decode_bits()` — 40-bit LSF chunk + 3-bit `LICH_CNT` + 5 reserved
  bits, split into four MSB-first 12-bit groups, each Golay(24,12) encoded to
  96 bits. Any uncorrectable Golay word returns `M17_ERR_GOLAY`.
- `m17_stream_contents_encode()` / `m17_stream_contents_decode()` — 16-bit FN
  + 128-bit payload (144 bits) → convolution → 296 bits → P2 → 272 bits, and
  inverse.
- `m17_stream_frame_encode()` / `m17_stream_frame_encode_lsf()` /
  `m17_stream_frame_decode()` — full Stream frame (`0xFF5D` + 96 LICH bits +
  272 content bits → interleave → randomize). `fn` bit 15 is the end-of-stream
  flag; bits 14..0 are the 15-bit sequence.
- `m17_late_entry_init()`, `m17_late_entry_push()`,
  `m17_late_entry_push_chunk()` — collects LICH chunks by `LICH_CNT`,
  concatenates them into the 30-byte LSF, validates CRC, and exposes the LSF
  when all six chunks are present (`ready`). A CRC failure returns
  `M17_ERR_CRC`; later corrected chunks can complete it.
- `m17_stream_rx_init()` / `_set_lsf()` / `_frame()` / `_lost()` / `_reset()`
  — receive session. `payload_valid` is true only when a decoded frame belongs
  to an unencrypted, supported stream with a validated LSF (direct or late
  entry). On any failure or unsupported TYPE, `event.payload` is zeroed and
  `event.status` gives the reason. `m17_stream_rx_lost()` counts missing 40 ms
  frame periods; six consecutive missed periods terminate the stream with
  `M17_ERR_TIMEOUT` (240 ms). A frame with a valid Stream sync but failed
  contents decode still counts as received for timeout purposes, never
  releases payload, and never starts a stream. FN bit 15 releases that final
  payload and then resets the session. Sequence gaps are reported in
  `missed_frames` (modulo `0x8000`).

### TX transmission builder (protocol bits/symbols only)

`m17_tx_config_t`, `m17_tx_symbol_count()`, `m17_tx_byte_count()`,
`m17_tx_build_symbols()` and `m17_tx_build_bytes()` assemble a complete
unencrypted Stream Mode transmission from a caller-owned `m17_lsf_t` and one
or more raw 128-bit payloads, reusing the existing LSF CRC/FEC and Stream
frame/LICH/FEC/interleave/randomizer encoders:

- LSF preamble (`+3,-3` alternating; default 192 symbols, or any even length
  `>= 192`; byte output requires a multiple of 4 symbols)
- 384-bit LSF frame (`0x55F7`) with CRC recomputed from the LSF fields
- one or more 384-bit Stream frames (`0xFF5D`), with caller payloads,
  `LICH_CNT = frame index mod 6`, FN sequence `start_seq + index` modulo
  `0x8000`, and FN bit 15 set on the final frame when `end_of_stream` is true
- 192-symbol EoT marker (24 × `0x555D`)

Symbol output writes hard symbols (`+3,+1,-1,-3`); packed-byte output writes
big-endian preamble bytes (`0x77` per four symbols), the 48-byte LSF frame,
the 48-byte Stream frames, and the 48-byte EoT. The LSF must pass
`m17_lsf_check_stream()`; unsupported LSFs return their policy error. Size
helpers and builders check arguments, preamble validity and output capacity
(`M17_ERR_ARG` / `M17_ERR_RANGE`). This is a deterministic protocol builder
only: it includes **no** Codec 2, audio/PCM, modulator/RF, PTT, hardware
control, or transmit state machine, and it has not been validated on hardware
or over the air.

## What is tested

- CRC spec vectors, incremental update, LSF CRC residue.
- Golay official vector (`0x123 → 0x1230AC`), all 4096 data words
  encode/decode, exhaustive 1/2/3-bit error correction on sample words, 4-bit
  error rejection (including official `0x86B0AC` uncorrectable vector).
- Convolutional/Viterbi clean roundtrips, isolated hard errors, erasures, and
  argument checks.
- Randomizer, QPP interleaver/deinterleaver, P1 and P2 puncturing verified
  against selected M17 conformance vectors; full puncture/depuncture/Viterbi
  roundtrips.
- Callsign encoding/decoding (`AB1CD → 0x0000009FDD51`, `@ALL`, `#ABC`,
  roundtrips, rejection cases).
- LSF encode→decode roundtrip, official frame bytes, raw CRC tampering
  rejection, wrong sync rejection, scattered error correction, deterministic
  random bit-error sweep (never accepts a wrong LSF; rejects some corrupt
  frames).
- Stream frame encode/decode with known payloads, all LICH counters 0..5,
  FN values including end flag and wrap, LICH Golay correction/rejection at
  bit and frame level, content FEC error correction, wrong sync rejection.
- Late-entry reconstruction in order, out of order, with duplicates, with a
  CRC failure followed by recovery, invalid `LICH_CNT`, and session-level
  late-entry startup (including timeout and encrypted LSF rejection).
- Preamble + sync + LSF + EoT symbol-level transmission parse; preamble
  validation; EoT validation; sync tolerance (0/1 symbol error accepted,
  2 rejected); symbol mapping including `0xB4 → (-1,-3,+3,+1)`.
- TYPE policy matrix: Packet, reserved Data Type, Scrambler, AES, reserved
  Encryption Type, Signed Stream rejected; reserved META type, reserved TYPE
  bits, and CAN values accepted.
- Session behavior: sequence gaps, wrap, end-of-stream, timeout after six
  missed periods, bad-sync frames not counted, undecodable frame resets
  timeout but withholds payload, wrong-sync frame does not reset timeout.
- TX transmission builder: single- and multi-frame symbol/byte loopback through
  the LSF and Stream decoders and receive session (LSF metadata/META, payloads,
  LICH_CNT cycling, FN wrap, end flag, EoT); late-entry LSF rebuild from TX
  LICH chunks; symbol-vs-byte frame equivalence; default, 256-symbol and
  non-byte-aligned preamble cases; output-capacity, argument, preamble, size
  overflow and unsupported-LSF policy errors.

Selected official test-vector constants embedded in `test_m17.c` come from
`M17-Project/m17-conformance` (vector data CC0-1.0, pinned to M17 spec 2.2.0).
During development the implementation was also cross-checked locally against
a wider slice of those vectors (Golay, convolutional encode, P1/P2 stream
puncturing, interleave/deinterleave, randomize/derandomize, callsign, LSF
encode/decode, robust LSF errors/CRC, stream encode/decode, robust stream
errors); BERT-specific puncturing was not implemented and is out of scope.

## Clean-room provenance and licensing

- Written from `docs/spec/clean-room/m17.md` and the primary public M17
  Protocol Specification 2.2.0 (`spec.m17project.org`, `M17-Project/M17_spec`)
  prose, tables, and equations, plus public CC0 test vectors from
  `M17-Project/m17-conformance`.
- No embedded specification C/MATLAB code listing was copied or transcribed.
- No GPL/third-party M17 stack was read or used (no Lyra, MMDVM/MMDVMHost,
  libm17, OpenRTX, pyM17, etc.).
- No Codec 2, LGPL, or other vocoder source is included. Decoded 128-bit
  Stream payloads (Voice 3200 as 128 bits; Voice+Data / 1600 as two 64-bit
  halves) are exposed raw for a future separately licensed external codec
  pack; the caller uses `type.data_type` to interpret them.
- All code here is original MIT-licensed work.

## Portability and memory

- C99 (`-std=gnu99` per Makefile, also clean with `-std=c99 -pedantic`), no
  heap allocation (`malloc`/`free` absent), no floating point, no static
  mutable state, no OS dependencies beyond `<string.h>`.
- Caller owns all buffers and state. Stack use is bounded and modest: the
  Viterbi trace is 512 bytes, and full frame decode paths use roughly 2 KiB of
  stack including temporaries. Intended to be suitable for later AT32F423
  integration, though no target memory/cycle budget has been measured yet.
- Bit-level APIs use unpacked `uint8_t` arrays (one bit per byte) for clarity;
  frame-level APIs use packed big-endian bytes matching on-air order.

## Remaining limitations

- **No vocoder or audio**: no Codec 2, no PCM/audio generation, no packet-loss
  concealment. Only raw payloads and metadata are provided.
- **No RF/PHY or capture path**: no 4FSK modulator/demodulator, RRC filter,
  symbol timing, clock recovery, HF6853 bridge, or on-air capture. The engine
  starts from hard symbols or 384-bit frames.
- **Protocol-only TX builder, receive-first**: `m17_tx_build_*()` generates
  clean protocol symbols/bytes for host loopback tests and future pack use.
  There is no audio/codec integration, RF modulator, PTT/key-up, transmit
  state machine, hardware validation, or regulatory TX path; the RT-4D bench
  firmware remains receive-only.
- **Modes**: Packet Mode and BERT Mode are not implemented. Stream LSF with
  Packet/Stream indicator 0 is reported as `M17_ERR_PACKET_MODE`.
- **Encryption/authentication**: Scrambler and AES streams are rejected as
  `M17_ERR_ENCRYPTED`; Signed Streams are rejected as `M17_ERR_SIGNED_STREAM`
  (authentication frames and ECDSA are not implemented). Reserved
  Data/Encryption Type values are rejected.
- **Golay policy is strict**: an uncorrectable LICH word rejects the whole
  Stream frame, even if the 272-bit contents happen to decode. Partial LICH
  fields/correction counts are still filled for diagnostics.
- **Viterbi is hard-decision** with erasure support only; no soft-decision
  metrics, list decoding, or parallel path reporting. Maximum 256 coded input
  steps (512 coded bits).
- **Late entry** is simple six-slot chunk collection. If META changes at a
  superframe boundary, chunks from different superframes can transiently
  produce a CRC failure until a consistent set arrives; the collector reports
  `M17_ERR_CRC` and retries as new chunks arrive. It does not track superframe
  alignment or update META after initial LSF validation.
- **Timeouts are caller-driven**: `m17_stream_rx_lost()` must be called once
  per missing 40 ms frame period; there is no internal timer. One session
  context handles one stream at a time.
- **Address decoding** renders standard, `@ALL`, and hash addresses only;
  non-hash extended addresses are reported as `M17_ERR_RESERVED_TYPE`.
- **Not yet bench-validated**: real over-the-air capture, clock tolerance
  (±100 ppm), polarity/deviation calibration, cadence windows, and target
  AT32F423 stack/cycle measurements remain open gates from the clean-room
  specification.
