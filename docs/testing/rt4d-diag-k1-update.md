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
SHA-256 `78e442f9e8979d7edd338d0cf34fb50fd991e87237673fb72d1a6e70c6f8cd7b`.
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

## Still open

- Bench-verify VFO auto-detect diagnostics (`batt=...`: `rep`, `taps`,
  `calok`, `locks`) with the corrected PA6 MUX8 pin and 144 MHz clock.
- If `rep=0` in VFO, check USART3/PB1 wiring/timing; if `rep>0` and
  `taps=0`, check the calibration RX cave/gate; if `taps>0` and `locks=0`,
  check the detector/threshold or data format.
