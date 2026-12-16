# RT-4D VFO modulation auto-detect (Task 16)

Status: **host-tested + target build**, including resident signatures for YSF, M17 and
D-STAR. Silicon/live-RF validation of the new extended signatures is pending an off-air
capture. The visible feature is: leave the RT-4D in analog FM VFO and receive a digital
transmission without manually switching the radio into the mode first.

## What works now (16a)

- Core hook `hal_radio_t.vfo_auto(bool on, uint32_t rx_hz)` is called by
  `radio_sm.c` after every `tune()`: `on` is true only in the analog FM VFO
  (not AM, broadcast FM, hotspot, or a programmed channel).
- RT-4D board glue in `boards/rt4d/radio_rt4d.c` binds the controller to:
  - **Acquire:** `rt4d_air_calibration_start(false)` enables the patched
    HF6853 calibration RX symbol stream (B5 opt 6 4800 sym/s + BE), reusing
    the running USART3 link. The core's BK4819 receive path stays tuned.
  - **Detect:** `rt4d_vfo_auto_service()` drains the `5F5F D1 06` 36-byte
    hard-dibit records and feeds `vfo_detect`/`vfo_auto`.
  - **DMR handoff:** on a confirmed DMR sync, calibration RX stops and stock
    HF6853 DMR is entered with a channel built from the current VFO frequency
    and the default hint **CC=1, TS1, TG=9** (no CC/slot/TG air decode yet).
  - **Hold/re-arm:** DMR lock is held for 10 s after the last sync/activity,
    then stock DMR is left, calibration RX restarts and the detector resets.
  - **FM fallback:** with no digital sync for 1 s, the analog FM audio path is
    restored; acquisition continues in the background.
  - **Retune/PTT:** manual retune resets the detector immediately. FM PTT
    stops auto-detect before keying and resumes it after `tx_off()`. Leaving
    the VFO or entering a programmed/DMR channel stops auto-detect.
  - **Squelch:** while DMR is auto-locked, board `status()` reports carrier
    and noise=0 so the core keeps the speaker open (HF6853 supplies the DMR
    audio, not the BK4819 squelch).

## What works now (16b, host-tested + target build)

- **P25 Phase 1 / NXDN auto-start:** on a confirmed P25 or NXDN lock the
  board's `vfo_enter_p25`/`vfo_enter_nxdn` post the core VFO mode switch
  (`radio_req_mode`; NXDN first posts the detected rate in its settings) and
  keep the HF6853 calibration stream up. The core's tune opens the air
  session (`board.air`), and `board.audio` (HF6853 audio bridge) gives the
  P25 IMBE voice path its PCM stream.
- **Hold/re-arm:** while the air mode runs from auto, the board keeps the
  locked controller alive across the tune; the air provider taps every
  received symbol record into the detector so real P25/NXDN syncs refresh the
  configurable hold (default 10 s). Expiry calls `leave_digital`, asks the
  core for FM, re-arms auto-detect and restores FM audio after dwell. A
  manual retune drops the auto lock and re-arms FM (only the VFO accepts the
  mode request; programmed channels keep their own mode). Switching back to
  FM retunes the controller immediately.
- **Audio after PTT:** `tx_off` restores the HF6853 digital audio route when
  an air session is open.

## Extended-mode resident signature detectors (YSF / M17 / D-STAR)

These detectors run in `boards/rt4d/vfo_detect.c` on the same 4800 sym/s hard-dibit
stream. They are signature recognisers only; the protocol stacks, vocoders, and UI for
these modes belong in optional compressed mode packs.

| Mode | Resident signature | Confirmation | Full stack |
|---|---|---|---|
| **YSF / C4FM** | 40-bit frame sync `0xD471C9634D` (20 symbols) in the sliding 48-bit register, up to 4 bit errors | Second sync at 480 symbols (100 ms); then refreshes every 480-symbol sync | `Radio/YSF` pack (YSF framing/FICH + vocoder path) |
| **M17** | 16 alternating outer preamble symbols immediately before the 8-symbol LSF sync, packed `0x7777777755F7`, with up to 1 symbol error on the sync | Next M17 frame sync burst at 192 symbols (40 ms); bare payload syncs are ignored unless at expected spacing; refreshes at multiples of 192 symbols | `Radio/M17` pack (M17 framing/FEC + Codec2) |
| **D-STAR DV** | Sign bit of each 4FSK hard-dibit symbol sliced into a 47-bit register; 32 alternating preamble bits + 15-bit JARL frame sync `0x7650` (both GMSK polarities) | Immediate lock on the 47-bit signature; refreshes on resynchronisation words ~2016 bits (21 frames) apart with ±8-bit tolerance (provisional pending capture) | `Radio/D-STAR` pack (GMSK/framing + AMBE2400) |

Key behaviour of the extended modes:

- The detector still runs the constant-time 48-bit sliding compare and adds only a 64-bit
  sign-bit history register plus candidate slots. Measured cost on the current
  Development target image: **+612 B flash, +24 B RAM** (229,272 B flash / 48,408 B RAM,
  leaving 472 B RAM free in that configuration).
