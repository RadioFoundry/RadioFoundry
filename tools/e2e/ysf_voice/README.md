<!-- SPDX-License-Identifier: MIT -->
# YSF DN host payload loop

Host-only end-to-end round-trip for the RadioFoundry Yaesu System Fusion (YSF)
DN path using the in-tree MIT clean-room `core/ysf` engine:

synthetic opaque 49-bit AMBE+2 payloads -> `core/ysf` TX frame builders
(header + V/D type 1/type 2 voice frames + terminator) -> 960-bit frames /
480 hard-decision dibits -> `core/ysf` RX frame parser -> FICH fields, DCH
callsigns/metadata, and recovered 49-bit VCH/VeCH payloads.

**YSF voice is opaque here.** There is no AMBE/AMBE+2 codec, DVSI code, codec
table, or audio path in this test. The 49-bit half-rate voice payloads are
synthetic bit vectors that only exercise protocol framing and extraction. Real
YSF voice remains opaque pending an HF6853 vocoder tap or a licensed external
vocoder module.

There is no RF, C4FM modulator/demodulator, audio device, PTT, firmware, or
over-the-air path. TX and RX run in one host process.

## Files

| File | Purpose |
|---|---|
| `ysf_voice_loop.c` | Self-contained test program (MIT, no test framework) |
| `Makefile` | `make test` / `make clean`; compiles `core/ysf/ysf.c` unmodified |
| `README.md` | This file |

All build output goes to `build/` in this directory and is removed by
`make clean`.

## Build and test

```sh
cd tools/e2e/ysf_voice
make test      # cc -std=gnu99 -O2 -Wall -Wextra ...; builds and runs build/ysf_voice_loop
make clean     # rm -rf build
```

No external libraries or codec sources are needed. `../../../core/ysf/ysf.c`
and `core/ysf/ysf.h` are compiled directly from the repository tree via
`-I../../../core/ysf`.

Last host run (Apple clang 21.0.0, macOS arm64): **630 checks, 0 failures**,
10 frames built and 10 frames parsed.

| Section | Checks | Failures |
|---|---:|---:|
| Wide (DEV=0) V/D type 1 DN stream: HC + 4 voice + TC | 390 | 0 |
| Narrow (DEV=1) V/D type 2 DN stream with radio-ID header | 175 | 0 |
| Type-2 VCH(72)+VeCH(32) protection | 10 | 0 |
| Guards, metadata forcing and rejection paths | 55 | 0 |
| **Total** | **630** | **0** |

## What the loop covers

1. **Wide stream (`DEV=0`, V/D type 1 DN)**: header (HC) + 4 voice frames +
   terminator (TC), parsed as 480 dibits via `ysf_frame_parse_dibits()` and
   also as 960 bits via `ysf_frame_parse()`.
   - HC carries callsigns `ALL` / `W1AW` / `K1ABC` / `N0CALL`, checked byte
     exact and via `ysf_field_to_cstr()`.
   - 4 voice frames x 5 blocks = 20 distinct synthetic 49-bit payloads, each
     checked bit exact for `voice_halfrate[]`, the 49-bit prefix of
     `voice_vch[]`, and the caller-supplied 23 opaque FEC bits.
   - DCH extraction by frame number: FN=0 CSD1 dest+src, FN=1 CSD2
     downlink+uplink, FN=2 CSD3 rem1..rem4, FN=3 raw text data.
   - Per-frame FICH metadata (`fi/cs/cm/bn/bt/fn/ft/rsv/dev/mr/voip/dt/sql/sc`),
     FICH CRC/Golay/Viterbi metric, kind transitions, and frame counts.
   - Builders force FI/DT despite deliberately wrong input fields.
