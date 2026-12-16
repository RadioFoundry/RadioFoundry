# RT-4D multi-mode profiles, mode policy and external codec dependencies

Status: design for the optional mode-pack architecture. This extends
[`rt4d-multimode-feasibility.md`](rt4d-multimode-feasibility.md) and the clean-room
specifications in [`clean-room/`](clean-room/README.md). The resident baseline and the
optional packs are separate layers; this document defines how they are selected, swapped
and licensed.

## 1. Profiles and packs

- **Radio** (resident baseline): FM/AM, DMR, P25 Phase 1, NXDN, AES-256, scan, dual-watch,
  VFO and the resident VFO signature detectors. Always available; fallback on any pack
  error.
- **Optional mode packs**: `Radio/M17`, `Radio/YSF`, `Radio/D-STAR` (and later optional
  data packs). Each pack contains the full protocol engine, voice-codec glue and a minimal
  mode UI for its protocol. Packs are compressed when inactive, validated by CRC/version/
  API checks, expanded into a fixed execution window and replaced only while the radio is
  idle.
- **Configure / Diagnostics**: compressed/simplified overlays where needed to free
  resident flash/RAM; keep radio-critical code and active digital voice paths
  uncompressed and fast.

The RT-4D has no RAM headroom to keep several full protocol stacks resident at once
(current Development image leaves under 0.5 KB free). "Working set" therefore means a
selected subset of packs that the UI/detector is allowed to load, with **one pack active
in the execution window at a time**. The API should allow more residency slots later if
measurements show two small engines fit, but v1 should not depend on that.

## 2. Mode policy (a Radio-mode option)

Add a **Digital mode policy** setting (Configure/Mode settings, accessible from the mode
dialog):

| Policy | VFO detection | Channel with an optional mode | Use |
|---|---|---|---|
| **Prompt** (Release default) | Shows `Detected: YSF/M17/D-STAR`; green OK loads the matching pack; Back ignores | Shows that the channel needs a pack and asks green OK before loading | Safe default; no surprise flash writes/swaps |
| **Auto-swap** (Development default; optional in Release) | Automatically loads the matching pack when the detector confirms a mode, radio is idle and pack is available | Automatically loads the required pack when the channel is selected/tuned or before receive/TX | Fast bench/development workflow |
| **Selected modes only** | Detector ignores modes with no enabled/installed pack; no prompt/swap for them | Disabled-mode channels are unavailable/fall back instead of swapping | Keep only chosen digital modes in the working set |

Additional settings:

- **Enabled mode packs**: checkbox list of installed `YSF`, `M17`, `D-STAR` (future data
  packs). With `Selected modes only`, only checked packs may be loaded or detected. With
  one enabled pack, it can stay loaded and no swap occurs; with several, swaps happen only
  between enabled modes.
- **Auto-load failure**: if the pack is missing, corrupt, wrong API/version or load fails,
  stay on Radio baseline with a visible error; never execute a partial pack.
- **Call safety**: never swap during an active detected call or channel TX. In `Auto-swap`
  VFO mode, wait for the detection hold/prompt event and load only after acquisition is
  idle; a manual retune or Back cancels. On channel selection, stop/release the current
  engine before loading.

The existing 20 s `Detected: ...` VFO display is the visible status in Prompt mode. In
Auto-swap mode it remains as a transient notice while the pack loads/restarts; in Selected
modes only it appears only for enabled modes.

## 3. Codec and external dependency policy

### M17 / Codec 2 (LGPL-2.1)

Codec 2 can be kept **outside the MIT tree** and fetched/built as an optional dependency:

- Build integration requires an external `CODEC2_DIR` (or a pinned fetch script run by the
  builder), verifies the pinned version/SHA-256, and builds only the needed Codec 2 mode
  (start with 3200 bit/s decode). The MIT repo stores no Codec 2 source.
- This keeps the repository clean, but **does not remove LGPL obligations** when a
  distributed firmware image or pack contains Codec 2. Release packaging must include the
  LGPL-2.1 notice, provide the corresponding Codec 2 source/source offer, identify
  modifications, and preserve the user's ability to replace/relink the library (for
  static firmware, provide relocatable objects/build scripts or ship the codec as a
  separately replaceable module/pack).
- A configuration without external Codec 2 must still build; M17 data/non-voice functions
  can work, or M17 voice is simply reported unavailable. This also makes local
  user-supplied builds possible without redistributing LGPL code.
- Pin and record the Codec 2 version and its license notice in release third-party
  documentation; do not assume LGPL covers any patent question without review.

### YSF / AMBE+2

