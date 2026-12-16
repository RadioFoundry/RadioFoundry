# RT-4D K1 diagnostic / no-button update build

Status: **bench-verified 2026-12-15.** The diagnostic image flashes over K1,
reads/writes the AT32 application window, and bridges K1 to the HF6853 without
the physical MENU+power red-LED update mode. The OEM DMR Upgrade Tool in the
Windows VM can flash the HF6853 through K1 KISS `0x0F` using the relay's
`--kiss-dmr` mode.

Build (from `RadioFoundry-full/`):

```sh
make BOARD=rt4d K1_UPDATE=y CONFIG_CRASH_LOG=y -j4
cp build/rt4d/rfoundry_rt4d.bin build/rt4d/rfoundry_rt4d_diag.bin
```

The resulting image is `build/rt4d/rfoundry_rt4d_diag.bin`, 245,284 bytes,
SHA-256 `94abd39992f5109459299cf00ef41c6cfd68087561a4fb0cb2abf9f46ff47420`
(the earlier release image `78e442f9...` predates the VFO bench hook and
baseband diagnostics below).
It reserves the top 8 KiB of application flash (`0x0803E000..0x0803FFFF`) for
the resident K1 updater; the normal app lives below it (FLASH 205,504 B of
238 KiB, updater 1,572 B, RAM 47,792 B of 48,880 B). `CONFIG_CRASH_LOG=y` keeps
the 272 B crash record (KEPT section); `CONFIG_SUPPORT_INFO=0` as required for
ordinary builds. The factory loader (`0x08000000..0x080027FF`) is never
touched.

## Bring-up fixes found on the bench (2026-12-15)

- **HF6853 USART3 RX pin mux:** PA6 is `USART3_RX` at **MUX8**, not MUX7
  (PA6 MUX7 is `USART3_CTS`). With both pins at MUX7, TX worked but USART3
  never received a byte from the HF6853 (`rep=0`, no replies, no bootloader
  ACK). PA7 `USART3_TX` is MUX7. See `docs/spec/hardware-rt4d.md`.
- **K1 bridge byte loss:** forwarding bytes with blocking TX inside the USART
  interrupts dropped bytes from reply bursts. The bridge now queues both
  directions in 512 B rings and the K1 host task drains them at line rate.
- **Bootloader pacing:** host bytes received while PB1 is held low are dropped
  so the frames queued during the 200 ms reset pulse are not flushed
  back-to-back at line rate into the bootloader. The host's own paced stream
  starts as soon as PB1 is released.
- **RF polling during the bridge:** the radio task's BK4819 status reads
  disable interrupts for hundreds of microseconds (3-wire bit-bang), which
  overran USART3 and chopped 4-byte chunks out of HF6853 replies. `status()`
  now skips the RF reads while the bridge is active, and still calls
  `rt4d_baseband_poll()` so the bridge LED and idle auto-reset keep running.
- **Idle timer and reset:** the bridge idle timer counts host traffic only, so
  a bootloader banner loop cannot hold the AT32 in the bridge forever. After
  6 s without host bytes the clean bridge resets the AT32.

## One-time install

1. Put the radio in **green loader mode** with K1 connected.
2. From `rt4d-cps/`:
   ```sh
   .venv/bin/python flash_firmware.py \
     --file "../RadioFoundry-full/build/rt4d/rfoundry_rt4d_diag.bin" --yes --slow
   ```
   The factory-loader flasher pads to 251,904 bytes; the updater region is at
   file offset `0x3B800` (`0x0803E000` absolute). After this one flash the
   resident K1 updater stays in place across normal K1 app updates.

## K1 diagnostics (read-only)

The diag build (`-DRT4D_DIAG`) prints a `batt=...` line on K1 (115200 8N1)
every ~1.5 s. Fields include `r65/r67`, `rssi`, `noise`, `run` (VFO auto
started), `st` (rt4d_vfo_auto_state), `mode`, `hz`, `calok` / `calfail`
(calibration start results), `taps` (HF6853 `5F5F D1 06` frames parsed),
`ataps` (frames popped by VFO auto), `rep` (HF6853 0x68 replies seen), `locks`
and `fb` (FM fallbacks). `read_diag.py` opens 115200 8N1:

```sh
.venv/bin/python read_diag.py --seconds 20 --out diag.log
```

