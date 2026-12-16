<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# D-STAR + MBE2400 host voice-loop E2E prototype

Host-only end-to-end test of the existing in-tree pieces:

```
8 kHz PCM (160-sample / 20 ms blocks)
  -> core/mbe MBE2400 encoder (72-bit / 9-byte voice frame)
  -> core/dstar TX builder (header, 72-bit voice, resync, slow data, termination)
  -> core/dstar one-shot + streaming RX parser
  -> recovered 72-bit voice frames
  -> core/mbe MBE2400 decoder
  -> PCM energy / correlation sanity checks
```

Nothing under `core/` is copied or changed. The Makefile compiles the
in-tree sources directly into this directory.

## Commands

From this directory:

```sh
make test    # build and run the loopback test
make clean   # remove the test binary and object files
```

The build uses `cc -std=gnu99 -O2 -Wall -Wextra`, enables the existing
`CONFIG_MBE2400=1` codec option, and links `-lm`.

## Files

| File | Purpose |
|---|---|
| `dstar_voice_e2e.c` | Host-only loopback test and PCM sanity checks. |
| `Makefile` | Builds the test against `../../../core/dstar`, `core/mbe` and `core/fec/golay.c`. |
| `README.md` | This document. |

## What the test proves

- **PCM input:** deterministic synthetic voiced vowel-like signal, 43 blocks
  of 160 samples at 8 kHz (860 ms). It has a slowly gliding ~125 Hz pitch,
  24 harmonics below 3.6 kHz, two formants and a slow amplitude envelope.
- **Encode:** each 160-sample block goes through `mbe2400_enc_frame`; each
  produced 9-byte frame passes `mbe2400_frame_unpack` with 0 FEC errors and a
  valid pitch code.
- **D-STAR TX:** `dstar_tx_build_transmission` builds 4915 bits:
  64-bit alternating preamble, `0x7650` frame sync, 660-bit coded header,
  43 x 96-bit frames, and the 48-bit termination pattern. Frame 0, 21 and 42
  carry the JARL resync word (`0xAAB468`); the other 40 carry per-frame
  scrambled slow data. Raw TX voice bits are checked against the MBE2400
  frame bits, and raw slow data is checked against `data XOR 70 4F 93`.
- **D-STAR RX:** `dstar_parse_transmission` returns `DSTAR_OK` with:
  - valid header, P_FCS/CRC, 41-octet raw header and flags;
  - callsigns `K1ABC G`, `W1AW C`, `CQCQCQ`, `N0CALL`, extension `7`;
  - exactly 43 frames, frame indices `0..42`, frame start bits
    `739 + 96*f`, 0 missing resyncs and 0 errors;
  - 3 resync frames at `0/21/42` classified as `DSTAR_RESYNC_JARL`;
  - 40 data-valid frames with exact slow data and raw scrambled bytes;
  - exact 9-byte voice payload recovery for every frame;
  - termination seen, `DSTAR_RX_DONE`, and all 4915 bits consumed.
- **Streaming RX:** `dstar_rx_init` / `dstar_rx_push_bit` on the same bits
  observes 1 header, 40 frame, 3 resync, 1 termination and 0 error events;
  streamed voice/slow-data frames agree with the one-shot parser and the
  parser finishes in `DSTAR_RX_DONE` with 43 frames decoded.
- **Decode:** all 43 recovered voice payloads decode through
  `mbe2400_dec_frame` with 0 FEC errors and 0 bad-frame repeats. The encoder
  and decoder `mbe2400_state_t` prediction states are bit-identical after the
  run.
- **PCM sanity over 41 active frames (frames 2..42, skipping codec startup):**
  - active RMS: input 4079.5, output 4079.0, level `-0.00 dB`
    (test gate: `|level| < 2 dB`);
  - frame-RMS envelope correlation: `0.973` at 0-frame lag
    (test gate: `> 0.9`);
  - best normalized waveform correlation: `0.712` at 124-sample lag
    (test gate: `> 0.5`).

Last run: `# PASSED: 7278 checks, 0 failures`.

## Provenance and licence audit caveat

This prototype adds only its own test, Makefile and README. It links existing
in-tree files and adds no DVSI binary, no external mbelib copy and no GPL
code. The in-tree MBE2400 code is not uniform in its provenance metadata and
must be audited before redistribution or firmware enablement:

- `core/dstar/*`, `core/mbe/mbe2400.c`, `mbe2400_frame.c`, `mbe.h`,
  `mbe_dsp.*`, `mbe_est.*`, `mbe_synth.c`, `mbe_tab.c`, `mbe_q.c` and
  `core/fec/golay.c` carry MIT headers.
- `core/mbe/mbe2400_tab.c` is marked `MIT AND ISC`; `core/mbe/THIRD_PARTY`
  and `LICENSES/ISC.txt` state that the 2400 bit/s codebooks in that file are
  rescaled from mbelib 1.3.0 (ISC, Copyright (C) 2010 mbelib Author).
- `core/mbe/mbe2400.h` and the specification text describe the frame/FEC and
  the codec as host tested but untested on air; D-STAR framing conventions in
  `core/dstar/README.md` also include capture-provisional items (resync form,
  POLARITY, P_FCS convention, scrambler coverage, preamble/termination).
- This directory does not perform a legal licence audit; confirm the mbelib
  ISC notice/attribution and the MIT/ISC file provenance with the project's
  licensing review before shipping any binary or enabling `CONFIG_MBE2400` in
  firmware.

## Limitations

- No GMSK modem, RF, channel, antenna, PTT, audio device or real-time path;
  the loop passes logical D-STAR bits directly from TX to RX.
- The PCM input is a synthetic harmonic test signal, not recorded speech or
  an audio corpus. The waveform correlation is modest (`0.712`) because the
  host MBE2400 synthesis uses regenerated voiced phases; the test keeps the
  waveform gate loose and relies on active RMS and frame-envelope correlation
  for level/tracking sanity.
- No interoperability or conformance claim against DVSI/AMBE hardware,
  off-air D-STAR captures, or other D-STAR implementations. The prototype
  only proves the in-tree host plumbing and 72-bit frame bit order.
- Only default TX config is exercised: 64-bit normal-polarity preamble, JARL
  resync word, 43 frames. Alternate preambles, inverted polarity, other resync
  variants, bit-error injection, truncation and concealment are covered by
  the existing `core/dstar/test_dstar.c` and `tests/host/mbe2400Test.c`, not
  repeated here.
- Slow data is arbitrary test bytes; no D-STAR text/GPS application decoding.
- Host-only stack/performance use is not characterised for embedded targets.
