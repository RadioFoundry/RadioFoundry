// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The FOTA image staged in SPI NAND (nand_fota.h). The layer mounts at the first use; a failed mount is tried again at
// the next call. Nothing in the BL2 programs or erases the NAND
#include <stddef.h>
#ifdef BOOT_STAGE
#include "nand_fota.h"

static spi_nand_t *chip;
static fota_flash_t flash;

static bool stage_read(void *ctx, uint32_t off, void *dst, uint32_t len)
{
	(void)ctx;
	return spi_nand_read(chip, off, dst, len);
}

const fota_flash_t *nand_fota_stage_flash(spi_nand_t *nand)
{
	if (!spi_nand_probe(nand)) {
		return NULL;
	}
	chip = nand;
	flash.size = spi_nand_size(nand);
	flash.erase_size = (uint32_t)nand->page_size * nand->pages_per_block;
	flash.prog_size = nand->page_size;
	flash.read = stage_read;
	return &flash;
}
#else
#include "config.h"
#if CONFIG_FOTA
#include "nand_fota.h"

static bool mounted;

// Called with the lock held
static bool mount(void)
{
	if (!mounted) {
		// ready() again after: a bad-block table lookup that fails during the mount leaves blocks out
		mounted = board_nand_fota.ready() && nand_blocks_mount(board_nand_fota.nb) && board_nand_fota.ready();
	}
	return mounted;
}

bool nand_fota_read(void *ctx, uint32_t off, void *dst, uint32_t len)
{
	(void)ctx;
	board_nand_fota.lock();
	bool ok = mount() && nand_blocks_read(board_nand_fota.nb, off, dst, len);
	board_nand_fota.unlock();
	return ok;
}

bool nand_fota_erase(void *ctx, uint32_t off)
{
	(void)ctx;
	board_nand_fota.lock();
	bool ok = mount() && nand_blocks_erase(board_nand_fota.nb, off);
	board_nand_fota.unlock();
	return ok;
}

bool nand_fota_program(void *ctx, uint32_t off, const void *src, uint32_t len)
{
	(void)ctx;
	board_nand_fota.lock();
	bool ok = len == NAND_BLOCKS_SECTOR && mount() && nand_blocks_replace(board_nand_fota.nb, off, src);
	board_nand_fota.unlock();
	return ok;
}

// The open copy commits first, so the block named is the one holding every write
bool nand_fota_block(uint32_t b, uint16_t *phys)
{
	const nand_blocks_t *nb = board_nand_fota.nb;
	board_nand_fota.lock();
	bool ok = mount() && nand_blocks_sync(board_nand_fota.nb) && b < nb->blocks && nb->map[b] != NAND_BLOCKS_NONE;
	if (ok) {
		*phys = (uint16_t)(board_nand_fota.first + nb->map[b]);
	}
	board_nand_fota.unlock();
	return ok;
}

// A NAND that doesn't answer, or whose staging blocks don't mount: no staging, the radio runs on
bool nand_fota_ready(void)
{
	board_nand_fota.lock();
	bool ok = mount();
	board_nand_fota.unlock();
	return ok;
}
#endif
#endif
