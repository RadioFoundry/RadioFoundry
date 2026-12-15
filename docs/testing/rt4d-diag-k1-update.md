# RT-4D K1 diagnostic / no-button update build

Status: **rebuilt after the first bench install found two bugs; awaiting one green-loader reinstall.**

Bench note (2026-12-15): the first diagnostic image flashed over the green loader
(246/246 chunks) but its K1 output came out at 347,826 baud instead of 115,200.
`board_early_init` never called `at32_clock_init`; the 144 MHz clock was left
unset and every UART divisor was ~3x off, which also explains the silent HF6853
(`calok=0 rep=0`) and failed VFO auto-detect. Also, KISS commands live in the
low nibble, so `0x10 "AT32"` was parsed as port 1 and ignored; the updater
command is now `0x0B "AT32"`. The rebuilt image was required because the old
image could not be steered into its own updater.

Build (from `RadioFoundry-full/`):

```sh
make BOARD=rt4d K1_UPDATE=y -j4
cp build/rt4d/rfoundry_rt4d.bin build/rt4d/rfoundry_rt4d_diag.bin
```

The resulting image is `build/rt4d/rfoundry_rt4d_diag.bin`, 245,264 bytes. It
reserves the top 8 KiB of application flash (`0x0803E000..0x0803FFFF`) for a
resident K1 updater; the normal app lives below it (FLASH 203,064 B of 238 KiB,
updater 1,552 B, RAM 45,464 B of 48,880 B). The factory loader
(`0x08000000..0x080027FF`) is never touched.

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
and `fb` (FM fallbacks). `read_diag.py` now opens 115200 8N1:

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
.venv/bin/python flash_firmware_k1.py --file "../RadioFoundry-full/build/rt4d/rfoundry_rt4d.bin"

# Read-only: full 256 KiB internal flash backup (bootloader + app + updater)
.venv/bin/python flash_firmware_k1.py --dump rt4d-internal-flash.bin

# Read-only: app window only (0x08002800..0x0803DFFF)
.venv/bin/python flash_firmware_k1.py --read-app app-from-radio.bin
```

The host side was exercised end-to-end against a PTY mock of the updater for
write+verify and read-app (476 x 512 B chunks, exact match).

## HF6853 (DMR module) update

K1 KISS `0x0F [1]` enters the clean K1↔USART3 bridge: red LED, no `#PT/#PD`
text, HF6853 reset and connect burst, raw forwarding for the BK7252 bootloader.
After six seconds idle the bridge resets the AT32, leaving the module to boot
the new image.

```sh
.venv/bin/python flash_hf6853_k1.py \
  --image "../RadioFoundry-full/build/rt4d/hf6853/hf6853_patch_1.2.0.24.bin"
```

The script drives connect, 43-sector erase, 373 x 4 KiB blocks and disconnect
directly over K1; it was exercised against a PTY mock of the Beken bootloader
(43 erases, 373 writes, ACK/address checks match `hf_vm2.log`). No Windows VM
or physical key combos are needed after the one-time diag install.

## Still open

- Bench-verify the one-time diag flash, K1 updater read/write, DMR bridge, and
  the VFO auto-detect diagnostics (the `batt=...` fields are intended to show
  whether HF6853 replies and `5F5F` frames arrive).
- If HF6853 `rep=0` in VFO, check USART3/PB1 wiring/timing; if `rep>0` and
  `taps=0`, the calibration RX cave/gate; if `taps>0` and `locks=0`, the
  detector/threshold or data format.
