<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# Flash parts

One table, `FLASH_PARTS_TABLE` in `drivers/flash/flash_parts.h`, names every external flash part RadioFoundry uses,
NOR and NAND, on every radio. Boards never list parts of their own. A radio can carry a part nobody has
reported yet, so a part that isn't in the table is still used.

| Kind | Key | What the table gives | A part not in it |
|---|---|---|---|
| SPI NOR | JEDEC maker and memory type (the 0x9F reply's first two bytes): a family | Block protection is cleared at start (below) | Used the same way, but its status registers are never written |
| SPI NAND | Maker and device ID | The block count (128 KB blocks, 2 KB pages, 64 a block) | The board's own geometry |

The NOR families are Winbond W25Q (EF 40), GigaDevice GD25Q (C8 40), Puya PY25Q (85 20) and Boya BY25Q (68 40), all
with the commands `drivers/flash/spi_nor` sends.

The size of every NOR part comes from the capacity code (the 0x9F reply's third byte), 0x10 to 0x18 for 64 KB to 16 MB.
A larger part (0x19 to 0x22) is used as 16 MB, because the driver sends 3-byte addresses only. Any other code, or no
answer, is a flash failure: size 0, and the platform neither reads nor writes the chip.

What the driver needs from a NOR part, listed or not:

| Command | Use |
|---|---|
| 0x9F | JEDEC ID |
| 0x03 | Read, 3-byte address |
| 0x06, 0x02 | Write enable, page program of up to 256 bytes |
| 0x20 | Erase a 4 KB sector |
| 0x05 | Status register 1: bit 0 busy, bit 1 write enabled |
| 0x48 | Read a security register, only on radios that keep their calibration there |
| 0x4B | Unique ID, only for the chip ID of HR_C7000 radios |

A smaller part than a board's map needs still gets no areas (`hal_flash_map_for`), so a board needs no size check of
its own.

A NOR part that arrives with block protection set (status register 1 BP and TB/SEC bits, or status register 2 CMP)
ignores every erase and program. On a part of a listed family, `spi_nor_probe` clears those bits with a volatile status
register write (0x50, then 0x01 or 0x31), so the chip is writable until the next power-up and the next start clears
them again. Nothing is written to the chip's nonvolatile status bits, and the status register 2 lock bits are written
back as read. If the writes don't take (status register protect with the WP pin held low), the chip stays read-only as
before. The bits differ between makers, so a part that isn't in the table keeps its protection.

Adding a part:

- Record its ID from the radio (the diagnostics `flash` line, or the support line), then add one `FLASH_NOR` or
  `FLASH_NAND` entry. A new NOR family must answer the commands the driver sends.
- `tests/host/spiNorTest.c` and `spiNandTest.c` cover the table, and `dataFlashTest.c` starts a radio's storage and
  calibration on listed and unlisted NOR parts. `tools/boards.py check` refuses a `board.toml`
  `hil.flash_jedec` entry whose family isn't in it, and the host tools read the NAND block counts from it.
