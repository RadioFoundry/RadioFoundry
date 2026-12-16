# RT-4D Windows VM: OEM DMR Upgrade Tool runbook

How to drive the UTM Windows VM that flashes the RT-4D HF6853 (BK7252) baseband
with the stock `DMR Upgrade Tool`. On a radio running the diagnostic
RadioFoundry AT32 build (`K1_UPDATE=y`), use the relay's `--kiss-dmr` mode
instead of MENU+power: it sends KISS `0x0F`, forwards the tool's paced CONNECT
stream, disables hold-baud, and strips diagnostics/banner (see
`docs/testing/rt4d-diag-k1-update.md`). The MENU+power flow below remains the
stock-AT32 fallback.

> **Bench status (2026-12-15): HF6853 patch flash COMPLETE.**
> After two earlier partial/aborted captures (see failure notes below), a clean
> red-mode retry with `Z:\hf6853_patch_1.2.0.24.bin` finished in 177 s: the
> tool reported `CRC: 0x411d0233, 0x411d0233` (host == chip), the relay log
> shows the final write ACK at `0x185000` plus the disconnect ACK, and the
> HF6853 rebooted with banner `VERSION:01020024` and normal heartbeat. The
> RadioFoundry AT32 image (`build/rt4d/rfoundry_rt4d.bin`, 199,860 B,
> SHA-256 `280a7066…`) was then flashed over K1 in green-loader mode
> (246/246 chunks, 31.6 s). The VM is stopped and the relay killed.
>
> Earlier aborted attempt: the tool was pointed at
> `F:\FM100B_V1.2.0.24_20251010.bin` (stock) and only reached 149/373 write
> ACKs (`0x11000`–`0xA5000`), yet still displayed "success / 0% / sent: 0".
> That display was misleading; always verify the CRC pair and final ACK.
> Never trust a single monitor line that counts total ACKs across runs: an
> old monitor mistakenly counted the previous partial run and printed
> `COMPLETE` at `0x169000`. Count 373 consecutive ACKs from `0x11000` through
> `0x185000` in the current run. The relay log is buffered (flushed every 100
> lines and at exit), so a 20 s quiet period near the end can appear as a
> false stall while the tool/CRC check is still finishing.

## Locations