2. **Narrow stream (`DEV=1`, V/D type 2 DN)**: HC with Call Mode CM=01
   (Radio ID area = 5-byte destination ID `DST01` + 5-byte source ID `SRC02`)
   + 2 type-2 voice frames + TC.
   - 10 further distinct 49-bit payloads; `voice_ok`, zero mismatch counts,
     `voice_halfrate[]`, and bit-exact `voice_vch[]`/`voice_vech[]` recovered
     against `ysf_voice_type2_encode()`.
   - DCH(200) 80-bit extraction: FN=0 destination, FN=1 source.
   - Single fixed-bit corruption in a type-2 block: frame still parses, DCH
     stays valid, `voice_ok[0]=0`, other blocks valid, and the 49 best-effort
     voice bits are preserved.
3. **Type-2 protection directly**: encode/decode round-trip, one flipped
   triplicated bit gives `mismatch=1` while majority voting restores the
   original 49 bits, flipped fixed tail bit returns `YSF_ERR_FIXED_BIT`, and
   NULL arguments return `YSF_ERR_ARG`.
4. **Wide/narrow DEV behavior**: the FICH `dev` bit round-trips as 0 (wide)
   on every wide-stream frame and 1 (narrow) on every narrow-stream frame.
   The protocol engine starts at bits/dibits and does not model the C4FM
   deviation frequencies (+900/-900 Hz wide vs +450/-450 Hz narrow), so no
   actual RF deviation is simulated.
5. **Guards and rejection paths**:
   - NULL output/field/data/voice/FEC arguments on all HC/TC/type1/type2/
     Data FR/Voice FR/Voice FR sub-header builders return `YSF_ERR_ARG`.
   - `ysf_frame_build_cc_voice_fr()` rejects FN=0/FT=1 (CC0 sub-header) with
     `YSF_ERR_ARG`.
   - Parser NULL arguments, wrong bit length, wrong dibit count return
     `YSF_ERR_ARG`.
   - Corrupted frame sync word returns `YSF_ERR_SYNC`.
   - FICH CRC mismatch returns `YSF_ERR_FICH_CRC`; a 4-error FICH Golay word
     returns `YSF_ERR_UNCORRECTABLE`.
   - DCH CRC failure does not reject the frame: `ysf_frame_parse()` returns
     `YSF_OK` with `dch_ok[0]=0`, `dch_ok[1]=1`, CSD2 still extracted from the
     good unit, and best-effort DCH data preserved.
   - Bit pack/unpack helper round-trip.

## Limitations

- **No vocoder / no audio**: voice payloads are opaque 49-bit synthetic bits.
  No encode/decode of speech, no HF6853 vocoder tap, no AMBE+2 tables or DVSI
  code, and no audio/intelligibility claim. Real YSF voice remains pending an
  HF6853 vocoder tap or a licensed external vocoder module.
- **Host-only / no RF**: no C4FM modulation/demodulation, deviation shaping,
  channel model, bit errors, timing/clock recovery, squelch, audio device,
  PTT, or hardware/over-the-air validation. Wide/narrow only exercises the
  FICH `dev` flag round-trip.
- **Clean channel protocol loop**: type-1 VCH voice+FEC bits are opaque and
  passed through unchanged (the engine does not FEC-correct type-1 voice);
  negative FICH/DCH tests are deterministic single-frame injections, not a
  channel simulation.
- **Scope**: HC/TC and V/D type 1/type 2 DN voice frames are looped. Data FR,
  Voice FR, and Voice FR sub-header builders are only exercised for argument
  guards, not full round-trip streams.
- **Radio ID mode**: CM=01 header extraction is verified as raw 10-byte
  destination-area bytes (5-byte dest ID + 5-byte source ID) per the engine
  API; no radio-ID registry or higher-layer behavior is tested.
- **No firmware integration**: not wired into the RT-4D build or any mode
  pack, and makes no real-time or target-memory claims.

## Licensing

- `core/ysf` is MIT-licensed clean-room code and is compiled unmodified.
- This directory's `ysf_voice_loop.c`, `Makefile`, and `README.md` carry
  `SPDX-License-Identifier: MIT` headers and contain no third-party vocoder or
  DVSI code.
- `build/` artifacts are local and deleted by `make clean`.