Diagnostic text is suppressed while the DMR update bridge is active.

## AT32 firmware update + flash read

`flash_firmware_k1.py` sends K1 KISS `0x0B "AT32"`; the app jumps to the
resident updater (red LED, USART6 polled, watchdog fed). Protocol frame:
`A5 5A type len_lo len_hi payload crc32_le` over type..payload; reply uses
`type | 0x80`. Ops: INFO (01), ERASE (02), WRITE (03, addr+<=512 B, read back),
READ (04, addr+len<=512), FINISH (05, CRC32 over flash), REBOOT (06). Writes are
limited to `0x08002800..0x0803DFFF`; the updater and factory loader are
preserved. Updater code is self-contained in `.updater` (no external calls).

```sh
# Write the app window (preserves updater) and reboot
.venv/bin/python flash_firmware_k1.py --file "../RadioFoundry-full/build/rt4d/rfoundry_rt4d_diag.bin"

# Read-only: full 256 KiB internal flash backup (bootloader + app + updater)
.venv/bin/python flash_firmware_k1.py --dump rt4d-internal-flash.bin

# Read-only: app window only (0x08002800..0x0803DFFF)
.venv/bin/python flash_firmware_k1.py --read-app app-from-radio.bin
```

Bench-verified: 476 x 512 B chunks in ~37 s, CRC verify OK, reboot OK, and
read-app returns the exact application-window SHA-256.

## HF6853 (DMR module) update without MENU+power

K1 KISS `0x0F [1]` enters the clean K1<->USART3 bridge: red LED indicator, no
`#PT/#PD` text, HF6853 reset (PB1 low 200 ms then high), raw K1<->HF6853
forwarding at 115200 with buffered queues. After six seconds of host idle the
bridge resets the AT32, leaving the module to boot the new image. The OEM tool
must keep issuing commands (its connect/erase/write loop does); a HF6853 whose
application is invalid will print `HKLFBOOT...` between commands while in the
bootloader, and the AT32 still auto-resets on host idle.

### Via the Windows VM OEM tool (bench-verified)

1. Start the VM and launch `F:\DMR Upgrade Tool\DMR Upgrade Tool.exe`.
2. Choose `COM1`, `115200bps`, select `Z:\hf6853_patch_1.2.0.24.bin` (SHA-256
   `13f03fc1...`) and click **Burn**. The tool starts retrying CONNECT frames.