| Item | Path / value |
|---|---|
| UTM VM bundle | `/Users/dev/Library/Containers/com.utmapp.UTM/Data/Documents/Harbormaster Radio Windows 10 Stock.utm` |
| VM UUID / name | `C505DC8D-DF61-4966-B6ED-06F50A8B864C` / `Harbormaster Radio Windows 10 Stock` |
| `utmctl` | `/Applications/UTM.app/Contents/MacOS/utmctl` |
| VM display | QEMU `-vnc 127.0.0.1:1` → host VNC `127.0.0.1:5901` (not 5900) |
| VM COM1 | QEMU `-serial tcp:127.0.0.1:4555,server=on,wait=off` |
| K1 serial | `/dev/cu.usbserial-A50285BI` (FTDI, 115200) |
| OEM tool ISO | `.../Harbormaster Radio Windows 10 Stock.utm/Data/updater.iso`, mounted in Windows as `F:` (read-only) |
| Patched image share | host `~/Desktop/Harbormaster-Radio-Bridge/` → Windows `Z:\` |
| Patch to burn (V1.2.0.24) | host `.../Harbormaster-Radio-Bridge/hf6853_patch_1.2.0.24.bin` (SHA-256 `13f03fc1e23bb1362389f910c9ec3d2dd23efc00e0bc729c731e8994d2879c04`) |
| Stock recovery image | `F:\FM100B_V1.2.0.24_20251010.bin` (SHA-256 `e4b679d39c972d09123dad62b6a50830f06bb73f91a4cdafa11ee958ed5cddb4`) |
| Relay | `RadioFoundry-RT-4D/tools/rt4d_hf6853_vm_mitm.py` (not a git checkout; edit/run from that tree) |
| Relay log | `/tmp/radtel/vm_relay_new.log` for the 2026-12-15 attempt |

`F:` is the read-only ISO with the OEM tool and the **stock** `.24` image.
The patch is in `Z:` (shared folder). Always confirm the `Burn files:` field
shows `Z:\hf6853_patch_1.2.0.24.bin`, not the `F:\FM100B...` stock file.

## Procedure

1. **Start the VM** (if it is not already running):
   ```sh
   /Applications/UTM.app/Contents/MacOS/utmctl start C505DC8D-DF61-4966-B6ED-06F50A8B864C
   /Applications/UTM.app/Contents/MacOS/utmctl status C505DC8D-DF61-4966-B6ED-06F50A8B864C
   ```
   The VM boots Windows 10 with the OEM tool ISO mounted; QEMU listens on
   `127.0.0.1:4555` and VNC on `127.0.0.1:5901`.

2. **Put the correct patch in the shared folder** before starting the tool:
   ```sh
   cp build/rt4d/hf6853/hf6853_patch_1.2.0.24.bin \
      "/Users/dev/Desktop/Harbormaster-Radio-Bridge/hf6853_patch_1.2.0.24.bin"
   shasum -a 256 "/Users/dev/Desktop/Harbormaster-Radio-Bridge/hf6853_patch_1.2.0.24.bin"
   # must be 13f03fc1e23bb1362389f910c9ec3d2dd23efc00e0bc729c731e8994d2879c04
   ```
   (`build/rt4d/hf6853/hf6853_patch_1.2.0.24.bin` is the reproducible builder
   output; the copy used on 2026-12-15 lives at `/tmp/rt4d_patch24_v4/` too.)

3. **Start the serial relay** (stock-AT32 bridge mode; it does not reset the
   radio and does not send KISS):
   ```sh
   cd "/Users/dev/Documents/Codex/Radio Projects/RadioFoundry-RT-4D"
   "/Users/dev/Documents/Codex/Radio Projects/rt4d-cps/.venv/bin/python" \
     tools/rt4d_hf6853_vm_mitm.py \
     --tcp 127.0.0.1:4555 \
     --radio /dev/cu.usbserial-A50285BI \
     --no-kiss --no-hold-baud \
     --log /tmp/radtel/vm_relay.log
   ```
   Keep it running in the background. Only one process may hold
   `/dev/cu.usbserial-A50285BI`. The relay holds `CLOSE_WAIT` after the VM
   tool disconnects; kill it manually when done (`pkill -f
   rt4d_hf6853_vm_mitm.py`), otherwise the serial port stays busy.
   Do not run `/tmp/radtel/flash_hf6853_full.py` directly on K1 while the
   stock AT32 is installed: it only sees the normal `68 3E ...` heartbeat and
   no Beken connect ACK.

4. **Drive the Windows GUI over VNC** (`127.0.0.1:5901`, no password). Local
   macOS `osascript`/System Events is not allowed assistive access, so use a
   tiny RFB client. An ad-hoc helper used on 2026-12-15 was
   `/tmp/radtel/vnc_lib.py` (ephemeral; recreate if `/tmp` was wiped). It
   connects to `127.0.0.1:5901` with RFB 3.8 no-auth and supports
   `screenshot(path)`, `click(x,y[,double])`, `press(keysym)`,
   `combo(*keysyms)` and `type_text(text)`. `Super_L` is `0xFFEB`, `Return`
   `0xFF0D`, `Ctrl` `0xFFE3`. Do not type into the macOS host; send events to
   the VNC server.
   - In Windows, launch the tool with Run (`Super+R`) or Explorer:
     `"F:\DMR Upgrade Tool\DMR Upgrade Tool.exe"`.
   - Confirm the window is `HF685X Software upgrade tools V1.0.16`.
   - Pick `COM1` and `115200bps`.
   - Click **Browse**, go to `Z:\`, select `hf6853_patch_1.2.0.24.bin`.
   - Confirm `Burn files:` shows the `Z:\hf6853_patch_...` path, then click
     **Burn**.

5. **Catch the HF6853 boot window.** The tool must be in its connect loop
   *before* the HF6853 boots. With stock AT32 V3.22 installed, power the
   radio into DMR update mode (stock bridge, red LED; relay banner says
   "MENU+power"). If it was already powered in the wrong mode, power-cycle
   it into DMR update mode while the tool is retrying. The connect ACK is
   `04 0E 05 01 E0 FC 01 00`; the normal-mode heartbeat is
   `68 3E 3F 00 48 C1 00 00 10` and means the bootloader was not caught.

6. **Verify the flash from the relay log, not the GUI.** The tool can show
   `success`, `progress 0%`, `data is sent: 0` on an incomplete transfer.
   Wait until the GUI reports done and then check:
   ```sh
   python3 - <<'PY'
   import re
   p = '/tmp/radtel/vm_relay.log'
   erases = writes = 0
   last = None
   for line in open(p, errors='replace'):
       m = re.search(r'CHIP->TOOL.*\)\s+([0-9A-F ]+)$', line.strip())
       if not m:
           continue
       h = m.group(1).split()
       if h[:9] == ['04','0E','FF','01','E0','FC','F4','07','00']:
           erases += 1
       elif h[:9] == ['04','0E','FF','01','E0','FC','F4','06','00'] and len(h) >= 15:
           writes += 1
           last = int.from_bytes(bytes.fromhex(''.join(h[11:15])), 'little')
   print('erase ACKs:', erases, '(want 43)')
   print('write ACKs:', writes, '(want 373)')
   print('last write address:', hex(last) if last is not None else None, '(want 0x185000)')
   PY
   ```
   Good signs: 43 erase ACKs, 373 write ACKs starting at `0x11000`, last
   `0x185000`, no gap, and enough time for all blocks (~90 s+). Bad signs:
   fewer ACKs, log stops mid-block, `CLOSE_WAIT` on TCP 4555, or the tool
   chose an `F:\` file. The old reference capture `/tmp/radtel/hf_vm2.log`
   only reached `0x17C000`/363 write ACKs and is **not** a complete-flash
   proof by itself.

7. **Shut down and clean up** once verified:
   ```sh
   pkill -f rt4d_hf6853_vm_mitm.py || true
   /Applications/UTM.app/Contents/MacOS/utmctl stop C505DC8D-DF61-4966-B6ED-06F50A8B864C
   /Applications/UTM.app/Contents/MacOS/utmctl list | grep Harbormaster   # expect stopped
   lsof /dev/cu.usbserial-A50285BI   # expect no output
   ```
   Closing the VM window via the guest Start menu is not enough; use
   `utmctl stop` if the guest is unresponsive. The relay loop does not exit
   on peer close, so always kill it explicitly.

8. **After HF6853 verifies:** boot the stock DMR image once and confirm normal
   DMR operation/version. Then (and only then) flash the RadioFoundry AT32
   build over K1 using the green-loader/factory-loader flow and
   `rt4d-cps/flash_firmware.py --yes --slow` (see the bring-up notes). Keep
   the matching stock AT32 V3.22 and stock HF6853 `.24` images on hand for
   recovery. "Set the 4D to green" is the AT32 loader step, not part of the
   HF6853 OEM flash.

## Known failure modes from 2026-12-15

- Direct serial probe on K1 returned `68 3E 3F 00 48 C1 00 00 10` (stock
  normal heartbeat) instead of the Beken ACK; the HF6853 was not in its
  bootloader. Use the stock AT32 + OEM tool cycle.
- The VM's COM1 only reaches the radio when the relay is running; without it
  TCP 4555 returns nothing and the tool silently stalls.
- Copying the patch into `Z:` after the tool was already open/armed did not
  change the selected file; Browse and select `Z:\` explicitly.
- The GUI's final `success` screen was false: 149/373 blocks had been ACKed,
  the tool was pointing at the stock `F:` file, and the socket was already in
  `CLOSE_WAIT`. Trust only the relay ACK count and a fresh boot.
- VNC port is `5901`; macOS accessibility scripting is unavailable. The VM
  must be started with its current `-vnc 127.0.0.1:1` argument (see
  `config.plist` `QEMU.AdditionalArguments`).
