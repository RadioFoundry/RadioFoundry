<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# Flash parts

One table, `FLASH_PARTS_TABLE` in `drivers/flash/flash_parts.h`, names every external flash part RadioFoundry uses,
NOR and NAND, on every radio. Drivers and platforms accept a part only through it, and boards never list parts of
their own.

| Kind | Key | What the table gives | A part not in it |
|---|---|---|---|
| SPI NOR | JEDEC maker and memory type (the 0x9F reply's first two bytes): a family | Accepted; the size comes from the capacity code (third byte), at most 16 MB with 3-byte addresses | `spi_nor_probe` reports size 0, so the platform stores nothing (a flash failure) |
| SPI NAND | Maker and device ID | The block count (128 KB blocks, 2 KB pages, 64 a block) | The board's own geometry |

The NOR families are Winbond W25Q (EF 40), GigaDevice GD25Q (C8 40), Puya PY25Q (85 20) and Boya BY25Q (68 40), all
with the commands `drivers/flash/spi_nor` sends. A smaller part than a board's map needs still gets no areas
(`hal_flash_map_for`), so a board needs no size check of its own.

A NOR part that arrives with block protection set (status register 1 BP and TB/SEC bits, or status register 2 CMP)
ignores every erase and program. `spi_nor_probe` clears those bits with a volatile status register write (0x50,
then 0x01 or 0x31), so the chip is writable until the next power-up and the next start clears them again. Nothing is
written to the chip's nonvolatile status bits, and the status register 2 lock bits are written back as read. If the
writes don't take (status register protect with the WP pin held low), the chip stays read-only as before.

Adding a part:

- Record its ID from the radio (the diagnostics `flash` line, or the support line), then add one `FLASH_NOR` or
  `FLASH_NAND` entry. A new NOR family must answer the commands the driver sends.
- `tests/host/spiNorTest.c` and `spiNandTest.c` cover the table. `tools/boards.py check` refuses a `board.toml`
  `hil.flash_jedec` entry whose family isn't in it, and the host tools read the NAND block counts from it.
