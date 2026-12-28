// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A per-block bad-block substitution table over an SPI NAND (spi_nand_bbt.h, docs/spec/spi-nand-bbt.md)
#include <stddef.h>
#include "spi_nand_bbt.h"

#define OFF_REPLACED	0x0FAu
#define OFF_COUNT	0x1F6u

static uint16_t rd16(const uint8_t *p)
{
	return (uint16_t)(p[0] | (p[1] << 8));
}

bool spi_nand_bbt_copy_written(const uint8_t *copy)
{
	return copy != NULL && copy[SPI_NAND_BBT_WRITTEN_OFFSET] == SPI_NAND_BBT_WRITTEN_MARK;
}

bool spi_nand_bbt_map(const uint8_t *copy, uint32_t blocks, uint32_t addr, uint32_t *physical)
{
	if (!spi_nand_bbt_copy_written(copy) || physical == NULL) {
		return false;
	}
	uint32_t block = addr >> SPI_NAND_BBT_BLOCK_BITS;
	uint8_t count = copy[OFF_COUNT];
	if (count > SPI_NAND_BBT_MAX_ENTRIES) {
		return false;	// a torn or erased field (0xFF on an erased copy): never guess
	}
	for (uint16_t i = 0; i < count; i++) {
		if (rd16(copy + 2u * i) == block) {
			block = rd16(copy + OFF_REPLACED + 2u * i);
			break;
		}
	}
	if (block >= blocks) {
		return false;	// a corrupt replacement entry, or addr past the chip
	}
	*physical = (block << SPI_NAND_BBT_BLOCK_BITS) | (addr & (SPI_NAND_BBT_BLOCK_SIZE - 1u));
	return true;
}

static bool find_slot(spi_nand_bbt_read_fn read, void *ctx, uint32_t *slot)
{
	uint32_t last = SPI_NAND_BBT_COPIES;
	bool ok = true;
	for (uint32_t k = 0; k < SPI_NAND_BBT_COPIES && ok; k++) {
		uint8_t mark;
		ok = read(ctx, k * SPI_NAND_BBT_COPY_STEP + SPI_NAND_BBT_WRITTEN_OFFSET, &mark, sizeof mark);
		if (ok) {
			if (mark != SPI_NAND_BBT_WRITTEN_MARK) {
				break;
			}
			last = k;
		}
	}
	if (!ok || last == SPI_NAND_BBT_COPIES) {
		return false;
	}
	*slot = last;
	return true;
}

bool spi_nand_bbt_load(spi_nand_bbt_read_fn read, void *ctx, uint8_t *copy)
{
	uint32_t slot;
	return find_slot(read, ctx, &slot) && read(ctx, slot * SPI_NAND_BBT_COPY_STEP, copy, SPI_NAND_BBT_COPY_LEN);
}

bool spi_nand_bbt_find(spi_nand_bbt_read_fn read, void *ctx, uint32_t *slot)
{
	return find_slot(read, ctx, slot);
}

bool spi_nand_bbt_map_at(spi_nand_bbt_read_fn read, void *ctx, uint32_t slot, uint32_t blocks, uint32_t addr,
			  uint32_t *physical)
{
	if (physical == NULL) {
		return false;
	}
	uint32_t base = slot * SPI_NAND_BBT_COPY_STEP;
	uint8_t count;
	if (!read(ctx, base + OFF_COUNT, &count, sizeof count)) {
		return false;
	}
	if (count > SPI_NAND_BBT_MAX_ENTRIES) {
		return false;	// a torn or erased field (0xFF on an erased copy): never guess
	}
	uint32_t block = addr >> SPI_NAND_BBT_BLOCK_BITS;
	for (uint16_t i = 0; i < count; i++) {
		uint8_t e[2];
		if (!read(ctx, base + 2u * i, e, sizeof e)) {
			return false;
		}
		if (rd16(e) == block) {
			uint8_t r[2];
			if (!read(ctx, base + OFF_REPLACED + 2u * i, r, sizeof r)) {
				return false;
			}
			block = rd16(r);
			break;
		}
	}
	if (block >= blocks) {
		return false;	// a corrupt replacement entry, or addr past the chip
	}
	*physical = (block << SPI_NAND_BBT_BLOCK_BITS) | (addr & (SPI_NAND_BBT_BLOCK_SIZE - 1u));
	return true;
}

bool spi_nand_bbt_reserved_at(spi_nand_bbt_read_fn read, void *ctx, uint32_t slot, uint32_t block, bool *reserved)
{
	uint32_t base = slot * SPI_NAND_BBT_COPY_STEP;
	uint8_t count;
	*reserved = false;
	if (!read(ctx, base + OFF_COUNT, &count, sizeof count) || count > SPI_NAND_BBT_MAX_ENTRIES) {
		return false;
	}
	for (uint16_t i = 0; i < count && !*reserved; i++) {
		uint8_t e[2], r[2];
		if (!read(ctx, base + 2u * i, e, sizeof e) || !read(ctx, base + OFF_REPLACED + 2u * i, r, sizeof r)) {
			return false;
		}
		*reserved = rd16(e) == block || rd16(r) == block;
	}
	return true;
}
