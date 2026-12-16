<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# RT-4D HF6853 audio bridge host E2E test

Host-only end-to-end test of the RT-4D 8 kHz G.711 mu-law voice path:

```
synthetic 8 kHz PCM voice (40 x 10 ms frames)
  -> rt4d_ulaw_encode -> D1 08 tap payload (D1 08 + 80 mu-law bytes)
  -> rt4d_audio_tap_payload
  -> rt4d_audio_stream_capture (two 10 ms frames = one 20 ms / 160-sample block)
  -> pass-through block callback (mic PCM -> speaker PCM)
  -> mu-law encode -> 320-byte playback ring
  -> rt4d_audio_stream_pump / out callback (80-byte chunks, paced per frame)
  -> rt4d_audio_build_playback -> B5 opt 7 frame
  -> rt4d_baseband_parse check -> decode mu-law -> PCM sanity checks
```

The Makefile compiles the in-tree board sources directly with
`-DRT4D_HOST_TEST` (`boards/rt4d/audio_bridge.c`, `audio_stream.c`,
`baseband_rt4d.c`); nothing outside this directory is modified or copied.

## Commands

From `tools/e2e/audio_bridge/`:

```sh
make test    # build in build/ with cc -std=gnu99 -O2 -Wall -Wextra and run
make clean   # remove build/
```

## Files

| File | Purpose |
|---|---|
| `audio_bridge_e2e.c` | Self-contained host E2E test (179 checks). |
| `Makefile` | Builds against the in-tree board sources into `build/`. |
| `README.md` | This document. |

## What the test covers

- **G.711 mu-law:** standard reference vectors, positive/negative clipping,
  all 256 codes decode->encode->decode idempotence, and encode/decode
  round-trip over the synthetic voice with SNR, RMSE and level gates.
- **D1 08 capture payload:** valid parse/copy of `D1 08 + 80 bytes`, plus
  rejection of NULL, wrong length, wrong tag/option.
- **Full 40-frame (400 ms) chain:** D1 08 parse per frame, 20 ms block
  cadence, pass-through callback, 80-byte paced chunks (<=120 B5 opt 7 max),
  final flush, and decoded playback compared sample-for-sample with the
  direct G.711 result and original voice.
- **B5 opt 7 frame layout:** start byte `0x68`, cmd `0xB5`, b2/b3 `1/1`,
  big-endian payload length `1+len`, opt byte `0x07`, ulaw bytes, checksum
  parse, end byte `0x10`; 80-byte chunk -> 90-byte frame, 120-byte chunk ->
  130-byte frame, exact/short capacity, and invalid argument rejection.
- **B5 opt 5 mode builder:** mode 0/1 bytes and invalid argument rejection.
- **Flow control:** out callback returning 0 keeps bytes queued and retries;
  partial acceptance (30 of 80) advances only the accepted bytes with no
  reorder/loss; direct `pump()` drains 80/80/50-byte tails; over-reporting
  accepted > len is clamped.
- **Speaker off / route changes:** turning speaker PCM off discards queued
  bytes, suppresses pump/sends while the callback still runs; turning it back
  on resumes cleanly.
- **Playback ring bounds/overflow:** always-refusing baseband fills the
  320-byte ring; 13 further blocks are dropped and counted, pending never
  exceeds the ring bound, drained bytes match the first two blocks in order.
- **Lifecycle/stats:** NULL stream/callback/payload handling, counts-only
  (`out == NULL`), start/stop clearing partial mic and queued playback,
  stats reset on start, preserved counters/discard on stop, stop idempotence.

## Last host run

`make clean && make test` (Apple clang / macOS arm64):
```
G.711 direct: rms in=2547.5 out=2551.5 rmse=36.2 snr=36.94 dB level=0.013 dB
E2E playback: rms=2551.5 rmse=36.2 snr=36.94 dB level=0.013 dB (40 frames)
audio_bridge_e2e: 179 checks, 0 failures
```
Gates: SNR >= 30 dB, RMSE <= 5% of input RMS, |level| <= 1.0 dB, and e2e vs
direct G.711 SNR delta < 0.01 dB.

## Limitations / unconfirmed on hardware

- Host-only deterministic simulation: no real HF6853 UART/B5 FIFO ACK
  timing, USART3 pacing, ADC decimation, DAC interpolation, analog path,
  RF/PTT, or real-time scheduling. `RT4D_HOST_TEST` compiles the baseband
  frame code and stubs only the unrelated hardware link functions; the test
  supplies a synthetic out callback and block codec callback.
- The callback is a pass-through (`spk[i] = mic[i]`), so the path is checked
  for transparency, not for a real vocoder/codec or acoustic processing.
- Synthetic harmonic voice, not recorded speech; mu-law metrics are sanity
  gates and not an audio-quality claim.
- The HF6853 patch's 15 ms/360-sample half-slot output, FIFO free-count ACK
  handling in `audio_hal.c`/`audio_service.c`, and actual on-air audio remain
  covered only by the existing emulator/unit tests and pending bench tests;
  this test does not claim hardware audio verification.
- All files here are original MIT-licensed test code; no vendored source.
