<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# M17 Stream Mode + Codec 2 host voice-loop prototype

Host-only end-to-end test of the in-tree M17 protocol engine with the optional
external Codec 2 dependency:

```
8 kHz PCM (40 ms / 320-sample blocks)
  -> Codec 2 3200 encoder (2 x 20 ms / 160-sample / 64-bit frames)
  -> 16-byte M17 Stream payloads (two Codec 2 frames per M17 frame)
  -> core/m17 TX builder (preamble + LSF + Stream frames + EoT)
  -> core/m17 RX Stream session (LSF install, late-entry LSF rebuild)
  -> recovered 16-byte payloads -> Codec 2 3200 decoder -> PCM
  -> payload-transparency and audio sanity checks
```

The in-tree M17 engine (`core/m17`) is MIT-licensed. Codec 2 1.3.0 is an
external, separately licensed LGPL-2.1 dependency that is built out-of-tree
into `build/codec2` from `CODEC2_DIR`; no Codec 2 source is copied into this
directory or the repository.

## Commands

From the repository root, fetch the pinned external dependency once:

```sh
python3 tools/deps/fetch_codec2.py
```

Then from this directory:

```sh
make test    # build external Codec 2, compile and run the loopback test
make clean   # remove the test binary, objects and external build
```

The Makefile uses `cc -std=gnu99 -O2 -Wall -Wextra`, sets
`CODEC2_DIR` to `<repo>/build/deps/codec2` by default (override it to point
at another pinned Codec 2 tree), and links only the external static library
plus `-lm`.

## Files

| File | Purpose |
|---|---|
| `Makefile` | Builds external Codec 2 into `build/codec2`, then the test |
| `m17_voice_loop.c` | Host-only PCM -> Codec 2 -> M17 TX -> RX -> Codec 2 loop |

## Proven scope

`make test` result: **PASSED: 287 checks, 0 failures**.

- Codec 2 3200 setup verified (160 samples / 64 bits / 8 bytes per native
  frame, 2 frames per 16-byte M17 payload).
- M17 TX builder generated 528 bytes / 2112 hard symbols: 192 preamble +
  192 LSF + 8 x 192 Stream + 192 EoT; packed bytes matched the hard symbols
  and preamble/LSF/Stream sync/EoT checks passed.
- LSF decoded with destination `N0CALL`, source `W1AW`, META text, clear
  voice Stream TYPE.
- 8/8 Stream payloads recovered byte-exact in direct LSF mode; sequence
  numbers, FN/EoT, LICH_CNT, payload validity and session reset checked.
- Late-entry path rebuilt the LSF from LICH chunks and delivered frames
  5..7 byte-exact.
- TX guards rejected Packet mode and AES-encrypted Stream mode.
- PCM sanity over 8 frames: non-silent, RMS ratio range 0.734..1.540,
  frame-envelope correlation 0.851 (identical to the direct-Codec 2
  baseline), best-lag waveform correlation 0.223.

## Limitations

Synthetic host-only loop: no 4FSK/RRC waveform, no HF6853 patched baseband,
no B5 opt 7 mu-law audio bridge and no RF path. The audio metrics are loose
sanity gates for the synthetic voiced signal, not a speech-quality score:
Codec 2 3200 is parametric, so waveform correlation is low and only the
envelope/energy is expected to track. The external Codec 2 build and its
LGPL-2.1 notice obligations still apply to any firmware image or pack that
includes Codec 2 (see `docs/spec/rt4d-multimode-profiles.md` section 3).
