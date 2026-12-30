// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The GD32F30x / AT32F403A own flash for FOTA (iflash.h): page-aligned erases and word programs through the FMC. No ECC:
// a read is a copy
#if defined(BOOT_STAGE)
#define IFLASH_ON	1
#else
#include "config.h"
#define IFLASH_ON	CONFIG_FOTA
#endif

#if IFLASH_ON
#include <string.h>
#include "gd32f30x.h"
#include "iflash.h"

static bool ready;

// The FMC's banks come from the part's size, read once
static void init(void)
{
	if (!ready) {
		fmc_init(GD32_FLASH_SIZE_KB);
		ready = true;
	}
}

bool iflash_erase(uint32_t addr)
{
	init();
	return addr % IFLASH_PAGE == 0 && addr >= GD32_FLASH_START && fmc_erase(addr) && fmc_erase(addr + FMC_SECTOR);
}

bool iflash_program(uint32_t addr, const void *src, uint32_t len)
{
	init();
	if (addr % IFLASH_UNIT != 0 || len % IFLASH_UNIT != 0 || addr < GD32_FLASH_START) {
		return false;
	}
	if ((uintptr_t)src % 4u == 0) {
		return fmc_program(addr, src, len / 4u);
	}
	const uint8_t *s = src;
	for (uint32_t i = 0; i < len; i += 4u) {
		uint32_t w;
		memcpy(&w, s + i, 4u);
		if (!fmc_program(addr + i, &w, 1u)) {
			return false;
		}
	}
	return true;
}

bool iflash_read(uint32_t addr, void *dst, uint32_t len)
{
	memcpy(dst, (const void *)(uintptr_t)addr, len);
	return true;
}
#endif
