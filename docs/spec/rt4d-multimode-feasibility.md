# RT-4D multi-mode firmware feasibility and architecture

Status: **architecture agreed; resident VFO signature detection for all target modes
host-tested and building for target**. Live-RF and pack-loader validation are the next
proof gates. This document records what is confirmed, what is still an assumption, and the
license boundaries for the extended modes.

## Target

Keep the RT-4D's resident Radio baseline fast and uncompressed in normal operation, while
making additional digital protocols available as selectable, compressed mode packs:

| Profile | Contents | Mode behaviour |
|---|---|---|
| **Radio** (baseline) | FM/AM, DMR, P25 Phase 1, NXDN, AES-256, scan/dual-watch/VFO, resident mode detectors | Always available; fallback on any pack error |
| **Radio/YSF** | Radio shell + Yaesu System Fusion C4FM framing/FICH and voice path | Loaded on user confirmation when YSF is detected or selected |
| **Radio/M17** | Radio shell + M17 framing/FEC + Codec2 voice | Loaded on user confirmation when M17 is detected or selected |
| **Radio/D-STAR** | Radio shell + D-STAR DV GMSK/framing + AMBE2400 voice | Loaded on user confirmation when D-STAR is detected or selected |
| **Configure** | Button assignments, Tx/Rx modes, channel/zone/contact editors | Compressed when not in Configure |
| **Diagnostics** | Bench/diagnostic tools available in the applicable build | Release/Development split; crash log and support info stay Development-only unless explicitly enabled |
| **Development** | Separate full bench build (diagnostics, simulator, key probe, crash/update helpers) | Not a Release profile |

P25 Phase 2 is out of scope. The bench RT-4D is receive-only; no RF transmission is
performed from it.

## Confirmed in this milestone

### 1. One resident symbol stream can identify every target mode

The patched HF6853 calibration RX stream already delivers 4800 sym/s packed hard dibits
for DMR/P25/NXDN. Host tests now confirm that the same stream carries enough information
for lightweight resident recognition of all three extended modes:

- **YSF (C4FM, 4800 sym/s):** the 40-bit frame sync `0xD471C9634D` is found in the
  existing 48-bit sliding register and confirmed by a second sync 480 symbols (100 ms)
  later, then refreshed on later frames.
- **M17 (4FSK, 4800 sym/s):** 16 alternating outer preamble symbols immediately followed
  by the LSF sync burst (`0x55F7`) form a 48-bit signature (`0x7777777755F7`); a following
  M17 frame sync at 192 symbols (40 ms) confirms the lock. Bare 8-symbol syncs occur in
  M17 payload, so they are ignored unless expected at the frame spacing.
- **D-STAR (GMSK, 4800 bit/s):** the dibit sign (MSB) of each hard symbol is used as a
  2-level hard decision. A 47-bit register matches 32 alternating preamble bits followed
  by the 15-bit JARL frame sync (`0x7650`), checking both GMSK polarities. While locked,
  resynchronisation words ~2016 bits (21 frames) apart refresh the hold.

No full modem, framer, or vocoder is resident for these modes. Host tests cover lock,
error thresholds, spacing rejection, noise false-lock rejection, hold/re-arm, and the
controller policy that an extended detection does **not** trigger an automatic pack
handoff or handoff callbacks.

### 2. Measured resident cost is small

On the current Development target configuration (`BOARD=rt4d K1_UPDATE=y
CONFIG_CRASH_LOG=y`):

| Build | Flash | RAM |
|---|---|---|
| Before extended detectors | 228,660 B | 48,384 B |
| With YSF/M17/D-STAR resident detectors | 229,272 B | 48,408 B |
| Delta | **+612 B** | **+24 B** |

The controller adds a `RT4D_VFO_AUTO_DETECTED` state and `RT4D_VFO_AUTO_EV_DETECT` event,
so the UI can show the detected mode and offer to load the matching profile on green
MENU/OK confirmation. The UI prompt and pack loader are not wired yet.

### 3. Clean-room specification set started

