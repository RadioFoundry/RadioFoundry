<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->
# A per-block bad-block table over an SPI NAND

On some radios every read of the SPI NAND, factory data included, must go through a substitution table kept in
physical block 0: a byte address's own 128 KB block is used unless the table lists it, in which case its spare
block is used instead. RadioFoundry applies the table through `drivers/flash/spi_nand/spi_nand_bbt.c` and never
writes it or the factory data behind it. A board that uses it says so on its hardware page.

## 1. The table

Physical block 0 holds up to `SPI_NAND_BBT_COPIES` (125) copies, `SPI_NAND_BBT_COPY_LEN` (0x1F8) bytes each, at
`SPI_NAND_BBT_COPY_STEP` (0x400) apart. The current copy is the last of the first run of copies, starting at copy 0,
whose own written mark is set; a chip with no table at all fails already at copy 0.

| Offset in a copy | Bytes | Content |
|---|---|---|
| 0 | 2 x up to 125 | Bad block numbers, 16-bit little-endian (`block = address >> 17`) |
| 0x0FA | 2 x up to 125 | The replacement block for each entry, in the same order, 16-bit little-endian |
| 0x1F4 | 1 | `0x55`: this copy is written |
| 0x1F6 | 1 | The number of entries |

## 2. Mapping a byte address

1. Take the address's block: `block = address >> 17`.
2. If `block` is one of the copy's listed bad blocks, replace it with that entry's replacement block.
3. The physical address is `(block << 17) | (address & 0x1FFFF)`.

A block not listed maps to itself: unlike a cumulative block map, a reader needs no address below the one it wants,
only the current copy. Reading a listed block's address unmapped returns whatever that bad block now holds, not the
data moved to its replacement.

A reader rejects a copy whose entry count is over 125, or whose chosen block (an unlisted address, or a listed one's
replacement) is outside the chip, rather than guess from a torn or corrupt copy.

## 3. Readers

| Case | What a reader does |
|---|---|
| Copy 0 isn't written | The chip has no table at all: read the address as given. Factory data carries its own marks, which say whether it is there |
| A read fails while finding the current copy | Read the address as given this time and scan again at the next read: a failed scan never stands for the boot |
| The replacement for a listed block doesn't itself map elsewhere (it never should) | Read the replacement as is |

## 4. The shared NAND store

A board sets `bbt` in its `nand_store_cfg_t` when its chip carries the table. Then:

- `nand_store_read` and `nand_store_read_any` map each 128 KB block of a read through the current copy.
- Every range's `block_bad` reports the blocks the copy lists, bad or as a replacement, as bad, so RadioFoundry never
  programs or erases them.
- While a table on the chip can't be read (a read fails, or its entry count is corrupt), `nand_store_mount` refuses
  and `block_bad` fails for every block, so no range is programmed or erased: a listed block could be in it. A lookup
  that fails later in a mount fails that mount the same way. The next mount reads the table again. Reads at a byte
  address go on as in section 3.
- Each mount decides once whether the chip has a table. A range mounted outside `nand_store_mount` (the update's
  staging range) is used only while `nand_store_writable` is true, checked before and after its own mount.
- An ECC error alone doesn't make a table unreadable: a copy with its written mark is used as it reads.
- A chip has no table when copy 0 reads back without an ECC error and without its written mark. It mounts, with no
  block reserved.
- The store keeps only the current copy's number in RAM and reads the entries from block 0 as needed.
