<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# M17 Stream Mode + Codec 2 3200 host voice loop

Host-only end-to-end prototype for the RadioFoundry M17 voice path: synthetic
8 kHz PCM -> Codec 2 3200 -> 128-bit M17 Stream payloads -> `core/m17` TX
builder (preamble + LSF + Stream frames + EoT) -> `core/m17` RX Stream session
-> 128-bit payloads -> Codec 2 3200 -> decoded PCM sanity checks.

There is no RF, modulator/demodulator, audio device, PTT, firmware, or
over-the-air path here. It is a deterministic host loopback test of the
protocol engine and the external codec boundary.

## Files

| File | Purpose |
|---|---|
| `m17_voice_loop.c` | Self-contained test program (MIT, no test framework) |
| `Makefile` | `make test` / `make clean`; builds external Codec 2 locally |
| `README.md` | This file |

All build output goes to `build/` in this directory, which is already ignored
by the repository's top-level `build/` rule. `make clean` removes it.

## Requirements

- A C compiler and `make` (`cc -std=gnu99 -O2 -Wall -Wextra`).
- CMake (used only to build the external Codec 2 static library out-of-tree).
- External Codec 2 **1.3.0** source, not vendored in this repository. From the
  repository root:

  ```sh
  python3 tools/deps/fetch_codec2.py     # -> build/deps/codec2 (LGPL-2.1)
  ```

  The fetch script pins `drowe67/codec2` tag `1.3.0` with SHA-256
  verification. Override the source location with
  `make CODEC2_DIR=/path/to/codec2 test` if needed.

`core/m17/m17.c` and `core/m17/m17.h` are compiled unmodified from
`../../../core/m17/` (not copied).

## Build and test

```sh
cd tools/e2e/m17_voice
make test      # configures/builds build/codec2/src/libcodec2.a, then builds
               # and runs build/m17_voice_loop
make clean     # removes build/ (objects, test binary, Codec 2 build tree)
```

`CODEC2_DIR` defaults to `../../../build/deps/codec2`. The Makefile configures
Codec 2 with `cmake -S "$(CODEC2_DIR)" -B build/codec2
-DBUILD_SHARED_LIBS=OFF -DCMAKE_BUILD_TYPE=Release -DUNITTEST=OFF` and builds
only the `codec2` static library target, then links it with `-lm`.

Last host run (Apple clang 21.0.0, macOS arm64, Codec 2 1.3.0): **287 checks,
0 failures**. A clean `make clean && make test` took about 3.3 s, including the
external Codec 2 configure/build.

## What the loop does

1. **Signal**: 8 blocks of 40 ms / 320 samples at 8 kHz (320 ms total). Each
   block is a deterministic harmonic voiced signal with its own fundamental
   (115..165 Hz), two formant-like resonances, and a smooth RMS envelope
   (`{0.25, 0.40, 0.60, 0.85, 1.00, 0.80, 0.55, 0.35}` x 5000 RMS target).
2. **Codec 2 3200 encode**: Codec 2 3200's native frame is 160 samples / 64
   bits / 8 bytes (20 ms at 8 kHz), so each 320-sample M17 block is encoded as
   two native frames and packed MSB-first into one 16-byte (128-bit) M17
   Stream payload. The test checks those native dimensions at runtime.
3. **M17 TX**: LSF with DST `N0CALL`, SRC `W1AW`, TYPE = Stream / Voice /
   unencrypted / unsigned / META text, META `"M17 VOICE E2E"` (zero-padded).
   `m17_tx_build_bytes()` and `m17_tx_build_symbols()` produce the full
   transmission: 192-symbol preamble, LSF frame, 8 Stream frames, 192-symbol
   EoT. `start_seq = 0x7FFD` wraps across `0x7FFF -> 0x0000`; `LICH_CNT` runs
   `0..5, 0, 1`; the final frame carries the end-of-stream bit. Total:
   **528 bytes / 2112 hard symbols** (preamble 192 + LSF 192 + 8 x 192 Stream
   + EoT 192).
4. **TX framing checks**: preamble and EoT validation, byte-level `0x77`
   preamble, LSF sync `0x55F7`, Stream sync `0xFF5D`, EoT `0x55 0x5D` x 24,
   and exact equivalence between hard-symbol output packed via
   `m17_symbol_to_dibit()` and the TX byte output.
5. **M17 RX (direct LSF)**: `m17_lsf_frame_decode_stream()` decodes the LSF
   frame; fields, TYPE, META, and callsign text are checked. The LSF is
   installed with `m17_stream_rx_set_lsf()`, then each Stream frame is fed to
   `m17_stream_rx_frame()`. For all 8 frames the event must be
   `payload_valid`/`M17_OK` with the expected FN sequence (including wrap),
   LICH counter, end-of-stream flag, zero gaps/errors, and a 16-byte payload
   identical to the encoder output. Session counters are checked before the
   final frame; the final EoS frame releases its payload and resets the
   session.
6. **M17 RX (late entry)**: a second session receives the same Stream frames
   without a prior LSF. Frames with `LICH_CNT 0..4` return
   `M17_ERR_LATE_ENTRY` and withhold payload; frame `LICH_CNT 5` rebuilds the
   30-byte LSF from the six LICH chunks and delivers frames 5..7 with
   `lsf_from_late_entry`.