- A confirmed extended-mode signature raises `RT4D_VFO_AUTO_EV_DETECT` and moves the
  controller to `RT4D_VFO_AUTO_DETECTED`. No profile pack is loaded or swapped at that
  point, so VFO acquisition never touches flash or interrupts an active call. The
  intended UI is a prompt naming the detected mode (e.g. "YSF detected - OK to load
  Radio/YSF"), loaded only on green MENU/OK confirmation. For now, until packs exist, the
  VFO Home activity line displays `Detected: YSF` / `M17` / `D-STAR` for a 20 s cooldown
  (`RADIO_VFO_DETECT_MS`) after the last detection/sync; tuning away or leaving the VFO
  clears it.
- While DETECTED the normal FM-fallback dwell does not fire; the hold timer refreshes on
  later syncs and, on expiry, returns to ACQUIRE without restarting the already-running
  calibration stream. Analog FM fallback then starts a fresh dwell.
- D-STAR is GMSK at 4800 bit/s, not 4FSK, so its detector uses only the sign (MSB) of each
  hard dibit as a 2-level decision. This avoids a full GMSK modem in baseline. Whether
  the HF6853 slicer sign is reliable at D-STAR deviation is a live-RF validation gate; a
  dedicated 2-level slicer in the HF6853 cave is the fallback.
- The D-STAR resync word on air is provisional: the detector accepts both the published
  `0x55 2D 16` word and the JARL textual resync bit pattern (`0xAA B4 68`), plus inverted
  polarities, and only refreshes on two words ~2016 bits apart. Capture validation will
  select the on-air variant.

## Not yet done

- **NXDN48 rate scanning:** the runtime calibration stream/detector listens at
  4800 sym/s (DMR/P25/NXDN96/YSF/M17/D-STAR). The 2400 sym/s detector path and NXDN
  auto-handoff are host-tested (`vfoAutoTest`), but switching the calibration stream
  between 4800 and 2400 to catch NXDN48 automatically is still open.
- NXDN voice needs the AMBE+2 codec (P25 IMBE is wired through the bridge).
- DMR CC/slot/TG decode from the air for the handoff hint; currently uses the fixed
  default above (or a decoder hint when added).
- UI load prompt for detected extended modes (the VFO display notice is wired) and the mode-dialog/profile-pack backend.
- Live-RF validation of the YSF/M17/D-STAR signatures with an external transmitter
  (and bench validation of the HF6853 C4FM/D-STAR slicer behaviour).
- Silicon validation of the auto handoff timing and audio path for DMR, P25, NXDN,
  YSF, M17 and D-STAR.

## Tester checklist (2-5 min)

Preconditions: patched HF6853 image (`13f03fc1...` for V1.2.0.24 or `0d3ad09d...` for
V1.2.0.32) **and** this patched AT32 build. With the diagnostic AT32 build
(`K1_UPDATE=y`, KISS `0x0F` clean bridge) the HF6853 patch can be flashed through K1 with
the OEM tool relay (`--kiss-dmr`) or the K1 host script without MENU+power; see
`docs/testing/rt4d-diag-k1-update.md`. On a normal RadioFoundry AT32 build without the
bridge, restore stock AT32 -> flash the HF6853 patch with the OEM DMR Upgrade Tool ->
flash the RadioFoundry AT32 build back over K1. Keep the matching stock vendor image and
recovery path ready.

1. Put the RT-4D in VFO/FM on a simplex frequency; leave scan/dual-watch off.
2. Transmit DMR from a DM-32UV on **CC 1, TS 1, TG 9** (or match the hint).
3. Expect the RT-4D to catch DMR RX automatically without pressing a mode key.
4. Stop transmitting; after ~10 s the radio returns to auto-detect / FM.
5. Tune away or retype the frequency; the detector resets immediately.
6. Noise/analog FM should not falsely lock; analog FM returns after ~1 s with no digital
   sync.
7. Press PTT in the VFO; auto-detect pauses for the FM transmission and resumes after
   release.
8. (P25/NXDN, target build with the audio bridge) On a P25 Phase 1 4800 sym/s or
   NXDN96 transmission, expect auto lock -> core VFO switches to P25/NXDN and the
   call/voice plays through the HF6853 audio bridge; syncs inside the call keep the hold
   alive; ~10 s after the last sync it returns to FM and auto-detect.

## Code / tests

- `boards/rt4d/vfo_detect.c/.h`, `vfo_auto.c/.h` - host detector/controller
- `boards/rt4d/tests/vfoDetectTest.c`, `vfoAutoTest.c` - host tests (DMR, P25, NXDN,
  YSF, M17, D-STAR signatures; error thresholds; false-lock rejection; hold/re-arm;
  extended detect does not swap)
- `boards/rt4d/radio_rt4d.c` - core/board seam, calibration RX, handoff glue
- `boards/rt4d/air_rt4d.c/.h` - standalone calibration RX start/stop and
  received-symbol tap (`rt4d_air_set_rx_tap`) for the locked detector
- `core/radio/radio_sm.c`, `hal/hal_radio.h` - `vfo_auto` hook
- `tests/host/radioCoreTest.c` - verifies the hook is driven by VFO tune
- `docs/spec/rt4d-multimode-feasibility.md` - architecture, measured cost and proof gates
- `docs/spec/clean-room/` - clean-room M17, YSF and D-STAR protocol specifications