`docs/spec/clean-room/{README,m17,ysf,dstar}.md` record primary public standards,
provenance, the Lyra GPL boundary, and component license boundaries. The Lyra tree stays
outside the MIT repository. Codec2 (LGPL-2.1), a verified open AMBE2400/mbelib-table
path (ISC attribution where applicable), and the HF6853 vocoder tap are kept as separate
licensing/validation tracks; no DVSI binary or GPL code is placed in the MIT tree.

## Remaining proof gates

| Gate | What proves it | Current state |
|---|---|---|
| **Live RF signatures** | Off-air captures from a user transmitter for YSF, M17, D-STAR, DMR, P25, NXDN | Host-tested only; user can transmit for captures |
| **HF6853 C4FM/M17 slicing** | Confirm hard-dibit mapping, polarity and deviation thresholds on real RF | Existing 4FSK path proven for DMR/P25/NXDN; extended modes need bench check |
| **D-STAR sign-bit slicing** | Confirm the HF6853 4FSK slicer sign is reliable for GMSK at D-STAR deviation; verify on-air preamble/resync variant | Host-tested; fallback is a small dedicated 2-level slicer in the HF6853 cave |
| **YSF voice** | Validate the HF6853 `0x52/0x53/0x54` 9-byte vocoder tap on real hardware (currently mock-only) | Bench validation required; no DVSI code in repo |
| **Codec size / CPU / RAM** | Prototype M17 + Codec2 first; D-STAR + AMBE2400 later; measure AT32F423 flash/RAM/CPU headroom | Not measured yet; FPU present on AT32F423 |
| **Compressed overlay loader** | Fixed-address overlay window/API, CRC/version checks, flash-to-flash expansion, power-loss recovery, Radio fallback | Not implemented; external SPI NOR storage also unvalidated |
| **UI simplification** | Strip/compress Configure/Diagnostics/editor UI in Radio mode and measure freed flash/RAM | Feature-size matrix measured; final UI budget not fixed |
| **TX paths** | M17/YSF 4FSK LUT and D-STAR GMSK TX cave/audio path | Out of scope for the current receive-only bench radio |

## Mode-switch policy

1. VFO acquisition always runs in the resident baseline; it never swaps packs or touches
   flash while acquiring or during a call.
2. A confirmed DMR/P25/NXDN lock follows the existing resident handoff path.
3. A confirmed YSF/M17/D-STAR signature sets DETECTED and raises the detection event.
4. The UI shows the detected mode and prompts to load its profile. On green MENU/OK the
   radio stops RX, validates the pack (CRC/version/API compatibility), expands it into the
   shared execution window, and switches the profile. Back/Ignore keeps the current
   baseline.
5. Any validation or load failure stays on Radio baseline with a visible error; no partial
   pack is executed.

## Recommended approaches to the main obstacles

### Shared infrastructure

1. **Wire the detection prompt to a real screen first.** Route the existing
   `RT4D_VFO_AUTO_EV_DETECT` event (or poll `RT4D_VFO_AUTO_DETECTED` and
   `rt4d_vfo_auto_mode`) into the UI as a modal prompt naming the detected mode, with
   green MENU/OK to load and Back to dismiss. Keep the radio receive-only and do not
   touch flash until the user confirms.
2. **Build a minimal pack format and loader in host tests first.** Define a compact
   header (magic, version, API/ABI, payload CRC, compressed length, flags), a streaming
   decompressor for flash-to-flash expansion, a fixed-address execution window and a
   fixed API table. On any CRC/version/API or load failure, leave the Radio baseline
   running and show an error. Validate power-loss/rollback in the emulator before
   touching internal flash or external SPI NOR.
3. **Free memory deliberately.** Move/compress Configure and Diagnostics screens out of
   the resident Radio image (make them selectable compressed overlays where feasible);
   keep scan/dual-watch/VFO and the P25/NXDN/DMR/AES paths resident. Measure each cut
   against the feature matrix. Do not rely on the external SPI NOR until its layout and
   recovery-safe probe are validated.
4. **Add a soft-symbol option to the HF6853 RX tap.** Hard dibits lose coding gain;
   8-bit soft frequency/LLR samples at 4800 sym/s are 38.4 kbps, which fits the 115200
   UART with framing. Validate the cave output in BekenEmulator against synthetic
   waveforms first, then hardware. Keep hard dibits as the fallback.
