<!-- SPDX-License-Identifier: MIT -->

# Gotchas 11: Calibration

Part of [the gotchas](../gotchas.md): how entries are written, the status words and the other sections.

**11.1 Reference oscillator sign (HR_C5000 board).** regs 0x47 / 0x48 / 0x04 = 0x7F minus the calibration value, DAC2 =
cal × 4 + 0x600 (sign was inverted, DAC2 fixed at mid scale). The calibration read also overflowed its 512-byte buffer
with a third 256-byte block.
