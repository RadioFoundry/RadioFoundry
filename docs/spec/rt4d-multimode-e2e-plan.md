# RT-4D multi-mode end-to-end development plan

Status: active plan. Target: complete **host → BekenEmulator → receive-only hardware**
end-to-end development for M17, YSF DN, D-STAR DV and the HF6853 TX/RX signal chain,
then integrate each protocol as an optional Radio mode pack. The current bench RT-4D
remains receive-only; no RF transmit is enabled on it.

## End-to-end layers

For each protocol, "end-to-end" means all five layers pass:

1. **Protocol TX/RX (host):** complete transmission builder (preamble/framing/FEC/
   interleave/scrambling/termination) ↔ receive engine parse, with known payloads/fields.
2. **Voice/audio (host):** codec encode/decode or opaque payload loop, 8 kHz PCM ↔
   20 ms/40 ms frames ↔ HF6853 B5 opt 7 μ-law playback/capture.
3. **HF6853 signal chain (emulator):** shared patched HF6853 + BekenEmulator tests for
   the actual waveform and serial protocol:
   - 4FSK TX/RX with RRC shaping/polarity/deviation for M17/YSF (hard/soft symbols).
   - Quantized soft discriminator samples to AT32 for D-STAR GMSK (and dedicated
     slicer fallback), plus GMSK TX waveform generation in the TX cave.
   - Audio B5 opt 7 playback/capture pacing, FIFO-free flow control, no underruns.
4. **Mode pack + UI/loader (target/emulator):** pack manifest/CRC/API, compressed pack
   load/fallback, Prompt/Auto-swap/Selected-modes policy, VFO detection prompt/display,
   Mode dialog entries, channel-selected mode loading.
5. **Bench receive-only validation:** RT-4D receives synthetic/Lyra DM-32UV transmissions,
   host diagnostics/capture; later authorized transmit validation on a separate radio
   with dummy load/spectrum check.

## Protocol milestones

### M17 (first)

- **Host:** TX transmission builder (preamble + LSF + Stream frames + EoT) ↔ RX loopback;
  add Codec 2 3200 encode/decode via the pinned external LGPL dependency (`CODEC2_DIR`).
- **Emulator:** 4FSK 4800 sym/s RRC α=0.5 TX/RX loopback, polarity/deviation calibration;
  8 kHz Codec 2 PCM ↔ μ-law B5 opt 7 playback loop.
- **Pack:** `Radio/M17` manifest, mode policy/prompt/auto-swap, codec module boundary;
  live RX validation against DM-32UV Lyra or synthetic captures.
- **Open:** Codec 2 target CPU/RAM/stack; HF6853 audio playback hardware check.

### YSF DN (second)

- **Host:** full TX frame builders (HC/TC/CC type1/type2) ↔ RX loopback; AMBE+2 voice
  payloads treated as opaque until the HF6853 vocoder route is proven.
- **Emulator:** C4FM 4800 sym/s RRC α=0.2 wide/narrow TX/RX, FICH/DCH/VCH parsing;
  HF6853 `0x52/0x53/0x54` vocoder capture/injection path (or internal-routine cave hook)
  tested in the emulator.
- **Pack:** `Radio/YSF` with clear-only policy, AMBE+2 module/licence boundary, voice
  fallback boundary; capture-driven validation.

### D-STAR DV (third)

- **Host:** complete TX transmission builder (header + coded/interleaved/scrambled
  frames + resync/termination) ↔ RX loopback; MBE2400 encode/decode audit using
  `core/mbe`/optional separately noticed module.
- **Emulator:** soft discriminator sample path (e.g. 9.6 kSa/s × 4-bit = 38.4 kbps over
  115200) → AT32 GMSK matched filter/clock recovery; GMSK TX waveform generation in the
  HF6853 TX cave (4800 bit/s symbol input, Gaussian shaping); MBE2400 PCM → μ-law audio.
- **Pack:** `Radio/D-STAR` with clear-only policy and MBE module notice; capture-driven
  validation against DM-32UV Lyra/D-STAR transmitter.

## Firmware integration gates

- Memory: measure pack/engine/codec footprints against the 48 KB SRAM budget; move
  Configure/Diagnostics UI to compressed overlays; validate 4 KB voice-state overlay lend.
- Storage/loader: compressed pack store, CRC/version/API checks, power-loss recovery,
  Radio fallback; validate external SPI NOR before using it for packs.
- UI/link: detection prompt/display, `KEY_F2` Mode dialog Radio/Configure/Diagnostics +
  optional packs, policy setting, channel/profile selection, no swaps during calls/TX.
- Safety: receive-only build refuses TX; TX capability flags and PTT/band/power/timeout
  enforcement added only for authorized test builds; no encrypted TX on amateur bands.

## Current host prototype status

- M17 Stream + Codec 2 3200: `tools/e2e/m17_voice/` (287 checks; external
  Codec 2 1.3.0 built out-of-tree; no waveform/RF path).
- D-STAR DV + in-tree MBE2400: `tools/e2e/dstar_voice/` (7278 checks;
  header/voice/slow-data/resync/termination loop; no GMSK/RF path).
- YSF DN opaque payload loop: `tools/e2e/ysf_voice/` (630 checks; wide/narrow
  type-1/type-2 header/voice/terminator framing, callsigns, DCH/FICH and
  49-bit VCH payload transparency; no AMBE+2 codec/audio/C4FM path).
- RT-4D HF6853 audio bridge: `tools/e2e/audio_bridge/` (179 checks; 8 kHz
  PCM <-> G.711 mu-law <-> D1 08 capture / B5 opt 7 playback with flow
  control and ring bounds; no UART/DAC/hardware validation).
- RRC 4FSK / GMSK waveform model: `tools/e2e/waveform/` (28 checks; M17
  RRC alpha=0.5 4FSK, YSF RRC alpha=0.2 wide/narrow C4FM, D-STAR GMSK
  h=0.5/BT~0.5 with quadrature discriminator and 4-bit soft samples at
  24 kSa/s; no HF6853 cave/emulator/RF validation or timing recovery).
- Mode profiles / pack policy / loader / LZ4 expansion: `core/mode/` with
  `modePackTest`, `modeLoaderTest`, `modeProfileTest`, `modeSwitchTest`; Mode
  dialog rows and packed RT-4D settings profile persisted in firmware.

## Suggested execution order

1. Finish host TX builders + round-trip tests for M17/YSF/D-STAR (in progress).
2. Add codec/audio host loops: M17 Codec 2 external; D-STAR MBE2400; YSF HF6853 tap.
3. Emulator: build shared soft-sample RX cave and shaped TX waveform modes; test
   each protocol loopback in BekenEmulator (receive + transmit).
4. Integrate `Radio/M17`, then `Radio/YSF`, then `Radio/D-STAR` packs with policy/UI and
   measure target RAM/flash.
5. Receive-only bench validation with DM-32UV running Lyra; authorized TL test later.