7. **Codec 2 decode and sanity**: the received payloads are decoded with a
   fresh Codec 2 3200 decoder and compared against the input signal using
   non-silence, RMS ratio, envelope correlation, and best-lag waveform
   correlation checks. A direct Codec 2 decode without M17 is also computed as
   a baseline reference.

## Proven scope and metrics

Protocol and transport (all checked on every run):

- TX/RX round trip through the public `core/m17` TX and RX/session APIs with
  unmodified `core/m17/m17.c`.
- Preamble, LSF sync, Stream syncs, EoT, LSF metadata/callsign, payload
  bit-exactness, FN sequence wrap, `LICH_CNT` cycling, EoS reset, session
  counters, and LICH-based late entry.
- TX builder guards: output capacity too small returns `M17_ERR_RANGE`;
  Packet-mode LSF returns `M17_ERR_PACKET_MODE`; AES-encrypted LSF returns
  `M17_ERR_ENCRYPTED`.

Codec sanity results from the last run (thresholds in parentheses):

| Metric | Observed | Pass gate |
|---|---|---|
| Decoded 40 ms block RMS | 1096.6 .. 5323.8 (mean 3274.3) | every block >= 500 |
| Decoded/input RMS ratio per 40 ms block | 0.734 .. 1.540 | 0.50 .. 2.00 |
| Total decoded/input RMS ratio | 1.099 | 0.65 .. 1.50 |
| Envelope Pearson correlation, 40 ms blocks | 0.8505 | >= 0.80 |
| Envelope Pearson correlation, 20 ms native frames | 0.8294 | >= 0.75 |
| Waveform Pearson correlation, zero-lag | -0.0134 | reported only |
| Waveform Pearson correlation, best lag | +0.2226 at +46 samples (+5.8 ms) | >= 0.15 |

The M17 layer is transparent to the 128-bit payloads: every received payload
matches the encoded payload byte-for-byte (also true through late entry), and
the received-payload decode matches the direct Codec 2 baseline in total RMS
and envelope correlation in this run.

Why the waveform correlation numbers look like this:

- Codec 2 3200 is a parametric vocoder: it re-synthesizes a waveform from
  pitch/energy/LSP parameters, so zero-lag sample correlation is near zero and
  the best lag is a few milliseconds. Envelope/RMS tracking is the meaningful
  signal sanity check here, with best-lag waveform correlation as a secondary
  check.
- Codec 2 uses a process-global PRNG for unvoiced phase synthesis, so two
  decode passes of the same payloads are not guaranteed to be bit-identical
  even though the payloads are. The test therefore does not require
  bit-identical PCM between the baseline decode and the RX decode.

## Limitations

- **Host-only, no RF/audio**: no 4FSK modulator/demodulator, RRC filter,
  channel model, symbol timing/clock recovery, RF impairments, squelch, audio
  device, PTT, or hardware/over-the-air validation. TX and RX run in the same
  process on the same host.
- **Synthetic signal, not real speech**: fixed 8-frame / 320 ms harmonic
  voiced signal; no speech corpus, noise, multiple voices, or intelligibility
  / MOS / POLQA scoring. The correlation gates are loose sanity checks, not a
  vocoder quality claim.
- **Single clean path**: no bit errors, erasures, dropped frames, late entry
  with partial errors, timeout/concealment, or FEC stress testing. Only
  Codec 2 3200 and unencrypted, unsigned M17 Stream Voice are exercised
  (no Voice+Data 1600 split, Packet, BERT, encryption, or signed streams).
- **Codec 2 3200 framing**: each M17 40 ms payload carries two native 20 ms
  Codec 2 frames; the test asserts this layout from the Codec 2 1.3.0 API.
  Other Codec 2 versions or build options could change behavior.
- **Metrics depend on decoder PRNG state**: the synthetic signal produces
  some unvoiced frames, so exact sample correlations can differ slightly with
  Codec 2 version/platform or call order. Thresholds were chosen with margin
  on the pinned 1.3.0 build.
- **No firmware integration**: this is not wired into the RT-4D build or any
  mode pack, and makes no real-time or target-memory claims.

## LGPL / licensing boundary

- `core/m17` is MIT-licensed and contains no Codec 2 source. It is compiled
  here directly from `core/m17/m17.c` without modification.
- Codec 2 1.3.0 is **LGPL-2.1** (see `COPYING` in the external source tree and
  `LICENSES/LGPL-2.1.txt` in the repository). Its source lives only in the
  external `build/deps/codec2` tree fetched by `tools/deps/fetch_codec2.py`;
  it is **not copied** into this directory or anywhere in the repository.
- `make test` builds Codec 2 out-of-tree in `build/codec2/` and statically
  links `libcodec2.a` into the local `build/m17_voice_loop` test binary. Both
  are local build artifacts and are deleted by `make clean`.
- The test harness files in this directory (`m17_voice_loop.c`, `Makefile`,
  `README.md`) are original MIT-licensed work; no upstream Codec 2 code is
  transcribed into them.
- Do not ship `build/m17_voice_loop` or a firmware/pack statically linked with
  Codec 2 without meeting LGPL-2.1 obligations: include the license text and
  copyright notices, provide Codec 2 corresponding source (including any
  modifications) or a valid written offer, and preserve relinking/replacement
  rights (for example relocatable objects or a separately replaceable codec
  module/pack). See `tools/deps/README.md`. This is an engineering note, not
  legal advice.
