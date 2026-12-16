# RT-4D VFO modulation auto-detect (Task 16)

Status: **host-tested + target build, pending silicon validation**. This is the
visible feature for Drop 1b: leave the RT-4D in analog FM VFO and receive a
digital transmission without manually switching the radio into DMR first.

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

## Not yet done

- **NXDN48 rate scanning:** the runtime calibration stream/detector listens at
  4800 sym/s (DMR/P25/NXDN96). The 2400 sym/s detector path and NXDN
  auto-handoff are host-tested (`vfoAutoTest`), but switching the calibration
  stream between 4800 and 2400 to catch NXDN48 automatically is still open.
- NXDN voice needs the AMBE+2 codec (P25 IMBE is wired through the bridge).
- DMR CC/slot/TG decode from the air for the handoff hint; currently uses
  the fixed default above (or a decoder hint when added).
- UI indication while auto-locked; the display still shows the FM VFO.
- Silicon validation of the auto handoff timing and audio path for DMR, P25
  and NXDN (bench flash + external transmitter).

## Tester checklist (2–5 min)

Preconditions: patched HF6853 image (`13f03fc1…` for V1.2.0.24 or
`0d3ad09d…` for V1.2.0.32) **and** this patched AT32 build. With the
diagnostic AT32 build (`K1_UPDATE=y`, KISS `0x0F` clean bridge) the HF6853
patch can be flashed through K1 with the OEM tool relay (`--kiss-dmr`) or the
K1 host script without MENU+power; see `docs/testing/rt4d-diag-k1-update.md`.
On a normal RadioFoundry AT32 build without the bridge, restore stock AT32 ->
flash the HF6853 patch with the OEM DMR Upgrade Tool -> flash the RadioFoundry
AT32 build back over K1. Keep the matching stock vendor image and recovery path
ready.

1. Put the RT-4D in VFO/FM on a simplex frequency; leave scan/dual-watch off.
2. Transmit DMR from a DM-32UV on **CC 1, TS 1, TG 9** (or match the hint).
3. Expect the RT-4D to catch DMR RX automatically without pressing a mode key.
4. Stop transmitting; after ~10 s the radio returns to auto-detect / FM.
5. Tune away or retype the frequency; the detector resets immediately.
6. Noise/analog FM should not falsely lock; analog FM returns after ~1 s with
   no digital sync.
7. Press PTT in the VFO; auto-detect pauses for the FM transmission and
   resumes after release.
8. (P25/NXDN, target build with the audio bridge) On a P25 Phase 1 4800 sym/s
   or NXDN96 transmission, expect auto lock -> core VFO switches to P25/NXDN
   and the call/voice plays through the HF6853 audio bridge; syncs inside the
   call keep the hold alive; ~10 s after the last sync it returns to FM and
   auto-detect.
8. (P25/NXDN, target build with the audio bridge) On a P25 Phase 1 4800 sym/s
   or NXDN96 transmission, expect auto lock -> core VFO switches to P25/NXDN
   and the call/voice plays through the HF6853 audio bridge; syncs inside the
   call keep the hold alive; ~10 s after the last sync it returns to FM and
   auto-detect.

## Code / tests

- `boards/rt4d/vfo_detect.c/.h`, `vfo_auto.c/.h` — host detector/controller
- `boards/rt4d/tests/vfoDetectTest.c`, `vfoAutoTest.c` — host tests
- `boards/rt4d/radio_rt4d.c` — core/board seam, calibration RX, handoff glue
- `boards/rt4d/air_rt4d.c/.h` — standalone calibration RX start/stop and
  received-symbol tap (`rt4d_air_set_rx_tap`) for the locked detector
- `boards/rt4d/radio_rt4d.c` — P25/NXDN mode switch handoff, air-auto state,
  hold refresh from tap, re-arm to FM and
  received-symbol tap (`rt4d_air_set_rx_tap`) for the locked detector
- `boards/rt4d/radio_rt4d.c` — P25/NXDN mode switch handoff, air-auto state,
  hold refresh from tap, re-arm to FM
- `core/radio/radio_sm.c`, `hal/hal_radio.h` — `vfo_auto` hook
- `tests/host/radioCoreTest.c` — verifies the hook is driven by VFO tune
