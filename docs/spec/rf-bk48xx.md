<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# BK48xx RF transceivers

The BK4819 and the BK4829 share one register map: frequency at 0x38 / 0x39 in 10 Hz units, state at 0x30, the
bandwidth at 0x43, status at 0x0C, sub-audio at 0x07 / 0x51 / 0x52, AF output at 0x47 / 0x48 and RSSI at 0x67. The
register access, frequency, state transitions, DCS and status helpers live once in
[bk48xx_io.h](../../drivers/rf/bk48xx/bk48xx_io.h). Direct-conversion radios run the table-driven engine
([bk48xx.h](../../drivers/rf/bk48xx/bk48xx.h)) on top of it, using each chip's defaults
([rf-bk4819.md](rf-bk4819.md), [rf-bk4829.md](rf-bk4829.md)); superhet radios run `bk4819.h` directly on `bk48xx_io.h`.
The FD6818 has another map and its own driver ([rf-fd6818.md](rf-fd6818.md)). Which radios carry which chip is in
[radios.md](radios.md).

## Chip defaults and board overrides

Each chip family exports its immutable defaults as a `const bk48xx_chip_t` (power-on, FM, DMR, AM and air-session
tables, bandwidths, burst sequences and state words) plus a zero-override `const bk48xx_setup_t`. A board that matches
the chip defaults uses that setup directly; a board whose front end or modem interface differs defines a small `const
bk48xx_setup_t` in its own board directory pointing at `.chip` and setting only the fields it overrides (AF/volume/DC
words, receive band table, C4FM/air bandwidths, AM/air tables, or extra FM/DMR words). Adding a new radio normally
requires no change under `drivers/rf/`.

The board supplies the bus pins, the RF switching and its tuning words.

## Identity

Every chip of the family names itself in register 0x00, the FD6818 included. Register 0x01 is a read-only part
constant ([bk48xx_id.h](../../drivers/rf/bk48xx/bk48xx_id.h)).

| 0x00 | Part | Driver |
|---|---|---|
| 0x4819 | BK4819 | the engine (`bk48xx.h`) with a BK4819 setup, or `bk4819.h` on `bk48xx_io.h` for superhet roles |
| 0x4829 | BK4829 | the engine (`bk48xx.h`) with a BK4829 setup |
| 0x6818 | FD6818 | `fd6818.h` |
| 0x7813 | the FD6818's sibling part | `fd6818.h` or `fd6818_job.h` |

| Item | Value |
|---|---|
| Soft reset | 0x00 = 0x8000, then 0x0000 |
| Support line | `<part> id XXXX rev XXXX`: 0x00 and 0x01 as read at start-up (`bk48xx_id_text`) |

## Accepted chips

A board lists the parts it drives in `board.mk`, by name: `BOARD_RF_CHIPS := bk4819 bk4829`. Each listed part sets
`RFOUNDRY_RF_<PART>` to 1, and only listed parts build their set-up into the image. At start-up the board reads 0x00
and maps a listed ID to its part. If the first read names no listed part, the board resets the chip and reads again.
An ID the board doesn't list leaves the radio without transmit.

A board whose chip is one of several BK48xx parts picks the set-up by the ID (`bk48xx_detect_id`) and checks that the
set-up's synthesizer locks. No lock blocks transmitting. A chip that reads 0x0000 or 0xFFFF falls back to trying each
set-up until one locks (`bk48xx_detect`).

## Transmit mute

| Method | Mute | Unmute |
|---|---|---|
| 0x50 (the default) | 0x50 = 0xBB18 (bit 15) | 0x50 = 0x3B18 |
| State | 0x30 = 0xC3FA: microphone ADC (bit 2) off, AF DAC (bit 9) on, as in the superhet set-up's tone transmit; 0x50 stays on | 0x30 = 0xC1FE |

`bk48xx_mute_method` selects the method at run time, so both can be compared on one image with a debug link memory
write (`CONFIG_DEBUG_MEM`).

## Bus timing

| Item | Value |
|---|---|
| Frame | CS low, 8-bit address, 16-bit data MSB first, CS high |
| Write | address with bit 7 = 0, then data high byte, low byte |
| Read | address with bit 7 = 1, release data line to input, wait 2 us, clock in 16 bits |
| Bit timing | data set while clock low; 1 us low, 1 us high |
| Data sampled by the chip on | the rising clock edge |
| Read sampling | MCU reads data while clock is high |

## Synthesizer lock

| Item | Value |
|---|---|
| Lock flag | 0x0C bit 9 |
| VCO calibration | starts on a 0 to 1 edge of 0x30 bit 15, as on every pass through idle to RX (0x0000 or 0x0200, then 0xBFF1). A band word written after the tune takes effect only at the next calibration |
| Two halves | The chip picks one of two VCO ranges at each calibration. 0x1A bits 7:0 read back its choice, whatever was written: 0x50 in the lower half, 0x80 in the upper half and in the gap |
| Gap | Between the halves neither locks. The 0x1A high byte and 0x40 bits 11:8 move neither edge (0.25 MHz steps, any combination) |
| Edges | Differ by RF section and unit: each board lists the edges measured on its own hardware page, with its receive ranges 1 MHz inside them |
