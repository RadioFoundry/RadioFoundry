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
	uint16_t count = rd16(copy + OFF_COUNT);
	if (count > SPI_NAND_BBT_MAX_ENTRIES) {
		return false;	// a torn or erased field (0xFFFF on an erased copy): never guess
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

bool spi_nand_bbt_load(spi_nand_bbt_read_fn read, void *ctx, uint8_t *copy)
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
	return ok && last != SPI_NAND_BBT_COPIES && read(ctx, last * SPI_NAND_BBT_COPY_STEP, copy, SPI_NAND_BBT_COPY_LEN);
}
