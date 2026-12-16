<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# Host-only waveform / signal-chain prototype (M17, YSF, D-STAR)

Pure-C, libm-only host model of the clean-room TX/RX waveform layer needed for
HF6853 cave work. It is derived from the primary standard facts recorded in:

- `docs/spec/clean-room/m17.md`
- `docs/spec/clean-room/ysf.md`
- `docs/spec/clean-room/dstar.md`
- `docs/spec/rt4d-multimode-tx.md`
- `docs/spec/rt4d-multimode-e2e-plan.md`

**Boundary:** this is a host signal-processing prototype only. It is **not** a
patched HF6853 image, does **not** generate or emit RF, has no PTT/key-up path,
and is **not** hardware, emulator, spectrum-analyzer, or over-the-air validation.
All waveform output is numerical double-precision arrays in memory. No GPL/Lyra
code, tables, identifiers, or comments were used, and no files outside
`tools/e2e/waveform/` are modified.

## Commands

From this directory:

```sh
make test    # build with cc -std=gnu99 -O2 -Wall -Wextra and run all checks
make clean   # remove build/ (binary and objects)
```

The binary is placed at `build/waveform_e2e`; the only link dependency is `-lm`.

## Model parameters

Common host sample rate: **24 kSa/s**, 5 samples/symbol at 4800 sym/s (matching
the HF6853 TX-cave sample grid; no fractional resampler).

| Mode | Waveform | Shaping / modulation | Deviation levels |
|---|---|---|---|
| M17 | 4FSK, 4800 sym/s | RRC `alpha=0.5`, 41 taps (span 8 symbols) | `+/-0.8, +/-2.4 kHz` (`dev_unit=800 Hz`) |
| YSF / C4FM | 4FSK, 4800 sym/s | RRC `alpha=0.2`, 51 taps (span 10 symbols) | wide `+/-0.9, +/-2.7 kHz`; narrow `+/-0.45, +/-1.35 kHz` |
| D-STAR DV | GMSK, 4800 bit/s | Gaussian frequency shaping `BT=0.5`, `h=0.5`, 31 taps (span 6 symbols) | `+/-1.2 kHz` peak, logical `1` = positive deviation |

RRC filters are symmetric, normalised to unit DC gain, and used as matched
filters on RX (`energy = sum taps^2` normalisation gives symbol-centre values in
Hz). The YSF `alpha=0.2` filter uses 51 taps rather than 41 because the longer
RRC tails otherwise leave noticeable truncated-filter ISI (about 0.3% max
single-lag ISI versus 1.9% at 41 taps). The tables are stored as doubles here;
the real HF6853 cave would use fixed-point/tables after bench calibration.

Dibit mapping matches the clean-room engines for both 4FSK modes:
`00->+1, 01->+3, 10->-1, 11->-3` (MSB-first). D-STAR polarity follows
`dstar.md` §3 (logical `1` positive frequency deviation, `0` negative).

## What the test covers

1. **RRC properties / occupied bandwidth**
   - 41/51-tap FIR, symmetry, unit DC gain, finite energy.
   - Hann-windowed DFT of a modulated random stream: energy within the nominal
     RRC cutoff `Rs*(1+alpha)/2` (`+/-3600 Hz` for M17, `+/-2880 Hz` for YSF)
     and within the M17 9 kHz channel (`+/-4500 Hz`).
   - Bandwidth ordering: `alpha=0.5` has less energy inside `+/-2880 Hz` than
     `alpha=0.2`.

2. **M17 RRC 4FSK**
   - Mapping: byte `0xB4` -> symbols `(-1,-3,+3,+1)` and dibit table check.
   - Polarity/levels: explicit `+3,+1,-1,-3` sequence yields
     `+2400,+800,-800,-2400 Hz` within truncated-filter tolerance.
   - Noise-free deterministic 1500-symbol round-trip through TX waveform,
     matched filter, and 4-level slicer (thresholds `0, +/-2` deviation units).
   - AWGN in the frequency-deviation domain: 0 symbol errors at 28 dB SNR;
     20 dB SNR gives a graceful SER below 10% (printed).

