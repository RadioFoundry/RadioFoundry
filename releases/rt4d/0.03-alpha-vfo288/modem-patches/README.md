# RadioFoundry RT-4D v0.01 (alpha) — HF6853 patch kit

The same patch sources target two OEM layouts. Supply the unmodified Radtel DMR firmware download for your own modem revision. No OEM firmware is bundled.

| Version | Original application | Patched JAMCRC |
| --- | --- | --- |
| 1.2.0.24 | FM100B_V1.2.0.24_20251010.bin | F486EB0A |
| 1.2.0.32 | FM100B_V1.2.0.32_20260130.bin | FA0593EF |

Run `python3 apply_patch.py` (Windows `py apply_patch.py`) and enter the original file path. The script selects the layout by SHA-256 and saves a new file alongside the original. Keep the original for recovery. The script never opens a serial port. A successful file check cannot identify the chip in your radio.

Both outputs reproduced the ARM source builds byte for byte. Intended features include hard symbols at 2,400 and 4,800 symbols/s, discriminator capture, audio capture and PCM playback. The OEM DMR firmware update tool is the intended installation route. Hardware pairing with controller 8e66b8e2 remains unverified for these two specific outputs. Never cross-flash revisions. Hold installation until compatibility is confirmed. In particular the .32 vendor notes describe a channel parameter order change. The earlier .24 bench patch with JAMCRC 7BF87FB9 has different diagnostics and TX behavior.

## Applying a modem update

These patches target the RT-4D only. Download the original application from the matching Radtel DMR Upgrade Tool package. For .24 use package 251010. For .32 use package 260204. Check the modem version separately from the controller version. Run the patcher on the matching file and compare the printed checksum with the table above. If uncertain, stop. The script does not perform a version migration.

For developers with a confirmed recovery procedure, use the matching OEM **DMR Upgrade Tool** and the radio's supported modem update mode to select the generated RT4D-v0.01-alpha-HF6853 file. Follow the OEM connection procedure for your current controller. The AT32 app updater is a separate tool. A K1 maintainer installation may require the separate DMR bridge. If the tool cannot identify the target, do not write. Use stable power throughout and preserve calibration, settings and the recovery image. Verify the application checksum from the chip after writing. Treat an unavailable or mismatched result as unverified. Never attach OEM images, memory dumps or codeplugs to a public report.

To rebuild the same output from source instead of applying the delta, use Python 3 with the GNU Arm assembler, linker and objcopy on PATH. Run `python3 source/build_patch.py path/to/original.bin --out-dir output`. Compare the resulting SHA-256 with the entry for that version in patches.json.