- No DVSI code, binaries or tables in the repo. Preferred path remains the HF6853's own
  vocoder tap (`0x52`/`0x53`/`0x54` / internal routine cave) once bench-proven.
- If an external licensed codec is needed, use the same optional external-dependency
  boundary as Codec 2 (user-supplied/licensed module, not bundled, clear error if absent,
  no binary redistribution without rights).

### D-STAR / MBE2400

- Prefer the existing in-tree `core/mbe` MBE2400 work with verified ISC/mbelib table
  provenance and notices; audit before enabling D-STAR voice.
- If an external module is preferred for licensing/patent reasons, support the same
  separate-module/build-time dependency mechanism; never import Lyra GPL code or DVSI
  binaries.

## 4. Pack loader and channel integration

1. Pack format has a header (magic, pack id, version, API ABI, uncompressed/compressed
   length, CRC, flags) and a streaming decompressor for flash-to-flash expansion.
2. Loader stops RX/TX, checks header/CRC/API/version, expands into the shared execution
   window, calls the fixed API table's init, and restarts the requested mode. On any
   failure restore Radio baseline.
3. Channel records gain an optional **mode/profile ID** for M17/YSF/D-STAR/data packs.
   Selecting a channel consults the mode policy; missing/unavailable packs show a clear
   error and never leave the radio in an undefined mode.
4. No pack swap occurs during VFO acquisition or an active call. Development `Auto-swap`
   handles idle VFO detection/channel selection automatically; Release defaults to Prompt
   or Selected modes only.

## 4.1 Implemented v1 profile switching (host-tested and in firmware)

The first mode-switch slice is implemented without pack storage yet:

- **`core/mode/mode_profile.{c,h}`**: stored profile IDs `AUTO = 0` (default for
  older records and current resident behavior), `RADIO1 = 1` (baseline
  FM/DMR/P25/NXDN only), `RADIO2 = 2` (extended M17/YSF/D-STAR only). Helpers
  validate/normalize values and answer which mode class a profile allows.
- **`settings_t.mode_profile`** (page 1 offset 412, layout unchanged, size 416
  bytes): persisted across power cycles; the RT-4D radio task reads it live.
- **Mode dialog** (`KEY_F2`, `SCR_MODE`): Auto switch, Radio 1, Radio 2 (with
  Current marker), Configure, Diagnostics. Selecting a profile stores it in
  settings; Configure/Diagnostics behave as before. New strings are translated
  in all four catalogs.
- **RT-4D VFO auto-detect**: `rt4d_vfo_auto_set_profile()` safely leaves any
  DMR/P25/NXDN lock or extended detection, restarts calibration only if stock
  DMR stopped it, resets candidates, and emits `RT4D_VFO_AUTO_EV_PROFILE`.
  `rt4d_vfo_auto_feed()` drops detections of a disallowed class and keeps the
  FM fallback dwell running. `boards/rt4d/radio_rt4d.c` applies profile changes
  from settings on the radio task.
- **Pack policy/loader integration** (`modeSwitchTest`): Radio 1 ignores
  extended packs; Auto/Radio 2 apply Prompt or Auto policy, defer while a
  call/TX is active, swap between validated M17/YSF/D-STAR packs, reject
  corrupt/wrong packs with Radio fallback, and honor Selected-modes-only.
- **Pack expansion** (`mode_pack_expand`): validates header/CRC/API/mode and
  expands either a raw stored payload or an LZ4 block (streaming decoder from
  `core/cps/cps_lz4.c`) into a bounded execution buffer; malformed/truncated
  streams return `MODE_PACK_ERR_EXPAND`/`MODE_PACK_ERR_LENGTH`.
- **Remaining**: compressed pack storage in flash/execution window, Prompt/
  Auto-swap policy setting UI, channel profile IDs, and loading the real
  M17/YSF/D-STAR engines/audio into Radio 2. Radio 2 currently gates extended
  detection and the mode UI while those packs remain host-side prototypes.

## 5. Suggested implementation order

1. Shared pack loader/header/CRC/streaming decompressor in host tests; UI policy setting
   and enabled-pack list; channel profile ID plumbing.
2. **M17** engine + external Codec 2 integration + `Radio/M17` pack (data first, then voice).
3. **YSF DN** FICH/DCH/VCH engine + HF6853 vocoder-tap validation + `Radio/YSF` pack.
4. **D-STAR DV** GMSK/header/voice work with in-tree MBE2400/licence audit + `Radio/D-STAR`.
5. Soft-symbol tap and 48 kSa/s wideband work in parallel for the experimental data modes.
