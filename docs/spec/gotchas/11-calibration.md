<!-- SPDX-License-Identifier: MIT -->

# Gotchas 11: Calibration

Part of [the gotchas](../gotchas.md): how entries are written, the status words and the other sections.

**11.1 Reference oscillator sign (HR_C5000 board).** regs 0x47 / 0x48 / 0x04 = 0x7F minus the calibration value, DAC2 =
cal × 4 + 0x600 (sign was inverted, DAC2 fixed at mid scale). The calibration read also overflowed its 512-byte buffer
with a third 256-byte block.

**11.3 A factory table's odd points are not calibration.** In the 9-point rows of a 512-byte factory table only the even
points are measured; the odd slots hold the neighbors' mean, or on some units other values (one DMR modulation row had
odd slots 5 below and 15 above it). The points sit on the table's band ends split by halving, not on a fixed grid or the
frequency list's other entries. A reader that takes all 9 as stored sent DMR 31 % high on one unit. The readers of this layout share
`radio/cal_curve.h`'s helpers; a new one uses them too.
