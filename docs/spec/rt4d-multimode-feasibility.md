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

## Immediate next steps

1. Validate live RF signatures and capture vectors on the bench RT-4D (user transmits;
   radio receives only).
2. Build a host/target prototype of M17 framing + Codec2 over the existing HF6853 4FSK
   path to measure flash/RAM/CPU.
3. Bench-check the HF6853 `0x52/0x53/0x54` vocoder tap for YSF.
4. Prototype the shared overlay window/pack format and UI simplification; wire the
   detection prompt and Mode dialog to real profile packs.
