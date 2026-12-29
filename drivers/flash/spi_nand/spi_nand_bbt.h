// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A per-block bad-block substitution table over an SPI NAND (docs/spec/spi-nand-bbt.md). Factory data sits at its own
// byte address, but a read must still go through the table: a listed block is replaced by its spare, every other
// block is read as given. A reader never writes the table or the factory data.
#ifndef SPI_NAND_BBT_H
#define SPI_NAND_BBT_H

#include <stdint.h>
#include <stdbool.h>

#define SPI_NAND_BBT_BLOCK_BITS		17u	// 128 KB blocks: block = address >> 17
#define SPI_NAND_BBT_BLOCK_SIZE		(1u << SPI_NAND_BBT_BLOCK_BITS)
#define SPI_NAND_BBT_COPIES		125u	// copies in physical block 0, one every SPI_NAND_BBT_COPY_STEP
#define SPI_NAND_BBT_COPY_STEP		0x400u
#define SPI_NAND_BBT_COPY_LEN		0x1F8u	// bytes of one copy: the bad-block and replacement entries, then the
						// written mark and the entry count
#define SPI_NAND_BBT_MAX_ENTRIES	125u	// (bad block, replacement) pairs one copy can hold; not SPI_NAND_BBT_COPIES
#define SPI_NAND_BBT_WRITTEN_OFFSET	0x1F4u	// the one byte that marks a copy written
#define SPI_NAND_BBT_WRITTEN_MARK	0x55u

// True when a copy (SPI_NAND_BBT_COPY_LEN bytes) carries the written mark at +SPI_NAND_BBT_WRITTEN_OFFSET
bool spi_nand_bbt_copy_written(const uint8_t *copy);

// A read of len bytes at a byte address in physical block 0, true on success; ECC-tolerant, as factory pages need
typedef bool (*spi_nand_bbt_read_fn)(void *ctx, uint32_t addr, void *buf, uint32_t len);

// Finds the current copy in physical block 0 — the last of the first run of written copies, probed one byte at a
// time so no full copy is read until the one that's wanted — and copies it into copy (SPI_NAND_BBT_COPY_LEN bytes).
// False with no table at all, or a read failure partway through the scan (never a stale or partial copy).
bool spi_nand_bbt_load(spi_nand_bbt_read_fn read, void *ctx, uint8_t *copy);

// The same scan as spi_nand_bbt_load, but keeping only the current copy's slot index (0..SPI_NAND_BBT_COPIES-1), not
// the copy itself: for a board whose task stacks or static RAM can't spare SPI_NAND_BBT_COPY_LEN bytes. False with
// no table at all, or a read failure partway through the scan.
bool spi_nand_bbt_find(spi_nand_bbt_read_fn read, void *ctx, uint32_t *slot);

// The physical address for addr through the copy at slot (from spi_nand_bbt_find), reading only the few bytes each
// step needs (the entry count, then one entry at a time) rather than a whole copy. blocks is the chip's own block
// count, to reject a corrupt or torn copy rather than map past it. False for a corrupt entry count, an out-of-range
// replacement block, a read failure, or a NULL physical.
bool spi_nand_bbt_map_at(spi_nand_bbt_read_fn read, void *ctx, uint32_t slot, uint32_t blocks, uint32_t addr,
			  uint32_t *physical);

// Whether the copy at slot lists block as bad or as a replacement: a block RadioFoundry never programs or erases.
// False for a corrupt entry count or a read failure.
bool spi_nand_bbt_reserved_at(spi_nand_bbt_read_fn read, void *ctx, uint32_t slot, uint32_t block, bool *reserved);

// The physical address for addr through the table's current copy (SPI_NAND_BBT_COPY_LEN bytes, already chosen as the
// last of the first run of written copies): addr's own block, or its replacement when the table lists it. blocks is
// the chip's own block count, to reject a corrupt or torn copy rather than map past it. False for an unwritten copy,
// a corrupt entry count, an out-of-range replacement block, or a NULL physical.
bool spi_nand_bbt_map(const uint8_t *copy, uint32_t blocks, uint32_t addr, uint32_t *physical);

#endif