5. **Create a capture/vector corpus.** Use clean-room conformance vectors (M17
   conformance, Yaesu/JARL facts) and user-transmitted off-air captures for M17/YSF/D-STAR;
   store origin and license for every vector. Validate demod/FEC in host tests before
   integrating a pack.

### M17 (first pack)

- **Scope RX only first.** Implement LSF/CRC, Golay(24,12) LICH, convolutional/Viterbi
  decode, P1/P2 puncturing, QPP interleave/deinterleave, randomizer, stream framing/FN
  timeout and late entry from `m17.md`; verify against M17 CRC/coding vectors.
- **Codec 2 as a separately noticed LGPL-2.1 module.** Start with the 3200 bit/s decoder
  only (plus 1600+data later if measured to fit); keep source/notice/source-offer
  compliance review, and optimize buffers/stack for the 48 KiB AT32. Decode to 8 kHz
  signed-linear PCM and use the existing HF6853 audio playback path.
- **Bench gates:** verify HF6853 4FSK polarity/deviation at ±2.4/±0.8 kHz, then capture a
  real M17 preamble/LSF/stream. If polarity is inverted, fix it in board calibration or
  the pack—not in a protocol hack.

### YSF / C4FM

- **Scope DN/V/D half-rate RX first; defer VW.** Implement FICH CRC-16, Golay(24,12),
  convolutional/interleave decode and DCH/VCH extraction from `ysf.md`; validate with
  captured YSF frames and host vectors.
- **Vocoder tap is the main unknown.** First capture what the HF6853 `0x52` upload emits
  during a stock DMR call and determine whether the 9-byte `0x54` frame matches YSF's
  49-bit half-rate voice payload, and whether `0x53`+`0x54` injects/plays frames. If the
  host-`0x54` shim is a no-op in the installed version, add a small cave hook to the
  module's internal AMBE+2 decode/encode routine rather than putting DVSI code in the MIT
  tree. Keep the tap mock-tested and update docs only after hardware confirmation.
- **Wide/narrow slicing:** calibrate the HF6853 thresholds for ±450/±1350 Hz and
  ±900/±2700 Hz C4FM levels; use capture-driven error-rate tests. VW/full-rate needs a
  different voice path and should not block DN support.

### D-STAR DV

- **Harden the resident detector.** Require at least 48 alternating preamble bits before
  the 15-bit sync (JARL standard preamble is 64 bits; the termination pattern has only 32
  alternating bits and ends with the inverse sync `0x09AF`). That should remove the
  termination false-prompt without loading a pack. Rename/recheck the candidate word on
  real captures before finalizing resync selection.
- **Use the existing in-tree MBE2400 work.** The repository already has host-tested
  2400 bit/s MBE code and ISC/mbelib attribution in `core/mbe`; audit its provenance and
  notices, then use it as the D-STAR voice module (or replace with a clean-room codec) —
  do not import Lyra GPL code or DVSI binaries. Benchmark decode cycles and RAM.
- **GMSK demod fallback.** Capture real D-STAR and measure sign-bit error rate from the
  HF6853 4FSK slicer. If inadequate, add a small dedicated two-level GMSK slicer/filter
  in the HF6853 cave (or stream soft frequency samples at 4800/s to the AT32 pack) with
  proper BT≈0.5/h=0.5 filtering and clock recovery. Keep the sign-bit detector baseline
  only for detection, not as the full voice demodulator.
- **Sequencing:** after M17/YSF bring-up, because D-STAR has both the GMSK-path and
  codec-provenance gates and is the highest-risk pack.

### Verification sequence for every mode

Host codec tests → BekenEmulator synthetic/patched-image tests → bench receive-only
capture/error-rate checks → optional pack integration and on-radio UI prompt test. No RF
transmission from the bench RT-4D; any TX path needs separate safety/regulatory review.

## Immediate next steps

1. Validate live RF signatures and capture vectors on the bench RT-4D (user transmits;
   radio receives only).
2. Build a host/target prototype of M17 framing + Codec2 over the existing HF6853 4FSK
   path to measure flash/RAM/CPU.
3. Bench-check the HF6853 `0x52/0x53/0x54` vocoder tap for YSF.
4. Prototype the shared overlay window/pack format and UI simplification; wire the
   detection prompt and Mode dialog to real profile packs.
