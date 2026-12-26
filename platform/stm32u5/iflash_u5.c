// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The STM32U5 flash, erased and programmed through the non-secure registers (iflash.h). Bank 2 is written while
// code runs from bank 1 (read while write); a write to the bank the code runs from stalls the fetch until it is done.
// The instruction cache is invalidated after each write, so code and data read the new bytes. Built with FOTA off too
// (the image stamp's self-stamp); the linker drops what nothing calls.
#include <string.h>
#include "stm32u5.h"
#include "iflash.h"

#define KEY1		0x45670123u
#define KEY2		0xCDEF89ABu
#define BANK_SIZE	0x100000u
#define BURST		128u	// 8 quad-words, aligned to their size
#define ERRORS		(FLASH_NSSR_OPERR | FLASH_NSSR_PROGERR | FLASH_NSSR_WRPERR | FLASH_NSSR_PGAERR | FLASH_NSSR_SIZERR | \
			 FLASH_NSSR_PGSERR | FLASH_NSSR_OPTWERR)

volatile bool iflash_ecc_hit;

static void wait(void)
{
	while (FLASH->NSSR & (FLASH_NSSR_BSY | FLASH_NSSR_WDW)) {
	}
}

static void unlock(void)
{
	wait();
	if (FLASH->NSCR & FLASH_NSCR_LOCK) {
		FLASH->NSKEYR = KEY1;
		FLASH->NSKEYR = KEY2;
	}
	FLASH->NSSR = ERRORS | FLASH_NSSR_EOP;	// write 1 to clear
}

// Locked again, the cache emptied; true when the operation raised no error
static bool finish(void)
{
	wait();
	const bool ok = (FLASH->NSSR & ERRORS) == 0;
	FLASH->NSSR = ERRORS | FLASH_NSSR_EOP;
	FLASH->NSCR = FLASH_NSCR_LOCK;
	if (ICACHE->CR & ICACHE_CR_EN) {
		ICACHE->CR |= ICACHE_CR_CACHEINV;
		while (ICACHE->SR & ICACHE_SR_BUSYF) {
		}
	}
	return ok;
}

static bool inside(uint32_t addr, uint32_t len)
{
	const uint32_t end = U5_FLASH_BASE + U5_FLASH_SIZE_KB * 1024u;
	return addr >= U5_FLASH_BASE && addr < end && len <= end - addr;
}

bool iflash_erase(uint32_t addr)
{
	if (addr % IFLASH_PAGE != 0 || !inside(addr, IFLASH_PAGE)) {
		return false;
	}
	const uint32_t off = addr - U5_FLASH_BASE;
	// With the banks swapped (option SWAP_BANK) the second megabyte of the address space is bank 1
	const bool bank2 = (off >= BANK_SIZE) != ((FLASH->OPTR & FLASH_OPTR_SWAP_BANK) != 0);
	unlock();
	FLASH->NSCR = FLASH_NSCR_PER | ((off % BANK_SIZE) / IFLASH_PAGE) << FLASH_NSCR_PNB_Pos | (bank2 ? FLASH_NSCR_BKER : 0u);
	FLASH->NSCR |= FLASH_NSCR_STRT;
	return finish();
}

bool iflash_program(uint32_t addr, const void *src, uint32_t len)
{
	if (addr % IFLASH_UNIT != 0 || len % IFLASH_UNIT != 0 || !inside(addr, len)) {
		return false;
	}
	const uint8_t *s = src;
	bool ok = true;
	unlock();
	for (uint32_t k = 0; k < len && ok;) {
		// Burst mode programs 8 quad-words at 48 us each against 118 us one at a time
		const bool burst = (addr + k) % BURST == 0 && len - k >= BURST;
		const uint32_t n = burst ? BURST : IFLASH_UNIT;
		FLASH->NSCR = FLASH_NSCR_PG | (burst ? FLASH_NSCR_BWR : 0u);
		volatile uint32_t *d = (volatile uint32_t *)(uintptr_t)(addr + k);
		for (uint32_t i = 0; i < n / 4; i++) {
			uint32_t w;
			memcpy(&w, s + k + i * 4, sizeof w);
			d[i] = w;
		}
		wait();
		ok = (FLASH->NSSR & ERRORS) == 0;
		k += n;
	}
	return finish() && ok;
}

bool iflash_program_word(const volatile uint8_t *word, const uint8_t src[16])
{
	return iflash_program((uint32_t)(uintptr_t)word, src, IFLASH_UNIT);
}

bool iflash_read(uint32_t addr, void *dst, uint32_t len)
{
	if (!inside(addr, len)) {
		return false;
	}
	iflash_ecc_hit = false;
	memcpy(dst, (const void *)(uintptr_t)addr, len);
	return !iflash_ecc_hit;
}