3. Start the relay with `--kiss-dmr` (it sends KISS `0x0F`, disables the
   hold-baud tail, strips `#` diagnostics and the `HKLFBOOT` banner, then
   forwards the tool's own paced CONNECT stream):
   ```sh
   cd "../RadioFoundry-RT-4D"
   "../rt4d-cps/.venv/bin/python" tools/rt4d_hf6853_vm_mitm.py \
     --tcp 127.0.0.1:4555 --radio /dev/cu.usbserial-A50285BI \
     --kiss-dmr --strip-hash --no-hold-baud --log /tmp/radtel/vm_relay.log
   ```
   No MENU+power press and no stock AT32 red-LED update mode are needed.
4. Verify from the relay log: connect ACK `04 0E 05 01 E0 FC 01 00`, 43/43
   erase ACKs (`04 0E FF ... F4 07 ...`), 373/373 write ACKs
   (`04 0E FF ... F4 06 ... 07 00 00`) through address `0x185000`, and the
   tool's CRC pair matching. Ignore the tool's SUCCESS screen if the ACK counts
   are incomplete; trust only a full ACK sequence and a fresh boot.

### K1-only host script

`rt4d-cps/flash_hf6853_k1.py` drives the same clean bridge directly over K1
with OEM-style CONNECT pacing (43 erases + 373 x 4 KiB blocks + disconnect).
It does not need the Windows VM or physical key combos. See the script for the
latest pacing and verify the ACK log on each flash.

## VFO auto-detect / HF6853 bench hooks (K1_UPDATE diag builds)

Two KISS commands exist only in the `K1_UPDATE` diagnostic build:

- `0x0C [on] [hz LE32]` (`C0 0C 01 <4 bytes> C0`): queue a VFO auto-detect
  start/stop for the radio task at the given frequency (the same path as a VFO
  FM tune; default 145,500,000 Hz when on and zero). This exercises the
  HF6853 normal-mode link, `rt4d_air_calibration_start()`, the `5F5F` tap
  parser and the VFO auto state machine without key presses.
- `0x0A [1|0]` (`C0 0A 01 C0` / `C0 0A 00 C0`): raw baseband sniff. While
  active, diagnostic text is muted and every HF6853 byte received on USART3
  is mirrored to K1 as raw bytes (the normal parser keeps running).

The diag line also carries baseband counters:
`rxb` (USART3 bytes), `rxe` (USART3 RX errors), `f5f` (0x5F bytes),
`f106` (D1 06 symbol frames), `f108` (D1 08 audio frames), `fbad`
(malformed tap frames).

**Bench result (2026-12-15, HF6853 `.24` patched image, VFO auto at
145.500 MHz):** `run=1`, `hz=145500000`, `calok=1`, `calfail=0`, `rep=6`
(68 1A boot notification + B0/B1/B5 opt5/B5 opt6/BE replies), `taps=ataps`
climbing ~32 frames/s, `f108` climbing ~100 frames/s, `rxe=0`, `fbad=0`,
`locks=0`, `fb=1` (no DMR signal on the bench, so FM fallback is expected).
Sending `0x0C 00` stops the stream (`rxb` freezes, `run=0`).

Bench fixes needed to get there:
- `rt4d_baseband_send()` now waits for a reply whose command byte matches the
  request. Earlier an unsolicited `68 1A` boot frame satisfied the wait for
  B0, racing the HF6853 boot; B0's reply was lost and BE returned an error, so
  the calibration state never became active and the symbol cave emitted
  nothing.
- The BK4819 RSSI/noise reads in `status()` are skipped while VFO auto is
  running (as in the K1 bridge): their interrupt-off 3-wire reads overran
  USART3 against the continuous D1 08/D1 06 stream. With that fixed, the
  ~10.3 KB/s stream (D1 08 ~8.8 KB/s + D1 06 ~1.5 KB/s) parses with zero RX
  errors.
- Raw capture (`hw_calib_raw2.bin`) shows the HF6853 boot text, the six
  protocol replies (matching the emulator with the corrected 26-byte B1
  payload), then alternating D1 08/D1 06 frames; this is also the reference
  capture for emulator cross-checks.

## Still open

- A DMR (or P25/NXDN) signal source on the bench is needed to exercise
  `locks`/handoff, P25/NXDN air engines, and the real VFO auto-detection
  end-to-end. Without one, `taps>0` and `locks=0` with FM fallback is the
  expected quiet-bench result.
- The D1 08 audio capture cave runs whenever the B5 feeder magic is set
  (including VFO auto calibration), so the HF6853 emits ~8.8 KB/s of audio
  frames alongside the symbol stream. It stops when calibration is stopped
  (`BE` off / B5 opt6 off), but production VFO auto should consider gating
  the audio cave separately to keep the USART3 load low.

## Session 4 offline additions (flashed in Session 5)

Session 4 built these offline while the bench radio still ran `94abd399…`;
the Session 5 diag images include them and are flashed on the radio:

- HF6853 PCM audio HAL (`boards/rt4d/audio_hal.c/.h`): `board.audio` maps
  D1 08 microphone capture to 20 ms `hal_audio_t` blocks and paces B5 opt 7
  playback (host `rt4dAudioHalTest`, 51 checks).
- P25 IMBE voice enabled (`CONFIG_IMBE=1`): `p25_voice_mem_t` shrunk to
  3960 B by overlaying decoder synthesis state with encoder estimator state;
  P25 borrows the 4 KB storage sector buffer through `BOARD_P25_VOICE_LEND`
  (`hal_radio_t.p25_voice_acquire/release`).
- VFO auto-detect P25/NXDN handoff: `vfo_enter_p25/nxdn` switches the core
  VFO mode, keeps the calibration stream and feeds locked syncs from the air
  provider's `rt4d_air_set_rx_tap`; hold expiry returns the VFO to FM.
  NXDN48 2400 sym/s calibration-stream scanning is still open.
- Build sizes (release P25+NXDN+IMBE): 216,900 B flash / 46,768 B RAM.
  With `CONFIG_DMR_PRIVACY=y CONFIG_DMR_AES=y`: 223,668 B flash / 47,184 B
  RAM (fits; current diag image still has both off).

A new diag image including the audio bridge and AES options needs a rebuild
and explicit bench go-ahead before flashing.

## Session 5: on-chip receive simulator, fixed updater entry, actual-radio tests

Bench state: RT-4D running app-only K1 diag image
`/tmp/radtel/rfoundry_rt4d_diag_sim2.bin`
(SHA-256 `7074fdbc44d7bea949bb301befee044b0f55272cb87404599a2b61fdd0b893dc`,
224,544 B flash / 92.13%, 48,312 B RAM / 98.84%, updater 1,608 B) over the
fixed resident updater. Patched HF6853 image on the module remains the `.24`
audio-enabled build. Receive-only throughout; no RF transmission.

Workflow fixes proven on hardware:
- Fixed resident-updater entry: `rt4d_updater_entry()` is emitted in
  `.updater.entry` first at `0x0803E000` (memory.ld KEEP). Green-loader full
  flash wrote 246/246 chunks (rc=0), and subsequent app-only K1 updates
  (476/476 chunks, CRC verify OK, reboot OK) preserve the updater; readback
  of the app window matched SHA-256 `2e1de883…`. Earlier, changing
  `update_k1.c` shifted the updater body and broke an app-only update on the
  resident updater; the fixed entry removes that coupling.
- Updater reply streaming no longer uses a 528 B `txbuf` (streams header,
  payload and CRC directly; same wire CRC), saving updater RAM beside the
  audio bridge.
- Simulator holdoff: after `0x09 ... 0` stops simulation, the HF6853 stays
  quiet for 5 s (`rt4d_sim_holdoff`) and HF6853 open/close/calibration
  start/stop are bypassed during the sim window, so returning the core to its
  channel does not leak a real calibration stream into the parser.

K1 simulator command (diag `K1_UPDATE` builds): `C0 09 <mode> <flags>
[hz LE32] C0` (KISS-escaped). Modes: 0 off, 1 P25, 2 NXDN48, 3 NXDN96,
4 DMR, 5 noise. Flags: bit0 audio (D1 08 silence frames), bit1 stress
(malformed 5F5F every 16th symbol frame), bit2 burst (7 ms symbol cadence).
Host vectors are synthetic P25/NXDN streams from the project bench tools;
no vendor firmware or air captures are embedded.

Actual-radio short-run results (each ~5-6 s, then stop and idle):
- P25 (mode 1, flags 1): VFO auto lock `st=2 mode=2`, `airf` advanced
  (142 symbol records), audio bridge streaming `ah=1`, `af/ab` advancing,
  `ap=30,560` playback bytes in 5 s (IMBE decode -> B5 opt 7 pacing).
- NXDN48 (mode 2, flags 1): lock `st=3 mode=3` at 2400 sym/s feed,
  `airf/af/ap` advancing; clean stop.
- NXDN96 (mode 3, flags 1): lock `st=3 mode=3`, `airf/af/ap` advancing;
  clean stop.
- DMR (mode 4): lock `mode=1 locks=1`, stock HF6853 handoff replies
  increased, clean stop back to idle.
- Stress/burst (flags 7 for P25/NXDN48/NXDN96, 6 for DMR): simulator fault
  counter `smx` matched parser `fbad` growth, parser stayed bounded, no RX
  errors (`rxe=0`), no hang or reset; stop clean.
- Noise (mode 5): parser resynced on raw garbage (`smf` climbing, bounded
  `taps`/`fbad` growth), no hang; stop clean.
- Post-stop idle after every segment: `sim=0 run=0`, and `taps`, `rxb`,
  `rxe`, `fbad` stayed constant (previously `rxb/rxe/fbad` ran away because
  a real HF6853 calibration stream restarted after the sim stopped).

Endurance soak: `/tmp/radtel/k1_soak.py` cycles P25/NXDN48/NXDN96 stress+
burst+audio, DMR stress+burst, noise, P25 voice and NXDN96 voice in 90 s
segments for 2 h (log `/tmp/radtel/soak.log`), validates lock/audio per
segment, checks post-stop counter stability, and aborts on battery < 6.95 V.
Launch only when the bench radio is not needed by another test; battery was
7.26-7.28 V during the short runs.

First soak run (partial log `/tmp/radtel/soak_v1_dmr_fail.log`, stopped after
~32 min) caught a simulator-only DMR handoff bug: mode 4 DMR locks entered
the real `vfo_enter_dmr()` path, which sent stock-DMR 0x25/0x45/0x48/0x4C/B5
commands to the quiet HF6853. Each command waited 100 ms in
`rt4d_baseband_send()`, the handoff failed (no reply), `rearm()` restarted
calibration and re-locked in a loop (calok climbing ~9/s, diag lines delayed
by blocking, intermittent dependency on the HF6853's prior state). All
P25/NXDN48/NXDN96/noise segments in that run passed with `rxe=0`.
Fix in `radio_rt4d.c`: when `rt4d_sim_active()` the DMR handoff returns true
without touching the HF6853 (no stock-DMR commands, no leave command), and a
mode-4 sim lock refreshes `rt4d_vfo_auto_activity()` so the 10 s hold does
not re-arm during the segment. Rebuilt diag sim4
(`/tmp/radtel/rfoundry_rt4d_diag_sim4.bin`, SHA-256
`4279785d25fd7582c0bbd3b40d58d1e2aa8b32a6d60f7bff2d864714e1bea1eb`,
224,592 B flash / 48,312 B RAM), flashed via K1 (476/476 verify OK). A 22 s
DMR stress+burst check locked `st=1 mode=1 locks=1` with `calok=2` (no retry
loop), diag lines continuous, stop clean (`taps/rxb/rxe/fbad` frozen). Soak
restarted for 2 h on this image.

Release/host test notes: `tests/host` `rt4dSimTest` = 44 checks passing;
release P25+NXDN+IMBE clean build measured 216,900 B flash / 46,768 B RAM;
AES-enabled 223,668 B flash / 47,184 B RAM (2,112 / 1,696 B RAM free). The
currently flashed simulator diag build still keeps `CONFIG_DMR_PRIVACY=0
CONFIG_DMR_AES=0`; offline AES-enabled simulator diag images are built and
ready to flash after the soak:
- `K1_UPDATE=y CONFIG_DMR_PRIVACY=y CONFIG_DMR_AES=y` (no crash log):
  `/tmp/radtel/rfoundry_rt4d_diag_sim_aes_nocrash.bin`, SHA-256
  `fa3f647b26548d2673068d1df983d3c2bef1dd1c68d69270383804b43e2cdc91`,
  229,472 B flash (94.16%), 47,408 B RAM (96.99%, 1,472 B free).
- with `K1_UPDATE=y CONFIG_CRASH_LOG=y CONFIG_DMR_PRIVACY=y CONFIG_DMR_AES=y`:
  `/tmp/radtel/rfoundry_rt4d_diag_sim_aes.bin`, SHA-256
  `ea4dec3b64396f5557adaee5d80ad3998a3d87b99d33f70aaabc1f94edb43ecd`,
  231,124 B flash (94.83%), 48,720 B RAM (99.67%, 160 B free; tight, prefer
  the no-crash-log image for AES bench voice/SMS tests). Both keep the fixed
  updater entry at `0x0803E000` and the 1,608 B updater.

Still open:
- Live off-air P25/NXDN capture with a transmitter (user/DM-32/P25/NXDN
  source) and FM analog audio tap for real voice quality.
- AES-enabled diag build/flash and DMR 0x81 encrypted voice/SMS bench test.
- Optional HF6853 audio-cave gating and K1-only HF6853 flash end-to-end test.

### Live receive capture checklist (needs an off-air transmitter)

When the user can transmit (receive-only on the RT-4D; keep the bench radio
on USB power/battery watch, no RF transmit from the RT-4D):

1. Start raw K1 sniff and/or VFO auto test with `/tmp/radtel/k1_capture_test.py`
   (or send KISS `0x0A 01` + `0x0C 01 145500000`), capturing the raw
   `5F 5F D1 06` symbol and `D1 08` audio records to a file.
2. User transmits a short DMR call (CC1/TS1/TG9), P25 Phase 1 call, and
   NXDN96 / NXDN48 call on 145.500 MHz (one at a time, ~10 s each, with
   callsign/ID as appropriate). Note exact frequencies/modes/times.
3. Stop sniff; inspect diag counters (`st/mode/locks/taps/ataps/airf/ah/
   ab/af/ap/rxe/fbad`) and replay the captured DIBIT stream through the
   host tools/emulator to compare with the on-chip simulator vectors.
4. Record capture file SHA-256 and results in this document; do not commit
   off-air audio or third-party content to the repository.

FM analog audio is not on the K1/USART3 path; a real FM voice check needs an
external speaker/line-in tap or microphone recording from the radio.

## Session 6: P25/NXDN AES-256 RX simulation (offline build; on-radio run pending soak)

While the fixed simulator image runs its 2 h soak, the P25 and NXDN receive call layers were wired for AES-256:
- P25: HDU/ES MI and ALGID 0x84/KID parsed into the call, key callback in `p25_call_sink_t` /
  `p25_engine_hooks_t`, each LDU's nine IMBE frames decrypted with `p25_aes_frame` before the sink;
  encrypted calls stay unplayed when no key resolves.
- NXDN: VCALL_IV's 64-bit IV stored, cipher type 3 key callback in `nxdn_call_sink_t` /
  `nxdn_engine_hooks_t`, each VCH's 49 bits decrypted around its FEC with `nxdn_aes_vch` using the
  SACCH superframe position; no key/IV holds the voice as before.
- Key lookup: P25/NXDN radio modules ask the board's optional `hal_radio_t.traffic_key` diagnostic
  override, then the codeplug traffic-key table (`codeplug_traffic_key(system, alg, kid, ...)`).
  The RT-4D K1_UPDATE build returns a public synthetic test key only while the simulator is active
  (KID 1, P25 ALGID 0x84 / NXDN cipher 3); release builds have no test key and use codeplug keys.
- Makefile links the shared AES core (`dmrAes.c`, `dmrPrivacy.c`, `radio_aes_ofb.c`) for P25/NXDN
  builds even when DMR privacy/AES is off; release build measured 219,132 B flash / 46,840 B RAM.
- Host test `aesP25NxdnRxTest` (123 checks) passes, as do existing P25/NXDN/core tests.

Simulator AES mode: add `0x08` to the `0x09` flags (`RT4D_SIM_FLAG_AES`) for modes 1 (P25), 2
(NXDN48) and 3 (NXDN96). The generator picks encrypted synthetic vectors (`sim_p25_aes_dibits`,
`sim_nxdn48_aes_dibits`, `sim_nxdn96_aes_dibits`, public test key/KID 1); no audio flag is needed.
DMR mode 4 is unchanged: DMR framing and voice/decryption run inside the stock HF6853, not on the
AT32, so the on-chip simulator cannot inject encrypted DMR voice. DMR AES-256 decrypt is covered by
the host `dmrAesTest`; on-radio DMR encrypted RX needs live RF or the HF6853 emulator path.

Prepared diag image for the next flash:
`/tmp/radtel/rfoundry_rt4d_diag_sim_aesrx.bin`, SHA-256
`ac0b9e3865661d98e87cf370b7bfec9937a20133994cffdbac9751256ca79476`, 228,124 B flash (93.60%),
48,368 B RAM (98.95%, 512 B free), fixed updater entry at `0x0803E000`. Do not flash until the
current soak finishes; then test `C0 09 01 08 <hz> C0`, `C0 09 02 08`, `C0 09 03 08` and confirm
P25/NXDN lock plus `ap`/`ab`/`af` playback counters advance as in clear modes, with clean stop.

## Session 6: key-probe identification of the three direct keys

The three keys outside the 4x4 matrix were identified on the bench with a Development
key-probe build (`KEY_PROBE=y` in board.mk adds `-DRT4D_KEY_PROBE`; the probe build maps
KEYIN1-3 to their key bits and prints `K xx` for each newly pressed raw key bit on USART6
at 115200 while diag text is still emitted). Capture was read raw from K1:

- `K 10` (bit 16, `KEY_F2`) = four-squares/menu-icon key **above the green MENU/OK key**
  (KEYIN1 / PF1)
- `K 11` (bit 17, `KEY_F1`) = **upper side key below PTT** (KEYIN2 / PA8)
- `K 12` (bit 18, `KEY_MONI`) = **lower side key below PTT** (KEYIN3 / PA9)

Normal builds leave direct[] unmapped; `KEY_PROBE=y` only changes that for probe builds.
See docs/spec/hardware-rt4d.md for the full matrix/direct-key table. Useful future
assignments: one side key for the mode switch picker, the others for configure shortcuts.
