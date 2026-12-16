# RT-4D custom digital-mode transmit path (design only)

Status: **TX design / host-and-emulator phase**. The current bench RT-4D remains
**receive-only**; no RF transmit path, PTT action, or hardware key-up is enabled
for M17, YSF, D-STAR or experimental data modes. Any on-air TX test needs a
separate authorized radio/dummy-load/regulatory setup.

## 1. What already exists

- Clean-room receive engines under `core/m17`, `core/ysf`, `core/dstar` include
  test-oriented encoders for their protocol frames: M17 CRC/LSF/stream frames,
  YSF FICH/DCH/VCH encoders, D-STAR header/convolution/interleave/scrambler.
- HF6853 TX cave currently emits zero-order-hold 4FSK samples from a caller
  supplied symbol stream at 24 kSa/s (B5 options 2/3/5), 5 samples/symbol at
  4800 sym/s or 10 at 2400 sym/s; B5 opt 7 plays 8 kSa/s μ-law audio through
  the DAC. These paths are emulator-tested (P25/NXDN loopbacks); real RF
  deviation/power/PA behavior must be bench-calibrated only on an authorized
  transmitter.

## 2. Per-mode TX requirements

### M17

- Protocol: build preamble (>= 192 symbols alternating outer symbols), LSF sync
  `0x55F7` + LSF frame, Stream sync `0xFF5D` + Stream frames, EoT marker.
- Voice: Codec 2 3200 encoder as an optional external LGPL-2.1 module fetched
  via `tools/deps/fetch_codec2.py` (same dependency/notice boundary as RX);
  128-bit voice frame per 40 ms. Voice+Data 1600 later if desired.
- Modulator: 4800 sym/s 4FSK, RRC alpha 0.5, ±0.8/±2.4 kHz deviation; polarity
  fixed. Current ZOH TX cave is insufficient for spectrum/RRC; add RRC
  pulse-shaping table/FIR in the cave or a shaped-waveform output mode.
- Optional AES-CTR stream encryption exists in the standard but must not be
  enabled for amateur use; DoS/regulatory check before exposing.

### YSF / C4FM

- Protocol: 100 ms / 960-bit frame builder with FICH CRC/Golay/convolutional
  code, DCH/VCH interleaving/whitening, 49-bit AMBE+2 VCH blocks (DN/V-D) and
  88-bit Voice FR later; header/terminator frames; FICH `Dev` wide/narrow.
- Voice: AMBE+2 encoder via the HF6853 internal vocoder path if a clean
  cave/injection route is proven; otherwise a separately licensed external
  codec module. No DVSI code/binaries in the MIT tree. Standard YSF is
  clear-only.
- Modulator: 4800 sym/s C4FM with RRC alpha 0.2, wide/narrow deviations selected
  per FICH `Dev` (±0.9/±2.7 kHz wide, ±0.45/±1.35 kHz narrow). Needs shaped
  TX waveform in the HF6853 cave and bench deviation calibration.

### D-STAR DV

- Protocol: build alternating preamble + 15-bit frame sync `0x7650`, encode
  header (P_FCS, K=3 convolutional, 660-bit interleave, PN7 scrambling), pack
  20 ms frames (72-bit voice + 24-bit slow data), insert resync every 21st
  frame and termination; per-frame slow-data scrambling and unscrambled resync.
- Voice: MBE2400 encoder from the audited in-tree `core/mbe` work or a
  separately noticed module; no DVSI binary. D-STAR DV standard is clear-only.
- Modulator: 4800 bit/s GMSK, h=0.5, BT≈0.5, Gaussian frequency shaping. Raw
  24 kSa/s waveform bytes (192 kbps at 8-bit) do **not** fit the 115200 UART;
  send 4800 bit/s symbols/bytes (or a compact transition table) to the HF6853
  and generate/shape the GMSK waveform in a new TX cave mode (or a dedicated
  waveform table), or stream at higher baud only after a UART/cave redesign.

## 3. Shared TX infrastructure still needed

1. **Public TX frame APIs** in each engine: complete frame/transmission builders
   with pacing metadata (voice payloads, talker/source IDs, call flags, slow
   data, EoT/terminator), plus host round-trip tests: build TX bits → parse with
   the existing RX engine and verify fields/payloads.
2. **Shaped waveform cave** in HF6853: extend/replace ZOH 4FSK output with RRC
   (M17/YSF) and GMSK (D-STAR) shaping, keeping symbol input bandwidth small
   enough for 115200 UART. Validate in BekenEmulator TX capture loopbacks
   (symbol accuracy, spectral shape, deviation, no underruns) before hardware.
3. **Audio/codec encoders**: Codec 2 external (M17), AMBE+2 via HF6853 or
   licensed external module (YSF), MBE2400 encoder audit/optional module
   (D-STAR), with 20 ms pacing and HF6853 B5 opt 7/DAC path where applicable.
4. **TX safety and control**: PTT/key-up sequencing, band/power limits, TX
   timeout, half-duplex turnaround, no TX on receive-only builds, explicit
   capability flags per pack, and encrypted-TX policy refusal on amateur bands.
5. **Bench gates:** HF6853 TX deviation and waveform measurements on an
   authorized radio with dummy load/spectrum analyzer/another receiver; do not
   transmit from the current receive-only bench RT-4D. A DM-32UV running Lyra
   or an SDR can validate receive captures independently.

## 4. Recommended order

1. Host TX frame builders + round-trip tests for M17, YSF, D-STAR (no RF).
2. BekenEmulator shaped-waveform TX cave prototypes (RRC 4FSK first, then
   GMSK/D-STAR) and audio pacing tests.
3. Codec encoder integration (Codec 2 external, MBE2400 audit, YSF vocoder
   path) with host/emulator verification.
4. Authorized hardware TX bring-up only after explicit safety/regulatory
   approval: dummy load, low power, spectrum check, then over-air tests.