3. **YSF C4FM**
   - Spec FS vector: 40-bit `0xD471C9634D` -> the documented 20 symbols
     `-3,+3,+3,+1,+3,-3,+1,+3,-3,+1,-1,+3,+3,-1,+1,-3,+3,+1,-3,+3`.
   - Noise-free wide and narrow 1500-symbol round-trips with level checks.
   - AWGN 28 dB: 0 symbol errors for both wide and narrow; wide at 20 dB has
     SER below 10% (printed).

4. **D-STAR GMSK**
   - Gaussian filter properties (31 taps, symmetric, positive, unit DC gain).
   - Baseband phase/frequency waveform from NRZ bits, quadrature I/Q generation,
     and quadrature FM discriminator (`atan2` cross/dot I/Q products).
   - Discriminator recovers the TX frequency waveform (max error printed).
   - Bit polarity: all-ones gives `+1200 Hz`, all-zeros gives `-1200 Hz` on TX
     frequency, discriminator, and MF sign; all bits recovered.
   - Clean-room opening vector: 64 alternating preamble bits (starting `1`) plus
     15-bit frame sync `0x7650` (MSB-first) -> 0 bit errors.
   - Noise-free 1500 random bits through float path and through **4-bit signed
     soft discriminator samples** (two's complement `-8..+7`, 24 kSa/s, full
     scale `+/-2400 Hz` -> 1 LSB ~343 Hz) followed by host Gaussian matched
     filtering and sign slicing: 0 bit errors both ways.
   - AWGN added in the discriminator-frequency domain: 0 bit errors at 10 dB
     SNR (float and 4-bit soft); at 0 dB SNR BER remains ~4% for both paths
     (printed), showing graceful, polarity-consistent degradation.

All tests use fixed RNG seeds and run in well under a few seconds. Output ends
with `Summary: N passed, M failed`; the exit status is non-zero on any failure.

## Files

| File | Purpose |
|---|---|
| `waveform_e2e.c` | Self-contained waveform model, TX/RX functions, checks, RNG. |
| `Makefile` | Builds `build/waveform_e2e` with `cc -std=gnu99 -O2 -Wall -Wextra -lm`. |
| `README.md` | This document. |

## Limitations / not covered

- **Host model only:** no HF6853 firmware/cave patch, no BekenEmulator run, no
  fixed-point or cycle/RAM/flash measurement, no RF deviation/spectrum/PA test,
  no over-the-air capture. Hardware and emulator validation remain separate gates.
- **Symbol layer only:** no M17 LSF/stream framing/CRC/FEC, no YSF FICH/DCH/VCH
  or FS-preamble framing beyond the FS vector, no D-STAR header/convolution/
  interleaving/scrambling/resync frames, and no voice codecs. The Makefile does
  not compile `core/m17`, `core/ysf`, or `core/dstar`; mappings and FS vectors
  are checked directly against the clean-room specs.
- **Known timing only:** RX assumes symbol centres at the known
  TX+RX filter delay; there is no timing recovery, clock offset, or symbol-rate
  error modelling.
- **Baseband simplified channel:** M17/YSF noise is added to the frequency
  waveform before the matched filter; D-STAR noise is added to discriminator
  frequency samples after I/Q demodulation. No RF/IF filtering, carrier offset,
  phase noise, multipath/fading, adjacent-channel interference, or AGC/level
  quantisation is modelled.
- **D-STAR soft path rate:** the 4-bit soft quantiser runs at 24 kSa/s (5
  samples/symbol) per the allowed option, not the 9.6 kSa/s x 4-bit = 38.4 kbps
  serial path in `rt4d-multimode-e2e-plan.md`; serial framing/decimation to
  9.6 kSa/s and clock recovery on the AT32 are future work.
- **Filter truncation / double precision:** truncated RRC filters leave small
  residual ISI (visible in the printed level errors, especially YSF wide);
  double arithmetic is used, so fixed-point coefficient quantisation and
  dynamic range are not validated.
- **D-STAR constants:** `h=0.5`, `BT~0.5`, filter truncation and deviation are
  working/secondary values pending capture gate G4 in `dstar.md`.
- **No transmit authority:** nothing here enables packet/PTT/key-up or on-air
  transmission; the bench radio remains receive-only until separate authorized
  testing with a dummy load and regulatory review.
